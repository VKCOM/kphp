// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-light/server/job-worker/init-functions.h"

#include <cstddef>
#include <cstdint>
#include <string>

#include "runtime-common/core/runtime-core.h"
#include "runtime-light/core/globals/php-script-globals.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/server/job-worker/job-worker-server-state.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/job-worker/job-worker-api.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"
#include "runtime-light/tl/tl-core.h"
#include "runtime-light/tl/tl-functions.h"

namespace kphp::jw {

void init_server(kphp::component::stream&& request_stream, kphp::stl::vector<std::byte, kphp::memory::script_allocator>&& request) noexcept {
  constexpr std::string_view JOB_ID{"JOB_ID"};

  tl::K2InvokeJobWorkerRequest invoke_request{};
  tl::fetcher tlf{request};
  if (!invoke_request.fetch(tlf)) [[unlikely]] {
    kphp::log::error("failed to decode a job worker request");
    return;
  }

  const auto shared_memory{k2::get_shared_memory(std::to_string(invoke_request.request_ptr.value))};
  if (!shared_memory.has_value() || shared_memory->size() < sizeof(class_instance<C$KphpJobWorkerRequest>)) [[unlikely]] {
    kphp::log::error("failed to retrieve a job worker request from shared memory");
    return;
  }
  auto& state{JobWorkerServerInstanceState::get()};
  state.stream.emplace(std::move(request_stream));
  state.request = reinterpret_cast<class_instance<C$KphpJobWorkerRequest>*>(const_cast<std::byte*>(shared_memory->data())); // NOLINT(performance-no-int-to-ptr)
  state.no_reply = invoke_request.no_reply.value;

  if (auto common_piece{state.request->get()->get_shared_memory_piece()}; !common_piece.is_null()) {
    const auto common_memory{k2::get_shared_memory(std::to_string(reinterpret_cast<std::uintptr_t>(common_piece.get())))};
    if (!common_memory.has_value() || common_memory->size() < sizeof(class_instance<C$KphpJobWorkerSharedMemoryPiece>)) [[unlikely]] {
      kphp::log::error("failed to retrieve common job worker shared memory");
      return;
    }
  }

  PhpScriptMutableGlobals::current().get_superglobals().v$_SERVER.set_value(string{JOB_ID.data(), JOB_ID.size()}, 0);

  const auto timeout{
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::duration<double, std::chrono::seconds::period>{invoke_request.timeout.value})};
  kphp::coro::io_scheduler::get().spawn([timeout]() -> kphp::coro::task<> {
    co_await kphp::coro::io_scheduler::get().schedule(timeout);

    constexpr int64_t JOB_WORKER_TIMEOUT_ERROR{-102};
    auto error{make_instance<C$KphpJobWorkerResponseError>()};
    error.get()->error = string{"job worker timeout"};
    error.get()->error_code = JOB_WORKER_TIMEOUT_ERROR;
    f$kphp_job_worker_store_response(error);

    k2::exit(1);
  }());
}

} // namespace kphp::jw
