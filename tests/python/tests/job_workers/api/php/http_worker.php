<?php

use Classes\CustomJobException;
use Classes\ErrorJobRequest;
use Classes\ExceptionJobRequest;
use Classes\ExceptionJobResponse;
use Classes\ExceptionTraceHolder;
use Classes\JobRequest;
use Classes\JobResponse;
use Classes\MixedPayload;
use Classes\NestedJobRequest;
use Classes\NestedJobResponse;
use Classes\SharedData;
use Classes\SharedDataResponse;
use Classes\SharedJobRequest;
use Classes\StoreResponseResult;

require_once 'ReferenceInvariant/http_worker.php';
require_once 'utils.php';

// dispatch http requests to their test handlers
function do_http_worker(): void
{
  switch ($_SERVER['PHP_SELF']) {
    case '/test_get_job_workers_number':
      test_get_job_workers_number();
      break;
    case '/test_round_trip':
      test_round_trip();
      break;
    case '/test_start_multi':
      test_start_multi();
      break;
    case '/test_start_multi_shared_data':
      test_start_multi_shared_data();
      break;
    case '/test_start_multi_shared_data_wait_queue':
      test_start_multi_shared_data_wait_queue();
      break;
    case '/test_read_shared_data_after_response':
      test_read_shared_data_after_response();
      break;
    case '/test_start_multi_different_shared_data':
      test_start_multi_different_shared_data();
      break;
    case '/test_start_multi_partial_failure':
      test_start_multi_partial_failure();
      break;
    case '/test_start_multi_invalid_shared_data':
      test_start_multi_invalid_shared_data();
      break;
    case '/test_start_multi_all_invalid_requests':
      test_start_multi_all_invalid_requests();
      break;
    case '/test_start_multi_missing_shared_data':
      test_start_multi_missing_shared_data();
      break;
    case '/test_copy_shared_data_to_response':
      test_copy_shared_data_to_response();
      break;
    case '/test_store_shared_data_in_cache':
      test_store_shared_data_in_cache();
      break;
    case '/test_fetch_shared_data_from_cache':
      test_fetch_shared_data_from_cache();
      break;
    case '/test_copy_cached_data_to_job':
      test_copy_cached_data_to_job();
      break;
    case '/test_reference_invariant':
      test_reference_invariant();
      echo json_encode(true);
      break;
    case '/test_copy_exceptions':
      test_copy_exceptions();
      break;
    case '/test_copy_exception_trace_to_cache':
      test_copy_exception_trace_to_cache();
      break;
    case '/test_start_no_reply':
      test_start_no_reply();
      break;
    case '/test_nothing_replied':
      test_nothing_replied();
      break;
    case '/test_job_timeout':
      test_job_timeout();
      break;
    case '/test_timeout_after_response':
      test_timeout_after_response();
      break;
    case '/test_no_reply_timeout':
      test_no_reply_timeout();
      break;
    case '/test_job_exception':
      test_job_exception();
      break;
    case '/test_store_response_outside_job':
      test_store_response_outside_job();
      break;
    case '/test_store_response_twice':
      test_store_response_twice();
      break;
    case '/test_store_response_no_reply':
      test_store_response_no_reply();
      break;
    case '/test_invalid_mixed_response':
      test_invalid_mixed_response();
      break;
    case '/test_null_request':
      test_null_request();
      break;
    case '/test_nan_timeout':
      test_nan_timeout();
      break;
    case '/test_invalid_mixed_request':
      test_invalid_mixed_request();
      break;
    case '/test_fetch_request_outside_job':
      test_fetch_request_outside_job();
      break;
    case '/test_start_multi_invalid_arguments':
      test_start_multi_invalid_arguments();
      break;
    case '/test_null_response':
      test_null_response();
      break;
    case '/test_nested_jobs':
      test_nested_jobs();
      break;
    case '/test_nested_shared_jobs':
      test_nested_shared_jobs();
      break;
    default:
      critical_error('unknown test');
  }
}

// return the configured number of job workers
function test_get_job_workers_number(): void
{
  echo json_encode([
    'number' => get_job_workers_number(),
    'enabled' => is_kphp_job_workers_enabled(),
  ]);
}

