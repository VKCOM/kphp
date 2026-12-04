<?php

require_once 'utils.php';

// dispatch http requests to their test handlers
function do_http_worker(): void
{
  switch ($_SERVER['PHP_SELF']) {
    case '/test_job_with_rpc_query':
      test_job_with_rpc_query();
      break;
    case '/test_job_with_rpc_query_and_rpc_request_between':
      test_job_with_rpc_query_and_rpc_request_between();
      break;
    default:
      critical_error('unknown test');
  }
}

// start a job that sends an rpc request and returns the result
function test_job_with_rpc_query(): void
{
  $input = json_decode(file_get_contents('php://input'));
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = start_rpc_job((string)$input['actor'], (int)$input['id']);
  if ($job_id === false) {
    return;
  }

  echo json_encode(wait_rpc_job($job_id));
}

// perform an rpc request while a job worker is executing its own rpc request
function test_job_with_rpc_query_and_rpc_request_between(): void
{
  $input = json_decode(file_get_contents('php://input'));
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = start_rpc_job((string)$input['job_actor'], (int)$input['job_id']);
  if ($job_id === false) {
    return;
  }

  $client_result = rpc_ping((string)$input['client_actor'], (int)$input['client_id']);
  echo json_encode([
    'job_result' => wait_rpc_job($job_id),
    'client_result' => $client_result,
  ]);
}
