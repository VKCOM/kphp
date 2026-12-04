<?php

use Classes\RpcJobRequest;
use Classes\RpcJobResponse;

#ifndef K2

/**
 * adapt the actor-based rpc api to the legacy rpc client using a port as the actor name
 * @return int[]
 */
function rpc_send_requests(
  string $actor,
  array $arr,
  ?float $timeout,
  bool $ignore_answer,
  ?KphpRpcRequestsExtraInfo $requests_extra_info,
  bool $need_responses_extra_info
): array {
  $connection = new_rpc_connection('127.0.0.1', (int)$actor);
  return rpc_tl_query($connection, $arr, $timeout ?? -1.0, $ignore_answer, $requests_extra_info, $need_responses_extra_info);
}

/**
 * fetch rpc responses using the legacy rpc client
 * @param int[] $query_ids
 * @return mixed[][]
 */
function rpc_fetch_responses(array $query_ids): array
{
  return rpc_tl_query_result($query_ids);
}

#endif

// send a ping and verify that the rpc server returns the expected result type
function rpc_ping(string $actor, int $id): int
{
  $query_ids = rpc_send_requests($actor, [['_' => 'kphp.pingRpcCluster', 'id' => $id]], 3.0, false, null, false);
  $response = rpc_fetch_responses($query_ids)[0];
  if (!is_int($response['result'])) {
    critical_error("unexpected rpc ping response: " . json_encode($response));
    return 0;
  }
  return (int)$response['result'];
}

/**
 * start a job that sends a ping to the rpc server
 * @return future<KphpJobWorkerResponse>|false
 */
function start_rpc_job(string $actor, int $id)
{
  $request = new RpcJobRequest();
  $request->actor = $actor;
  $request->id = $id;
  /** @var future<KphpJobWorkerResponse>|false */
  $job_id = kphp_job_worker_start($request, 5.0);
  if ($job_id === false) {
    critical_error("can't start rpc job");
  }
  return $job_id;
}

/**
 * wait for an rpc job and return its ping result
 * @param future<KphpJobWorkerResponse> $job_id
 */
function wait_rpc_job($job_id): int
{
  $response = instance_cast(wait($job_id), RpcJobResponse::class);
  if ($response === null) {
    critical_error("unexpected rpc job response");
    return 0;
  }
  return $response->id;
}