// compare the copied exception with the original and verify its trace belongs to script memory
function assert_copied_exception(Throwable $source, Throwable $copied): void
{
  $checks = [
    'class' => get_class($copied) === get_class($source),
    'message' => $copied->getMessage() === $source->getMessage(),
    'code' => $copied->getCode() === $source->getCode(),
    'file' => $copied->getFile() === $source->getFile(),
    'line' => $copied->getLine() === $source->getLine(),
    'trace' => $copied->getTrace() === $source->getTrace(),
    'trace refcount' => get_reference_counter($copied->getTrace()) < JOB_WORKER_REFCNT,
  ];
  foreach ($checks as $field => $matches) {
    if (!$matches) {
      critical_error("copied exception: incorrect {$field}");
      return;
    }
  }
}

// verify that round-tripping exceptions preserves builtin runtime fields and user-defined fields
function test_copy_exceptions(): void
{
  $builtin_exception = new Exception('builtin exception', 1);
  $custom_exception = new CustomJobException('custom exception', 2);
  $custom_exception->details = str_repeat('details', 10);
  $polymorphic_exception = new CustomJobException('polymorphic exception', 3);
  $polymorphic_exception->details = str_repeat('polymorphic details', 10);
  $builtin_throwable = new ValueError('builtin derived error', 4);
  $request = new ExceptionJobRequest();
  $request->builtin_exception = $builtin_exception;
  $request->custom_exception = $custom_exception;
  $request->polymorphic_exception = $polymorphic_exception;
  $request->builtin_throwable = $builtin_throwable;

  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  if ($job_id === false) {
    critical_error("can't start exception copy job");
    return;
  }

  $response = instance_cast(wait($job_id), ExceptionJobResponse::class);
  if ($response === null || $response->builtin_exception === null || $response->custom_exception === null) {
    critical_error("unexpected exception copy response");
    return;
  }

  assert_copied_exception($builtin_exception, $response->builtin_exception);
  assert_copied_exception($custom_exception, $response->custom_exception);
  if ($response->custom_exception->details !== $custom_exception->details) {
    critical_error("custom exception fields were not copied correctly");
    return;
  }

  if ($response->polymorphic_exception === null || $response->builtin_throwable === null) {
    critical_error("missing polymorphic exceptions in the response");
    return;
  }
  assert_copied_exception($polymorphic_exception, $response->polymorphic_exception);
  assert_copied_exception($builtin_throwable, $response->builtin_throwable);

  $copied_polymorphic_exception = instance_cast($response->polymorphic_exception, CustomJobException::class);
  if ($copied_polymorphic_exception === null || $copied_polymorphic_exception->details !== $polymorphic_exception->details) {
    critical_error("polymorphic exception fields were not copied correctly");
    return;
  }

  echo json_encode(true);
}

// verify that a copied exception trace can be stored and fetched from instance cache
function test_copy_exception_trace_to_cache(): void
{
  $exception = new CustomJobException('cached trace', 3);
  $request = new ExceptionJobRequest();
  $request->builtin_exception = new Exception('builtin exception');
  $request->custom_exception = $exception;
  $request->cache_key = 'jw_exception_trace';

  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  if ($job_id === false || !(wait($job_id) instanceof ExceptionJobResponse)) {
    critical_error("exception trace job failed");
    return;
  }

  $holder = instance_cache_fetch(ExceptionTraceHolder::class, $request->cache_key);
  if (
    $holder === null ||
    $holder->trace !== $exception->getTrace() ||
    get_reference_counter($holder) !== INSTANCE_CACHE_REFCNT ||
    get_reference_counter($holder->trace) !== INSTANCE_CACHE_REFCNT + 1
  ) {
    critical_error("exception trace was not copied into instance cache");
    return;
  }

  echo json_encode(true);
}

// start one job and return its response to the http client
function test_round_trip(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $request = make_job_request($input);
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  if ($job_id === false) {
    critical_error("can't start job");
    return;
  }

  echo json_encode(job_response_to_array(wait($job_id)));
}

