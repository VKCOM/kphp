<?php

use Classes\RpcJobRequest;
use Classes\RpcJobResponse;

require_once 'utils.php';

// send an rpc request from a job worker and return its result
function do_job_worker(): void
{
  $request = instance_cast(kphp_job_worker_fetch_request(), RpcJobRequest::class);
  if ($request === null) {
    critical_error("unexpected rpc job request");
    return;
  }

  $response = new RpcJobResponse();
  $response->id = rpc_ping($request->actor, $request->id);
  if (kphp_job_worker_store_response($response) !== 0) {
    critical_error("can't store rpc job response");
  }
}
