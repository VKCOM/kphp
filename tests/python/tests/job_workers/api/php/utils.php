<?php

use Classes\ErrorJobRequest;
use Classes\JobRequest;
use Classes\JobResponse;
use Classes\SharedData;
use Classes\SharedDataResponse;
use Classes\SharedJobRequest;

const INSTANCE_CACHE_REFCNT = 0x7ffffff1;
const JOB_WORKER_REFCNT = 0x7ffffff3;

// verify that the shared object and its dynamic fields belong to job worker shared memory
function assert_job_worker_shared_data(SharedData $shared_data): void
{
  // get_reference_counter returns the internal counter plus one for strings and arrays
  if (
    get_reference_counter($shared_data) !== JOB_WORKER_REFCNT ||
    get_reference_counter($shared_data->values) !== JOB_WORKER_REFCNT + 1 ||
    get_reference_counter($shared_data->text) !== JOB_WORKER_REFCNT + 1 ||
    get_reference_counter($shared_data->payload) !== JOB_WORKER_REFCNT + 1
  ) {
    critical_error("shared data does not belong to job worker shared memory");
  }
}

// verify that the returned shared object and its fields have a single owner in script memory
function assert_shared_data_response_refcnt(SharedDataResponse $response): void
{
  if (
    get_reference_counter($response->shared_data) !== 1 ||
    get_reference_counter($response->shared_data->values) !== 1 ||
    get_reference_counter($response->shared_data->text) !== 1 ||
    get_reference_counter($response->shared_data->payload) !== 1 ||
    get_reference_counter($response->text) !== 1 ||
    get_reference_counter($response->payload) !== 1
  ) {
    critical_error("unexpected reference counter of returned data");
  }
}

// retry storage because legacy instance cache defers writes when the allocator mutex is held
function store_shared_data_in_cache(string $key, SharedData $shared_data): void
{
  $deadline = microtime(true) + 1.0;
  while (!instance_cache_store($key, $shared_data, 60)) {
    if (microtime(true) >= $deadline) {
      critical_error("can't store shared data in instance cache");
      return;
    }
    usleep(10_000);
  }
}

// build a typed job request from the decoded http input
function make_job_request(mixed $input): JobRequest
{
  $request = new JobRequest();
  foreach ($input['values'] as $value) {
    $request->values[] = (int)$value;
  }
  $request->label = (string)$input['label'];

  return $request;
}

// build immutable shared data from the decoded http input
function make_shared_data(mixed $input): SharedData
{
  /** @var int[] */
  $values = [];
  foreach ($input['values'] as $value) {
    $values[] = (int)$value;
  }
  return new SharedData($values, (string)($input['text'] ?? ''), $input['payload']);
}

/**
 * build requests that process different ranges of the same shared data
 * @return SharedJobRequest[]
 */
function make_shared_job_requests(mixed $input, SharedData $shared_data): array
{
  /** @var SharedJobRequest[] */
  $requests = [];
  foreach ($input['jobs'] as $key => $item) {
    $request = new SharedJobRequest();
    $request->shared_data = $shared_data;
    $request->offset = (int)$item['offset'];
    $request->limit = (int)$item['limit'];
    $request->label = (string)$item['label'];
    $request->delay_sec = (float)($item['delay_sec'] ?? 0.0);
    $requests[$key] = $request;
  }
  return $requests;
}

/**
 * build two keyed requests sharing the same data
 * @return SharedJobRequest[]
 */
function make_shared_job_pair(SharedData $shared_data): array
{
  $first_request = new SharedJobRequest();
  $first_request->shared_data = $shared_data;
  $second_request = new SharedJobRequest();
  $second_request->shared_data = $shared_data;
  return ['first' => $first_request, 'second' => $second_request];
}

/**
 * convert a successful job response into an array for json output
 * @return mixed[]
 */
function job_response_to_array(?KphpJobWorkerResponse $result): array
{
  $response = instance_cast($result, JobResponse::class);
  if ($response === null) {
    critical_error("unexpected job response");
    return [];
  }

  return [
    'values' => $response->values,
    'label' => $response->label,
    'sum' => $response->sum,
  ];
}

/**
 * convert a job error response into an array for json output
 * @return mixed[]
 */
function job_error_to_array(?KphpJobWorkerResponse $result): array
{
  $response = instance_cast($result, KphpJobWorkerResponseError::class);
  if ($response === null) {
    critical_error("expected a job error response");
    return [];
  }

  return [
    'error_code' => $response->getErrorCode(),
    'error' => $response->getError(),
  ];
}

// start a job that exercises an error scenario and wait for its response
function start_job_with_error_type(string $error_type, float $timeout): ?KphpJobWorkerResponse
{
  $request = new ErrorJobRequest();
  $request->error_type = $error_type;
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, $timeout);
  if ($job_id === false) {
    critical_error("can't start job");
    return null;
  }

  return wait($job_id);
}

/**
 * start a job expected to fail and return its error
 * @return mixed[]
 */
function start_error_job(string $error_type, float $timeout): array
{
  return job_error_to_array(start_job_with_error_type($error_type, $timeout));
}

/**
 * start multiple jobs, check their keys and collect successfully started futures
 * @param KphpJobWorkerRequest[] $requests
 * @return future<KphpJobWorkerResponse>[]
 */
function start_jobs(array $requests): array
{
  /** @var (future<KphpJobWorkerResponse>|false)[] */
  $job_ids = kphp_job_worker_start_multi($requests, 5.0);
  if (array_keys($requests) !== array_keys($job_ids)) {
    critical_error("start_multi changed request keys");
    return [];
  }

  /** @var future<KphpJobWorkerResponse>[] */
  $resumable_ids = [];
  foreach ($job_ids as $key => $id) {
    if ($id) {
      $resumable_ids[$key] = $id;
    } else {
      critical_error("can't start job");
      return [];
    }
  }
  return $resumable_ids;
}

/**
 * wait for multiple jobs, check their keys and convert responses for json output
 * @param future<KphpJobWorkerResponse>[] $resumable_ids
 * @return mixed[][]
 */
function wait_jobs(array $resumable_ids): array
{
  /** @var (KphpJobWorkerResponse|null)[] */
  $results = wait_multi($resumable_ids);
  if (array_keys($resumable_ids) !== array_keys($results)) {
    critical_error("wait_multi changed request keys");
    return [];
  }

  /** @var mixed[][] */
  $responses = [];
  foreach ($results as $key => $result) {
    $responses[$key] = job_response_to_array($result);
  }
  return $responses;
}
