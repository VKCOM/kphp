// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-light/server/job-worker/init-functions.h"

#include <chrono>
#include <cstddef>
#include <string_view>
#include <utility>
#include <variant>

#include "common/containers/final_action.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-light/components/kphp/state/instance-state.h"
#include "runtime-light/core/globals/php-script-globals.h"
#include "runtime-light/coroutine/event.h"
#include "runtime-light/coroutine/io-scheduler.h"
#include "runtime-light/coroutine/when-any.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/server/job-worker/job-worker-server-state.h"
#include "runtime-light/server/job-worker/metrics.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/job-worker/job-worker-impl.h"
#include "runtime-light/stdlib/job-worker/job-worker-reply.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"
#include "runtime-light/stdlib/time/time-functions.h"
#include "runtime-light/tl/tl-core.h"
#include "runtime-light/tl/tl-functions.h"

namespace kphp::jw {

namespace {

struct job_done_marker final {};
struct job_timeout_marker final {};

kphp::coro::task<job_done_marker> wait_for_job_done(kphp::coro::event& job_done) noexcept {
  co_await job_done;
  co_return job_done_marker{};
}

kphp::coro::task<job_timeout_marker> wait_for_job_timeout(std::chrono::milliseconds timeout) noexcept {
  co_await kphp::coro::io_scheduler::get().schedule(timeout);
  co_return job_timeout_marker{};
}

void signal_job_done() noexcept {
  auto& state{JobWorkerServerInstanceState::get()};
  kphp::log::assertion(state.job_done.has_value());
  state.job_done->set();
}

} // namespace

void init_server(kphp::component::stream&& request_stream, kphp::stl::vector<std::byte, kphp::memory::script_allocator>&& request) noexcept {
  constexpr std::string_view JOB_ID{"JOB_ID"};

  auto& state{JobWorkerServerInstanceState::get()};
  state.start_time = kphp::time::now();

  tl::K2InvokeJobWorkerRequest invoke_request{};
  tl::fetcher tlf{request};
  if (!invoke_request.fetch(tlf) || tlf.remaining() != 0) [[unlikely]] {
    kphp::log::error("failed to decode a job worker request");
    return;
  }

  const auto request_key{format_shared_memory_key(shared_memory_kind::request, invoke_request.request_key)};
  const auto shared_memory{k2::shared_memory_get(request_key)};
  if (!shared_memory.has_value()) [[unlikely]] {
    kphp::log::error("failed to retrieve a job worker request from shared memory: error code -> {}", shared_memory.error());
    return;
  }
  if (shared_memory->size() < sizeof(class_instance<C$KphpJobWorkerRequest>)) [[unlikely]] {
    kphp::log::error("job worker request shared memory is too small: size -> {}, expected at least -> {}", shared_memory->size(),
                     sizeof(class_instance<C$KphpJobWorkerRequest>));
    return;
  }
  auto* request_wrapper{reinterpret_cast<class_instance<C$KphpJobWorkerRequest>*>(const_cast<std::byte*>(shared_memory->data()))};
  if (request_wrapper->is_null()) [[unlikely]] {
    kphp::log::error("job worker request is null");
  }

  if (!invoke_request.common_piece_key.is_null()) {
    // The sender may exit between the two lookups. Acquire the common block by key before
    // touching its object, even to copy a class_instance and read its reference count.
    const auto common_piece_key{format_shared_memory_key(shared_memory_kind::common_piece, invoke_request.common_piece_key)};
    const auto common_memory{k2::shared_memory_get(common_piece_key)};
    if (!common_memory.has_value()) [[unlikely]] {
      kphp::log::error("failed to retrieve common job worker shared memory: error code -> {}", common_memory.error());
      return;
    }
    if (common_memory->size() < sizeof(class_instance<C$KphpJobWorkerSharedMemoryPiece>)) [[unlikely]] {
      kphp::log::error("common job worker shared memory is too small: size -> {}, expected at least -> {}", common_memory->size(),
                       sizeof(class_instance<C$KphpJobWorkerSharedMemoryPiece>));
      return;
    }
    const auto& common_piece{*reinterpret_cast<const class_instance<C$KphpJobWorkerSharedMemoryPiece>*>(common_memory->data())};
    if (common_piece.is_null()) [[unlikely]] {
      kphp::log::error("common job worker shared memory piece is null");
    }
    request_wrapper->get()->set_shared_memory_piece(common_piece);
  }

  state.request = request_wrapper;
  state.reply.emplace<reply::pending>(std::move(request_stream));
  state.job_done.emplace();
  if (invoke_request.no_reply.value) {
    // Replacing reply::pending also closes its stream, letting the client release its reference to the request.
    state.reply.emplace<reply::not_requested>();
  }

  // keep JOB_ID for compatibility with scripts that use its presence to detect job worker execution
  // use a placeholder value because K2 does not expose a server-side job ID
  PhpScriptMutableGlobals::current().get_superglobals().v$_SERVER.set_value(string{JOB_ID.data(), JOB_ID.size()}, 0);

  const auto timeout{
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::duration<double, std::chrono::seconds::period>{invoke_request.timeout.value})};

  kphp::coro::io_scheduler::get().spawn([](std::chrono::milliseconds timeout) noexcept -> kphp::coro::task<> {
    auto& state{JobWorkerServerInstanceState::get()};
    kphp::log::assertion(state.job_done.has_value());
    auto result{co_await kphp::coro::when_any(wait_for_job_done(*state.job_done), wait_for_job_timeout(timeout))};
    if (!std::holds_alternative<job_timeout_marker>(result)) {
      co_return;
    }

    kphp::log::warning("job worker timeout: class -> {}, timeout -> {}ms", state.request->get_class(), timeout.count());
    // Keep the published response alive until the client closes the stream.
    auto exit{vk::final_action{[]() noexcept {
      kphp::jw::metrics::report_total_time();
      kphp::jw::metrics::report_request_error("timeout");
      k2::exit(1);
    }}};

    co_await finish_reply_or_send_error(reply_error::timeout());
  }(timeout));
}

kphp::coro::task<> handle_exception(std::string_view message) noexcept {
  if (InstanceState::get().instance_kind() != instance_kind::job_server) {
    co_return;
  }

  signal_job_done();
  co_await finish_reply_or_send_error(reply_error::exception(message));
  metrics::report_total_time();
  metrics::report_request_error("exception");
}

kphp::coro::task<> finalize_server() noexcept {
  signal_job_done();
  co_await finish_reply_or_send_error(reply_error::nothing_replied());
  metrics::report_total_time();
}

} // namespace kphp::jw
