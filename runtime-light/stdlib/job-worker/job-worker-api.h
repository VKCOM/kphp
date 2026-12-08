// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <string_view>
#include <utility>

#include "runtime-common/core/allocator/script-allocator.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-common/core/std/containers.h"
#include "runtime-light/components/kphp/state/component-state.h"
#include "runtime-light/components/kphp/state/instance-state.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"

namespace kphp::jw {

inline kphp::stl::string<kphp::memory::script_allocator> make_shared_memory_key(uint64_t suffix) noexcept {
  static constexpr std::string_view PREFIX{"#job-worker/"};
  static constexpr size_t SUFFIX_LENGTH{16};
  kphp::stl::string<kphp::memory::script_allocator> key;
  key.reserve(PREFIX.size() + SUFFIX_LENGTH);
  std::format_to(std::back_inserter(key), "{}{:0{}x}", PREFIX, suffix, SUFFIX_LENGTH);
  return key;
}

std::expected<kphp::coro::task<>, JobWorkerError> send_response(const class_instance<C$KphpJobWorkerResponse>& response) noexcept;
kphp::coro::task<> send_error_response(JobWorkerError error_code, const char* message) noexcept;

inline class_instance<C$KphpJobWorkerResponse> make_job_worker_error(JobWorkerError error_code, const char* error_message) noexcept {
  auto error{make_instance<C$KphpJobWorkerResponseError>()};
  error.get()->error = string{error_message};
  error.get()->error_code = std::to_underlying(error_code);
  return error;
}

} // namespace kphp::jw

// === Client =====================================================================================

Optional<int64_t> f$kphp_job_worker_start(const class_instance<C$KphpJobWorkerRequest>& request, double timeout) noexcept;
bool f$kphp_job_worker_start_no_reply(const class_instance<C$KphpJobWorkerRequest>& request, double timeout) noexcept;
array<Optional<int64_t>> f$kphp_job_worker_start_multi(const array<class_instance<C$KphpJobWorkerRequest>>& requests, double timeout) noexcept;

// === Server =====================================================================================

class_instance<C$KphpJobWorkerRequest> f$kphp_job_worker_fetch_request() noexcept;
int64_t f$kphp_job_worker_store_response(const class_instance<C$KphpJobWorkerResponse>& response) noexcept;

// === Misc =======================================================================================

inline int64_t f$get_job_workers_number() noexcept {
  return InstanceState::get().image_kind() == image_kind::server ? ComponentState::get().job_workers_number : 0;
}

inline bool f$is_kphp_job_workers_enabled() noexcept {
  return f$get_job_workers_number() > 0;
}
