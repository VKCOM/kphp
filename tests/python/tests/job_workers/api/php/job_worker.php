<?php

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
use ReferenceInvariant\ReferenceInvariantRequest;

require_once 'ReferenceInvariant/job_worker.php';
require_once 'utils.php';

/**
 * calculate the response for the supplied values and label
 * @param int[] $values
 */
function calculate_job_response(array $values, string $label): JobResponse
{
  $response = new JobResponse();
  foreach ($values as $value) {
    $response->values[] = $value * $value;
    $response->sum += $value;
  }
  $response->label = strtoupper($label);
  return $response;
}

// send the response and verify that it was accepted
function store_job_response(KphpJobWorkerResponse $response): void
{
  if (kphp_job_worker_store_response($response) !== 0) {
    critical_error("can't store job response");
  }
}

// forward a request with shared data to another job and return its response
function run_forwarded_shared_job(SharedJobRequest $request): void
{
  $request->forward_to_job = false;
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  if ($job_id === false) {
    critical_error("can't start nested shared job");
    return;
  }

  $response = instance_cast(wait($job_id), JobResponse::class);
  if ($response === null) {
    critical_error("unexpected nested shared job response");
    return;
  }

  $response->label = "FORWARDED " . $response->label;
  store_job_response($response);
}

// return the shared object and its individual fields in a response
function run_copy_shared_data_job(SharedData $shared_data): void
{
  assert_job_worker_shared_data($shared_data);
  $response = new SharedDataResponse();
  $response->shared_data = $shared_data;
  $response->text = $shared_data->text;
  $response->payload = $shared_data->payload;
  store_job_response($response);
}

// copy the shared object into instance cache before sending a response
function run_store_shared_data_job(SharedData $shared_data, string $key): void
{
  assert_job_worker_shared_data($shared_data);
  store_shared_data_in_cache($key, $shared_data);
  store_job_response(new JobResponse());
}

// send an acknowledgement and read the original request and shared data after a delay
function run_read_shared_data_after_response_job(SharedJobRequest $request): void
{
  store_job_response(new JobResponse());
  wait(fork(delay_job(1.0)));

  $response = calculate_job_response(array_slice($request->shared_data->values, $request->offset, $request->limit), $request->label);
  fwrite(fopen("php://stderr", "w"), "post-response job finished: {$response->label}, sum = {$response->sum}\n");
}

// process shared data or copy it to another job, response or instance cache
function run_shared_job(SharedJobRequest $request): void
{
  if ($request->shared_data === null) {
    critical_error("missing shared data");
    return;
  }
  if ($request->forward_to_job) {
    run_forwarded_shared_job($request);
    return;
  }
  if ($request->copy_shared_data) {
    run_copy_shared_data_job($request->shared_data);
    return;
  }
  if ($request->cache_key !== '') {
    run_store_shared_data_job($request->shared_data, $request->cache_key);
    return;
  }
  if ($request->read_after_response) {
    run_read_shared_data_after_response_job($request);
    return;
  }
  if ($request->delay_sec > 0.0) {
    wait(fork(delay_job($request->delay_sec)));
  }
  $response = calculate_job_response(array_slice($request->shared_data->values, $request->offset, $request->limit), $request->label);
  store_job_response($response);
}

// delay reading the request so that the client can finish before the no-reply job
function run_no_reply_job(JobRequest $request): void
{
  wait(fork(delay_job(1.0)));
  $response = calculate_job_response($request->values, $request->label);
  fwrite(fopen("php://stderr", "w"), "no-reply job finished: {$response->label}, sum = {$response->sum}\n");
}

// process a regular job and either send a response or log completion
function run_regular_job(JobRequest $request): void
{
  if ($request->no_reply) {
    run_no_reply_job($request);
    return;
  }
  store_job_response(calculate_job_response($request->values, $request->label));
}

// send two different responses and log the result of the second attempt
function run_duplicate_response_job(): void
{
  store_job_response(calculate_job_response([2, 3], "first response"));
  $error_code = kphp_job_worker_store_response(calculate_job_response([10], "second response"));
  fwrite(fopen("php://stderr", "w"), "duplicate store_response result: $error_code\n");
}

// suspend a fork because legacy sched_yield_sleep is a no-op in the main thread
function delay_job(float $duration): bool
{
  sched_yield_sleep($duration);
  return true;
}

// attempt to send a response after the job timeout has elapsed
function run_timeout_job(): void
{
  wait(fork(delay_job(1.0)));
  store_job_response(new JobResponse());
}

// perform work that should be interrupted by the job timeout
function run_delayed_job_work(string $label): void
{
  fwrite(fopen("php://stderr", "w"), "$label started\n");
  wait(fork(delay_job(2.0)));
  fwrite(fopen("php://stderr", "w"), "$label finished\n");
}

// send a response before continuing work past the timeout
function run_timeout_after_response_job(): void
{
  store_job_response(calculate_job_response([2, 3], "timeout response"));
  run_delayed_job_work("timeout after response");
}

// execute a no-reply job that exceeds its timeout
function run_no_reply_timeout_job(): void
{
  run_delayed_job_work("no-reply timeout");
}

