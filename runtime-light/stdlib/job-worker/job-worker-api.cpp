// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-light/stdlib/job-worker/job-worker-api.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>

#include "common/containers/final_action.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/server/job-worker/job-worker-server-state.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/fork/fork-functions.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"
#include "runtime-light/stdlib/visitors/instance-deep-copy-visitor.h"
#include "runtime-light/stdlib/visitors/instance-deep-estimate-size-visitor.h"
#include "runtime-light/streams/stream.h"
#include "runtime-light/tl/tl-core.h"
#include "runtime-light/tl/tl-functions.h"
#include "runtime-light/tl/tl-types.h"

constexpr const char* JOB_WORKER_COMPONENT_NAME{"_self"};
constexpr std::chrono::milliseconds MIN_TIMEOUT{50};
constexpr std::chrono::days MAX_TIMEOUT{1};
constexpr std::chrono::seconds SHARED_MEMORY_TTL{5};

constexpr int64_t JOB_WORKER_NOTHING_REPLIED_ERROR{-2001};

namespace {

bool job_workers_api_allowed() {
  if (!f$is_kphp_job_workers_enabled()) {
    kphp::log::warning("can't send job: job workers disabled");
    return false;
  }
  return true;
}

double normalize_job_timeout(double timeout_s) {
  constexpr double MIN_TIMEOUT_d{std::chrono::duration_cast<std::chrono::seconds>(MIN_TIMEOUT).count()};
  constexpr double MAX_TIMEOUT_d{std::chrono::duration_cast<std::chrono::seconds>(MAX_TIMEOUT).count()};
  if (timeout_s < 0) {
    return MAX_TIMEOUT_d;
  }
  if (timeout_s >= MIN_TIMEOUT_d && timeout_s <= MAX_TIMEOUT_d) {
    return timeout_s;
  }
  kphp::log::warning("timeout value was clamped to [{}; {}]", MIN_TIMEOUT_d, MAX_TIMEOUT_d);
  return std::clamp(timeout_s, MIN_TIMEOUT_d, MAX_TIMEOUT_d);
}

/*  
TODO: возвращать std::expected<std::byte* const, error_kind>. error_kind нужен чтоб понимать на каком этапе случилось падение 
*/
template<typename InstanceType>
std::optional<std::byte* const> deep_copy_and_publish_instance(const class_instance<InstanceType>& instance, std::chrono::milliseconds timeout,
                                                               bool publish_as_mut) noexcept {
  if (instance.is_null()) {
    return std::nullopt;
  }
  using instance_type = std::decay_t<decltype(instance)>;

  instance_type instance_copy{instance};

  kphp::visitors::instance_deep_estimate_size_visitor estimate_size_visitor{};
  if (!estimate_size_visitor.process_instance(instance_copy)) [[unlikely]] {
    return std::nullopt;
  }
  const size_t estimated_size{estimate_size_visitor.get_estimated_size()};
  constexpr size_t instance_size{sizeof(instance_type)};

  auto alloc_result{k2::alloc_shared_memory(instance_size + estimated_size)};
  if (!alloc_result.has_value()) [[unlikely]] {
    return std::nullopt;
  }
  std::byte* const mem{static_cast<std::byte*>(alloc_result.value())};
  auto shared_memory_releaser{vk::final_action{[mem]() noexcept { kphp::log::assertion(k2::release_shared_memory(mem).has_value()); }}};

  kphp::visitors::instance_deep_copy_visitor copy_visitor{std::span{std::next(mem, instance_size), estimated_size}, ExtraRefCnt::for_job_worker_communication};
  if (!copy_visitor.process_instance(instance_copy)) [[unlikely]] {
    return std::nullopt;
  }
  std::construct_at(reinterpret_cast<instance_type*>(mem), std::move(instance_copy));

  auto* wrapper{reinterpret_cast<instance_type*>(mem)}; // NOLINT(performance-no-int-to-ptr)
  const auto key{std::to_string(reinterpret_cast<std::uintptr_t>(wrapper->get()))};
  if (!k2::publish_shared_memory(std::string_view{key.c_str(), key.size()}, mem, timeout.count(), publish_as_mut, true).has_value()) {
    // publish is expected to always succeed here (ignore_if_exist=true, valid key/memory), so this should never actually happen.
    return std::nullopt;
  }

  return mem;
}

Optional<int64_t> start_one_job_worker(const std::byte* const request_memory, double timeout_s, bool no_reply, bool shared_memory_piece_is_external) noexcept {
  if (!job_workers_api_allowed()) {
    return false;
  }
  if (request_memory == nullptr) {
    kphp::log::warning("can't send job: the request shared memory shouldn't be null");
    return false;
  }

  // === stream ============================
  auto expected_stream{kphp::component::stream::open(JOB_WORKER_COMPONENT_NAME, k2::stream_kind::component)};
  if (!expected_stream.has_value()) [[unlikely]] {
    //
    return false;
  }
  auto stream{std::move(*expected_stream)};

  tl::storer tls{};
  const auto* const request_wrapper{reinterpret_cast<const class_instance<C$KphpJobWorkerRequest>* const>(request_memory)}; // NOLINT(performance-no-int-to-ptr)
  if (request_wrapper->get() == nullptr) {
    kphp::log::warning("can't send job: the request object shouldn't be null");
    return false;
  }
  tl::K2InvokeJobWorkerRequest{.timeout = {.value = timeout_s},
                               .request_ptr = {.value = reinterpret_cast<std::uintptr_t>(request_wrapper->get())},
                               .no_reply = {.value = no_reply},
                               .shared_memory_piece_is_external = {.value = shared_memory_piece_is_external}}
      .store(tls);

  if (auto expected_result{stream.write_non_blocking(tls.view())}; !expected_result.has_value() || expected_result.value() != tls.view().size()) [[unlikely]] {
    //
    return false;
  }
  stream.shutdown_write();

  // === *** ============================
  if (no_reply) {
    return int64_t{0};
  }

  auto waiter{[](kphp::component::stream stream) noexcept -> kphp::coro::task<class_instance<C$KphpJobWorkerResponse>> {
    std::array<std::byte, tl::K2InvokeJobWorkerResponse{}.footprint()> response_buffer{};
    auto read_result{co_await kphp::forks::id_managed(stream.read(std::span<std::byte>{response_buffer}))};
    if (!read_result.has_value() || read_result.value() != response_buffer.size()) {
      co_return kphp::jw::make_job_worker_error(JOB_WORKER_NOTHING_REPLIED_ERROR, "job worker didn't reply");
    }

    tl::fetcher response_fetcher{std::span<const std::byte>{response_buffer}};
    tl::K2InvokeJobWorkerResponse tl_response{};
    if (!tl_response.fetch(response_fetcher) || tl_response.response_ptr.value == 0) {
      co_return kphp::jw::make_job_worker_error(JOB_WORKER_NOTHING_REPLIED_ERROR, "invalid job worker response");
    }

    auto expected_result{k2::get_shared_memory(std::to_string(tl_response.response_ptr.value))};
    if (!expected_result.has_value() || expected_result.value().size() < sizeof(class_instance<C$KphpJobWorkerResponse>)) {
      co_return kphp::jw::make_job_worker_error(JOB_WORKER_NOTHING_REPLIED_ERROR, "invalid job worker response");
    }
    auto* response_wrapper{reinterpret_cast<class_instance<C$KphpJobWorkerResponse>*>(const_cast<std::byte*>(expected_result.value().data()))};
    auto response{response_wrapper->virtual_builtin_clone()};

    kphp::log::assertion(k2::release_shared_memory(response_wrapper).has_value());
    k2::seek_ttl_to_shared_memory(std::to_string(tl_response.response_ptr.value), 100, 0).has_value(); // expire inner ttl

    co_return response;
  }(std::move(stream))};

  return kphp::forks::start<class_instance<C$KphpJobWorkerResponse>>(std::move(waiter));
}

Optional<int64_t> kphp_job_worker_start_impl(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s, bool no_reply) noexcept {
  if (!job_workers_api_allowed() || request.is_null()) {
    return false;
  }
  timeout_s = normalize_job_timeout(timeout_s);

  auto expected_request_memory{deep_copy_and_publish_instance(request, std::chrono::milliseconds::zero(), true)};
  if (!expected_request_memory.has_value()) {
    return false;
  }

  return start_one_job_worker(*expected_request_memory, timeout_s, no_reply, false);
}

} // namespace

