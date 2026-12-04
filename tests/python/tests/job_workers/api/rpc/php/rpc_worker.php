<?php

use VK\TL\kphp\Functions\kphp_pingRpcCluster;

// handle a ping request and return its id after a short delay
function do_rpc_worker(): void
{
  $request = rpc_server_fetch_request();
  if ($request instanceof kphp_pingRpcCluster) {
    usleep(500_000);
    rpc_server_store_response(kphp_pingRpcCluster::createRpcServerResponse($request->id));
    return;
  }
  critical_error("unexpected rpc request");
}