// start multiple jobs without shared data and return their keyed responses
function test_start_multi(): void
{
  $input = json_decode(file_get_contents('php://input'));
  /** @var KphpJobWorkerRequest[] */
  $requests = [];
  foreach ($input as $key => $item) {
    $requests[$key] = make_job_request($item);
  }
  echo json_encode(wait_jobs(start_jobs($requests)));
}

// start jobs that process different ranges of the same immutable shared data
function test_start_multi_shared_data(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $shared_data = make_shared_data($input);
  $requests = make_shared_job_requests($input, $shared_data);

  $job_ids = start_jobs($requests);
  foreach ($requests as $request) {
    if ($request->shared_data !== $shared_data) {
      critical_error("start_multi changed the original shared data");
      return;
    }
  }
  echo json_encode(wait_jobs($job_ids));
}

// collect shared data job responses in completion order through a wait queue
function test_start_multi_shared_data_wait_queue(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $shared_data = make_shared_data($input);
  $requests = make_shared_job_requests($input, $shared_data);

  /** @var future<KphpJobWorkerResponse>[] */
  $job_ids = start_jobs($requests);
  /** @var future_queue<KphpJobWorkerResponse> */
  $queue = wait_queue_create($job_ids);
  /** @var mixed[][] */
  $responses = [];
  while (!wait_queue_empty($queue)) {
    /** @var future<KphpJobWorkerResponse>|false */
    $ready_id = wait_queue_next($queue, 5.0);
    if ($ready_id === false) {
      critical_error("missing ready job in wait queue");
      return;
    }
    $responses[] = job_response_to_array(wait($ready_id));
  }
  echo json_encode($responses);
}

// collect acknowledgements from jobs that continue reading their requests after sending responses
function test_read_shared_data_after_response(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $shared_data = make_shared_data($input);
  $requests = make_shared_job_requests($input, $shared_data);
  foreach ($requests as $request) {
    $request->read_after_response = true;
  }

  echo json_encode(wait_jobs(start_jobs($requests)));
}

// reject requests with different shared data instances even when their contents match
function test_start_multi_different_shared_data(): void
{
  $first_data = new SharedData([1, 2, 3]);
  $second_data = new SharedData([1, 2, 3]);

  $first_request = new SharedJobRequest();
  $first_request->shared_data = $first_data;
  $first_request->limit = 3;

  $second_request = new SharedJobRequest();
  $second_request->shared_data = $second_data;
  $second_request->limit = 3;

  /** @var (future<KphpJobWorkerResponse>|false)[] */
  $job_ids = kphp_job_worker_start_multi([$first_request, $second_request], 5.0);
  if ($first_request->shared_data !== $first_data || $second_request->shared_data !== $second_data) {
    critical_error("start_multi changed the original shared data");
    return;
  }
  echo json_encode($job_ids);
}

// start jobs sharing one piece when one request contains an unsupported mixed object
function test_start_multi_partial_failure(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $shared_data = make_shared_data($input);

  /** @var SharedJobRequest[] */
  $requests = [];
  foreach (['first', 'invalid', 'third'] as $offset => $key) {
    $request = new SharedJobRequest();
    $request->shared_data = $shared_data;
    $request->offset = (int)$offset;
    $request->limit = 1;
    $request->label = $key;
    if ($key === 'invalid') {
      $request->payload = to_mixed(new MixedPayload());
    }
    $requests[$key] = $request;
  }

  /** @var (future<KphpJobWorkerResponse>|false)[] */
  $job_ids = kphp_job_worker_start_multi($requests, 5.0);
  if (array_keys($requests) !== array_keys($job_ids)) {
    critical_error("start_multi changed request keys");
    return;
  }
  foreach ($requests as $request) {
    if ($request->shared_data !== $shared_data) {
      critical_error("start_multi changed the original shared data");
      return;
    }
  }

  /** @var mixed[] */
  $results = [];
  foreach ($job_ids as $key => $id) {
    if ($id) {
      $results[$key] = job_response_to_array(wait($id));
    } else {
      $results[$key] = false;
    }
  }
  echo json_encode($results);
}