// === Client =====================================================================================

Optional<int64_t> f$kphp_job_worker_start(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s) noexcept {
  return kphp_job_worker_start_impl(request, timeout_s, false);
}

bool f$kphp_job_worker_start_no_reply(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s) noexcept {
  return kphp_job_worker_start_impl(request, timeout_s, true).has_value();
}

array<Optional<int64_t>> f$kphp_job_worker_start_multi(const array<class_instance<C$KphpJobWorkerRequest>>& requests, double timeout_s) noexcept {
  if (!job_workers_api_allowed() || requests.empty()) {
    return {};
  }

  timeout_s = normalize_job_timeout(timeout_s);

  // === common shared memory piece ============================
  static constexpr auto get_request{[](const auto& it) noexcept -> std::optional<class_instance<C$KphpJobWorkerRequest>> {
    const auto& request{it.get_value()};
    if (request.is_null()) {
      kphp::log::warning("can't send multiple jobs: requests[{}] is null", it.get_key().to_string().c_str());
      return std::nullopt;
    }
    return request;
  }};

  auto first_request{get_request(requests.begin())};
  if (!first_request.has_value()) {
    return {};
  }

  class_instance<C$KphpJobWorkerSharedMemoryPiece> common_shared_memory_piece{first_request->get()->get_shared_memory_piece()};
  for (const auto& it : requests) {
    auto request{get_request(it)};
    if (!request.has_value()) {
      return {};
    }
    if (request->get()->get_shared_memory_piece().get() != common_shared_memory_piece.get()) {
      kphp::log::warning("can't extract common shared memory piece in multiple jobs request: requests have different shared memory pieces");
      return {};
    }
  }

  // === shared memory and stream ============================
  const std::byte* common_shared_memory{nullptr};
  if (!common_shared_memory_piece.is_null()) {
    auto expected_common_memory{deep_copy_and_publish_instance(common_shared_memory_piece, SHARED_MEMORY_TTL, false)};
    if (!expected_common_memory.has_value()) {
      return {};
    }
    common_shared_memory = *expected_common_memory;
  }

  array<Optional<int64_t>> result{requests.size()};
  for (const auto& it : requests) {
    const auto& request{it.get_value()};
    auto* mutable_request{request.get()};

    auto original_shared_memory_piece{mutable_request->get_shared_memory_piece()};
    mutable_request->set_shared_memory_piece({});
    auto expected_request_memory{deep_copy_and_publish_instance(request, std::chrono::milliseconds::zero(), true)};
    mutable_request->set_shared_memory_piece(original_shared_memory_piece);

    if (!expected_request_memory.has_value()) {
      result.set_value(it.get_key(), false);
      continue;
    }

    if (common_shared_memory != nullptr) {
      auto* copied_request{reinterpret_cast<class_instance<C$KphpJobWorkerRequest>*>(*expected_request_memory)}; // NOLINT(performance-no-int-to-ptr)
      auto* common_piece{reinterpret_cast<class_instance<C$KphpJobWorkerSharedMemoryPiece>*>(const_cast<std::byte*>(common_shared_memory))};
      copied_request->get()->set_shared_memory_piece(*common_piece);
    }
    result.set_value(it.get_key(), start_one_job_worker(*expected_request_memory, timeout_s, false, common_shared_memory != nullptr));
  }
  return result;
}

