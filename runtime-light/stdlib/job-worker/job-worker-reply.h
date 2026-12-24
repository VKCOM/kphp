// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <expected>
#include <variant>

#include "runtime-light/coroutine/shared-task.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"
#include "runtime-light/streams/stream.h"

namespace kphp::jw::reply {

// After init_server(), the only allowed transition is pending -> sent.
//
// For a no_reply job, init_server() closes the stream once the worker has acquired the request
// and any shared memory piece. The job stays in not_requested and sends no reply, even on error.
struct not_requested final {};

// If the client expects a reply, the job starts in pending. This state owns the stream while the worker
// prepares the response. try_send_response() publishes it in shared memory and writes its key suffix
// to the stream as tl::K2InvokeJobWorkerResponse. Only a complete write moves the job to sent.
// If publication or writing fails, the job stays in pending.
struct pending final {
  kphp::component::stream stream;
};

// Once sent, the reply cannot be replaced. The client normally closes the stream after copying
// the response. Until then, cleanup keeps both the stream and the published response alive.
// The state remains sent even after cleanup completes.
struct sent final {
  kphp::coro::shared_task<> cleanup;
};

// Before the worker exits, co_await finish_reply_or_send_error(error). It sends a fallback error only
// for pending, then awaits the shared cleanup task for any sent reply, even if it is already running.
using state = std::variant<not_requested, pending, sent>;
using cleanup_task_or_error = std::expected<kphp::coro::shared_task<>, JobWorkerError>;

} // namespace kphp::jw::reply