// reject the entire batch when the common shared data cannot be copied
function test_start_multi_invalid_shared_data(): void
{
  $shared_data = new SharedData([1, 2, 3], '', to_mixed(new MixedPayload()));
  $requests = make_shared_job_pair($shared_data);

  /** @var (future<KphpJobWorkerResponse>|false)[] */
  $job_ids = kphp_job_worker_start_multi($requests, 5.0);
  foreach ($requests as $request) {
    if ($request->shared_data !== $shared_data) {
      critical_error("start_multi changed the original shared data");
      return;
    }
  }
  echo json_encode($job_ids);
}

// reject each request while preserving the valid common shared data
function test_start_multi_all_invalid_requests(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $shared_data = make_shared_data($input);
  $requests = make_shared_job_pair($shared_data);
  foreach ($requests as $request) {
    $request->payload = to_mixed(new MixedPayload());
  }

  /** @var (future<KphpJobWorkerResponse>|false)[] */
  $job_ids = kphp_job_worker_start_multi($requests, 5.0);
  foreach ($requests as $request) {
    if ($request->shared_data !== $shared_data) {
      critical_error("start_multi changed the original shared data");
      return;
    }
  }
  echo json_encode($job_ids);
}

// reject a batch containing both shared data requests and a request without shared data
function test_start_multi_missing_shared_data(): void
{
  $shared_data = new SharedData([1, 2, 3]);
  $first_request = new SharedJobRequest();
  $first_request->shared_data = $shared_data;
  $second_request = new SharedJobRequest();
  $second_request->shared_data = $shared_data;
  $third_request = new SharedJobRequest();

  /** @var (future<KphpJobWorkerResponse>|false)[] */
  $job_ids = kphp_job_worker_start_multi([$first_request, $second_request, $third_request], 5.0);
  if (
    $first_request->shared_data !== $shared_data || $second_request->shared_data !== $shared_data ||
    $third_request->shared_data !== null
  ) {
    critical_error("start_multi changed the original shared data");
    return;
  }
  echo json_encode($job_ids);
}

// return the same shared object from two jobs and check that the client receives independent copies
function test_copy_shared_data_to_response(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $shared_data = make_shared_data($input);

  $first_request = new SharedJobRequest();
  $first_request->shared_data = $shared_data;
  $first_request->copy_shared_data = true;

  $second_request = new SharedJobRequest();
  $second_request->shared_data = $shared_data;
  $second_request->copy_shared_data = true;

  /** @var future<KphpJobWorkerResponse>[] */
  $job_ids = start_jobs([$first_request, $second_request]);
  /** @var (KphpJobWorkerResponse|null)[] */
  $results = wait_multi($job_ids);
  if (count($results) !== 2) {
    critical_error("unexpected number of job responses");
    return;
  }

  $first_response = instance_cast($results[0], SharedDataResponse::class);
  $second_response = instance_cast($results[1], SharedDataResponse::class);
  if (
    $first_response === null || $second_response === null ||
    $first_response->shared_data === null || $second_response->shared_data === null
  ) {
    critical_error("missing shared data in job response");
    return;
  }

  if (
    $first_response->shared_data === $shared_data || $second_response->shared_data === $shared_data ||
    $first_response->shared_data === $second_response->shared_data
  ) {
    critical_error("shared data was not copied into independent objects");
    return;
  }

  /** @var mixed[][] */
  $responses = [];
  foreach ([$first_response, $second_response] as $response) {
    assert_shared_data_response_refcnt($response);

    $responses[] = [
      'shared_data' => [
        'values' => $response->shared_data->values,
        'text' => $response->shared_data->text,
        'payload' => $response->shared_data->payload,
      ],
      'text' => $response->text,
      'payload' => $response->payload,
    ];
  }
  echo json_encode($responses);
}