// === Server =====================================================================================

class_instance<C$KphpJobWorkerRequest> f$kphp_job_worker_fetch_request() noexcept {
  auto& jw_server_state{JobWorkerServerInstanceState::get()};
  kphp::log::assertion(jw_server_state.request != nullptr);
  return *jw_server_state.request;
}

int64_t f$kphp_job_worker_store_response(const class_instance<C$KphpJobWorkerResponse>& response) noexcept {
  if (!f$is_kphp_job_workers_enabled()) {
    //
    return -1;
  }

  auto& jw_server_state{JobWorkerServerInstanceState::get()};
  if (jw_server_state.no_reply) {
    //
    return 0;
  }

  // === shared memory ============================
  auto expected_ptr{deep_copy_and_publish_instance(response, SHARED_MEMORY_TTL, false)};
  if (!expected_ptr.has_value()) {
    return -1;
  }
  std::byte* const mem{*expected_ptr};

  // === stream ============================
  kphp::log::assertion(jw_server_state.stream.has_value());
  auto& stream{jw_server_state.stream.value()};

  tl::storer tls{};
  auto* response_wrapper{reinterpret_cast<class_instance<C$KphpJobWorkerResponse>*>(mem)}; // NOLINT(performance-no-int-to-ptr)
  tl::K2InvokeJobWorkerResponse{.response_ptr = {.value = reinterpret_cast<std::uintptr_t>(response_wrapper->get())}}.store(tls);

  if (auto expected_result{stream.write_non_blocking(tls.view())}; !expected_result.has_value() || expected_result.value() != tls.view().size()) [[unlikely]] {
    //
    return -1;
  }
  stream.shutdown_write();
  jw_server_state.job_done.set();

  // === *** ============================
  k2::seek_ttl_to_shared_memory(std::to_string(reinterpret_cast<std::uintptr_t>(jw_server_state.request->get())), 100, 0).has_value(); // expire inner ttl
  return 0;
}