// attempt to send a response in a no-reply job and log the result
function run_no_reply_response_job(): void
{
  $error_code = kphp_job_worker_store_response(new JobResponse());
  fwrite(fopen("php://stderr", "w"), "no-reply store_response result: $error_code\n");
}

// try to send an unsupported mixed object and then return the error code in a valid response
function run_invalid_mixed_response_job(): void
{
  $invalid_response = new SharedDataResponse();
  $invalid_response->payload = to_mixed(new MixedPayload());

  $response = new StoreResponseResult();
  $response->error_code = kphp_job_worker_store_response($invalid_response);
  store_job_response($response);
}

// try to store a null response and then send the error code in a valid response
function run_null_response_job(): void
{
  /** @var JobResponse|null */
  $invalid_response = null;
  $response = new StoreResponseResult();
  $response->error_code = kphp_job_worker_store_response($invalid_response);
  store_job_response($response);
}

// execute a job that is expected to encounter an error
function run_error_job(ErrorJobRequest $request): void
{
  switch ($request->error_type) {
    case 'nothing_replied':
      return;
    case 'timeout':
      run_timeout_job();
      return;
    case 'timeout_after_response':
      run_timeout_after_response_job();
      return;
    case 'no_reply_timeout':
      run_no_reply_timeout_job();
      return;
    case 'exception':
      throw new Exception("test job exception");
    case 'duplicate_response':
      run_duplicate_response_job();
      return;
    case 'no_reply_response':
      run_no_reply_response_job();
      return;
    case 'invalid_mixed_response':
      run_invalid_mixed_response_job();
      return;
    case 'null_response':
      run_null_response_job();
      return;
    default:
      critical_error("unexpected job error type");
  }
}

// start the next job until the leaf is reached and forward the response with its job count
function run_nested_job(NestedJobRequest $request): void
{
  if ($request->request === null) {
    critical_error("missing nested job request");
    return;
  }

  if ($request->depth > 0) {
    --$request->depth;
    /** @var future<KphpJobWorkerResponse>|false */
    $job_id = kphp_job_worker_start($request, 5.0);
    if ($job_id === false) {
      critical_error("can't start nested job");
      return;
    }
    $response = instance_cast(wait($job_id), NestedJobResponse::class);
    if ($response === null) {
      critical_error("unexpected nested job response");
      return;
    }
  } else {
    $response = new NestedJobResponse();
    $response->response = calculate_job_response($request->request->values, $request->request->label);
  }

  ++$response->job_count;
  store_job_response($response);
}

// verify that the exception and its trace belong to job worker shared memory
function assert_job_worker_exception(Throwable $exception): void
{
  if (
    get_reference_counter($exception) !== JOB_WORKER_REFCNT ||
    count($exception->getTrace()) === 0 ||
    get_reference_counter($exception->getTrace()) !== JOB_WORKER_REFCNT + 1
  ) {
    critical_error("exception trace does not belong to job worker shared memory");
  }
}

// store the copied trace in instance cache, retrying deferred writes on legacy
function store_exception_trace_in_cache(string $key, Exception $exception): void
{
  $holder = new ExceptionTraceHolder($exception->getTrace());
  $deadline = microtime(true) + 1.0;
  while (!instance_cache_store($key, $holder, 60)) {
    if (microtime(true) >= $deadline) {
      critical_error("can't store exception trace in instance cache");
      return;
    }
    usleep(10_000);
  }
}

// verify that exception traces were copied into shared memory and return the exceptions
function run_exception_copy_job(ExceptionJobRequest $request): void
{
  if ($request->builtin_exception === null || $request->custom_exception === null) {
    critical_error("missing exceptions in the request");
    return;
  }
  assert_job_worker_exception($request->builtin_exception);
  assert_job_worker_exception($request->custom_exception);
  if ($request->polymorphic_exception !== null) {
    assert_job_worker_exception($request->polymorphic_exception);
  }
  if ($request->builtin_throwable !== null) {
    assert_job_worker_exception($request->builtin_throwable);
  }
  if ($request->cache_key !== '') {
    store_exception_trace_in_cache($request->cache_key, $request->custom_exception);
  }

  $response = new ExceptionJobResponse();
  $response->builtin_exception = $request->builtin_exception;
  $response->custom_exception = $request->custom_exception;
  $response->polymorphic_exception = $request->polymorphic_exception;
  $response->builtin_throwable = $request->builtin_throwable;
  store_job_response($response);
}

// fetch the request and dispatch it to the appropriate job handler
function do_job_worker(): void
{
  $request = kphp_job_worker_fetch_request();
  if ($request instanceof ReferenceInvariantRequest) {
    run_job_reference_invariant($request);
    return;
  }
  if ($request instanceof ExceptionJobRequest) {
    run_exception_copy_job($request);
    return;
  }
  if ($request instanceof SharedJobRequest) {
    run_shared_job($request);
    return;
  }
  if ($request instanceof JobRequest) {
    run_regular_job($request);
    return;
  }
  if ($request instanceof ErrorJobRequest) {
    run_error_job($request);
    return;
  }
  if ($request instanceof NestedJobRequest) {
    run_nested_job($request);
    return;
  }
  critical_error("unexpected job request");
}