// start jobs that copy the same shared object into instance cache
function test_store_shared_data_in_cache(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $shared_data = make_shared_data($input);

  /** @var SharedJobRequest[] */
  $requests = [];
  foreach ($input['cache_keys'] as $key) {
    $request = new SharedJobRequest();
    $request->shared_data = $shared_data;
    $request->cache_key = (string)$key;
    $requests[] = $request;
  }

  wait_jobs(start_jobs($requests));
  echo json_encode(true);
}

// fetch previously stored shared objects and verify that their fields belong to instance cache
function test_fetch_shared_data_from_cache(): void
{
  $input = json_decode(file_get_contents('php://input'));
  /** @var mixed[][] */
  $results = [];
  foreach ($input['cache_keys'] as $key) {
    $shared_data = instance_cache_fetch(SharedData::class, (string)$key);
    if ($shared_data === null) {
      critical_error("missing shared data in instance cache");
      return;
    }

    if (
      get_reference_counter($shared_data->values) !== INSTANCE_CACHE_REFCNT + 1 ||
      get_reference_counter($shared_data->text) !== INSTANCE_CACHE_REFCNT + 1 ||
      get_reference_counter($shared_data->payload) !== INSTANCE_CACHE_REFCNT + 1
    ) {
      critical_error("shared data fields were not copied into instance cache");
      return;
    }

    $results[] = [
      'values' => $shared_data->values,
      'text' => $shared_data->text,
      'payload' => $shared_data->payload,
    ];
  }
  echo json_encode($results);
}

// send cached data to a job and verify that the returned object belongs to script memory
function test_copy_cached_data_to_job(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $key = (string)$input['cache_key'];
  store_shared_data_in_cache($key, make_shared_data($input));
  $shared_data = instance_cache_fetch(SharedData::class, $key);
  if ($shared_data === null) {
    critical_error("missing shared data in instance cache");
    return;
  }

  if (
    get_reference_counter($shared_data->values) !== INSTANCE_CACHE_REFCNT + 1 ||
    get_reference_counter($shared_data->text) !== INSTANCE_CACHE_REFCNT + 1 ||
    get_reference_counter($shared_data->payload) !== INSTANCE_CACHE_REFCNT + 1
  ) {
    critical_error("source fields do not belong to instance cache");
    return;
  }

  $request = new SharedJobRequest();
  $request->shared_data = $shared_data;
  $request->copy_shared_data = true;
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  if ($job_id === false) {
    critical_error("can't start job with cached data");
    return;
  }
  $response = instance_cast(wait($job_id), SharedDataResponse::class);
  if ($response === null || $response->shared_data === null || $response->shared_data === $shared_data) {
    critical_error("missing independent copy of cached data in job response");
    return;
  }

  assert_shared_data_response_refcnt($response);

  echo json_encode([
    'values' => $response->shared_data->values,
    'text' => $response->shared_data->text,
    'payload' => $response->shared_data->payload,
  ]);
}

// start a job without expecting a response and return the start result
function test_start_no_reply(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $request = make_job_request($input);
  $request->no_reply = true;
  echo json_encode(kphp_job_worker_start_no_reply($request, 5.0));
}

// start a job that finishes without storing a response and return its error
function test_nothing_replied(): void
{
  echo json_encode(start_error_job('nothing_replied', 5.0));
}

// start a job with a timeout shorter than its execution time
function test_job_timeout(): void
{
  echo json_encode(start_error_job('timeout', 0.1));
}

// start a job that sends its response before exceeding the timeout
function test_timeout_after_response(): void
{
  echo json_encode(job_response_to_array(start_job_with_error_type('timeout_after_response', 1.0)));
}

// start a no-reply job with a timeout shorter than its execution time
function test_no_reply_timeout(): void
{
  $request = new ErrorJobRequest();
  $request->error_type = 'no_reply_timeout';
  echo json_encode(kphp_job_worker_start_no_reply($request, 1.0));
}

// start a job that throws an unhandled exception
function test_job_exception(): void
{
  echo json_encode(start_error_job('exception', 5.0));
}

// attempt to store a job response from an http instance
function test_store_response_outside_job(): void
{
  echo json_encode(kphp_job_worker_store_response(new JobResponse()));
}

