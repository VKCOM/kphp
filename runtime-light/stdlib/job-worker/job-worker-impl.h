// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <cstdint>
#include <string_view>

#include "runtime-common/core/allocator/script-allocator.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-common/core/std/containers.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/stdlib/job-worker/job-worker-reply.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"
#include "runtime-light/tl/tl-types.h"

namespace kphp::jw {

struct reply_error final {
  JobWorkerError code;
  std::string_view message;

  static constexpr reply_error nothing_replied() noexcept {
    return {JobWorkerError::nothing_replied_error, "nothing replied"};
  }

  static constexpr reply_error timeout() noexcept {
    return {JobWorkerError::timeout_error, "job worker timeout"};
  }

  static constexpr reply_error exception(std::string_view message) noexcept {
    return {JobWorkerError::exception_error, message};
  }
};

enum class shared_memory_kind : char {
  request = 'q',
  common_piece = 'c',
  response = 'r',
};

kphp::stl::string<kphp::memory::script_allocator> format_shared_memory_key(shared_memory_kind kind, const tl::JobWorkerSharedMemoryKey& key) noexcept;

Optional<int64_t> start(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s, bool no_reply) noexcept;
array<Optional<int64_t>> start_multi(const array<class_instance<C$KphpJobWorkerRequest>>& requests, double timeout_s) noexcept;

// On success, try_send_response changes the reply state from pending to sent and returns the same
// shared task it stores in reply::sent::cleanup. The task waits for the client to close the stream
// before releasing the published response. The caller can spawn the task immediately, and the worker
// can await it through the stored handle before exiting.
reply::cleanup_task_or_error try_send_response(reply::state& reply_state, const class_instance<C$KphpJobWorkerResponse>& response) noexcept;

kphp::coro::task<> finish_reply_or_send_error(reply_error error) noexcept;

} // namespace kphp::jw