// start a job that attempts to store two responses and return the received response
function test_store_response_twice(): void
{
  echo json_encode(job_response_to_array(start_job_with_error_type('duplicate_response', 5.0)));
}

// start a no-reply job that attempts to store a response
function test_store_response_no_reply(): void
{
  $request = new ErrorJobRequest();
  $request->error_type = 'no_reply_response';
  echo json_encode(kphp_job_worker_start_no_reply($request, 5.0));
}

// start a job that retries storing a response after an unsupported mixed object
function test_invalid_mixed_response(): void
{
  $response = instance_cast(start_job_with_error_type('invalid_mixed_response', 5.0), StoreResponseResult::class);
  if ($response === null) {
    critical_error("unexpected response to invalid mixed test");
    return;
  }
  echo json_encode($response->error_code);
}

// attempt to start jobs with a null request
function test_null_request(): void
{
  /** @var JobRequest|null */
  $request = null;
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  echo json_encode([
    'start' => $job_id !== false,
    'start_no_reply' => kphp_job_worker_start_no_reply($request, 5.0),
  ]);
}

// attempt to start jobs with a NaN timeout
function test_nan_timeout(): void
{
  $request = new JobRequest();
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, NAN);
  echo json_encode([
    'start' => $job_id !== false,
    'start_no_reply' => kphp_job_worker_start_no_reply($request, NAN),
    'start_multi_count' => count(kphp_job_worker_start_multi([$request], NAN)),
  ]);
}

// attempt to start jobs with a request containing an unsupported mixed object
function test_invalid_mixed_request(): void
{
  $request = new SharedJobRequest();
  $request->shared_data = new SharedData([1, 2, 3]);
  $request->payload = to_mixed(new MixedPayload());
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  echo json_encode([
    'start' => $job_id !== false,
    'start_no_reply' => kphp_job_worker_start_no_reply($request, 5.0),
  ]);
}

// attempt to fetch a job request from an http instance
function test_fetch_request_outside_job(): void
{
  $request = kphp_job_worker_fetch_request();
  echo json_encode($request === null ? null : get_class($request));
}

// attempt to start an empty batch and a batch containing a null request
function test_start_multi_invalid_arguments(): void
{
  /** @var KphpJobWorkerRequest[] */
  $empty_requests = [];
  /** @var JobRequest|null */
  $null_request = null;
  /** @var (KphpJobWorkerRequest|null)[] */
  $requests = [new JobRequest(), $null_request];

  echo json_encode([
    'empty' => kphp_job_worker_start_multi($empty_requests, 5.0),
    'null_request' => kphp_job_worker_start_multi($requests, 5.0),
  ]);
}

// start a job that retries storing a response after passing null
function test_null_response(): void
{
  $response = instance_cast(start_job_with_error_type('null_response', 5.0), StoreResponseResult::class);
  if ($response === null) {
    critical_error("unexpected response to null response test");
    return;
  }
  echo json_encode($response->error_code);
}

// start a chain of three jobs and return the final response and job count
function test_nested_jobs(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $request = new NestedJobRequest();
  $request->request = make_job_request($input);
  $request->depth = 2;

  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  if ($job_id === false) {
    critical_error("can't start nested job chain");
    return;
  }
  $response = instance_cast(wait($job_id), NestedJobResponse::class);
  if ($response === null || $request->depth !== 2) {
    critical_error("unexpected nested job result");
    return;
  }

  echo json_encode([
    'job_count' => $response->job_count,
    'response' => job_response_to_array($response->response),
  ]);
}

// start multiple jobs that forward their shared data to nested jobs
function test_nested_shared_jobs(): void
{
  $input = json_decode(file_get_contents('php://input'));
  $shared_data = make_shared_data($input);
  $requests = make_shared_job_requests($input, $shared_data);
  foreach ($requests as $request) {
    $request->forward_to_job = true;
  }

  $responses = wait_jobs(start_jobs($requests));
  foreach ($requests as $request) {
    if (!$request->forward_to_job || $request->shared_data !== $shared_data) {
      critical_error("nested jobs changed the original request");
      return;
    }
  }
  echo json_encode($responses);
}
