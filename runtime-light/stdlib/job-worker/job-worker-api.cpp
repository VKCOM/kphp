// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-light/stdlib/job-worker/job-worker-api.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>

#include "common/containers/final_action.h"
#include "runtime-common/core/allocator/pool-allocator.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-light/coroutine/io-scheduler.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/server/job-worker/job-worker-server-state.h"
#include "runtime-light/server/job-worker/metrics.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/fork/fork-functions.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"
#include "runtime-light/stdlib/job-worker/shared-memory-owner.h"
#include "runtime-light/stdlib/visitors/instance-deep-copy-visitor.h"
#include "runtime-light/stdlib/visitors/instance-deep-estimate-size-visitor.h"
#include "runtime-light/streams/stream.h"
#include "runtime-light/tl/tl-core.h"
#include "runtime-light/tl/tl-functions.h"
#include "runtime-light/tl/tl-types.h"

constexpr const char* JOB_WORKER_COMPONENT_NAME{"job-worker"};

using timeout_type = std::chrono::duration<double>;
constexpr timeout_type MIN_TIMEOUT{std::chrono::milliseconds{50}};
constexpr timeout_type MAX_TIMEOUT{std::chrono::days{1}};

namespace {

enum class instance_publish_error : uint8_t {
  invalid_instance,
  allocation_failed,
  publish_failed,
};

bool job_workers_api_allowed() noexcept {
  if (!f$is_kphp_job_workers_enabled()) {
    kphp::log::warning("can't send job: job workers disabled");
    return false;
  }
  return true;
}

std::optional<timeout_type> normalize_job_timeout(timeout_type timeout) noexcept {
  if (std::isnan(timeout.count())) [[unlikely]] {
    kphp::log::warning("can't send job: timeout is NaN");
    return std::nullopt;
  }
  if (timeout < timeout_type::zero()) {
    return MAX_TIMEOUT;
  }

  const auto normalized{std::clamp(timeout, MIN_TIMEOUT, MAX_TIMEOUT)};
  if (normalized != timeout) {
    kphp::log::warning("timeout value was clamped to [{}s; {}s]", MIN_TIMEOUT.count(), MAX_TIMEOUT.count());
  }
  return normalized;
}

// shared memory layout: class_instance shell | inner data
template<typename InstanceType>
std::expected<k2::shared_memory_owner, instance_publish_error> deep_copy_and_publish_instance(const class_instance<InstanceType>& instance,
                                                                                              bool publish_as_mut) noexcept {
  if (instance.is_null()) {
    return std::unexpected{instance_publish_error::invalid_instance};
  }
  using instance_type = std::decay_t<decltype(instance)>;

  instance_type instance_copy{instance};

  kphp::visitors::instance_deep_estimate_size_visitor estimate_size_visitor{};
  if (!estimate_size_visitor.process_instance(instance_copy)) [[unlikely]] {
    kphp::log::warning("failed to estimate job worker instance size: class -> {}", instance.get_class());
    return std::unexpected{instance_publish_error::invalid_instance};
  }
  const size_t estimated_size{estimate_size_visitor.get_estimated_size()};
  constexpr size_t instance_size{sizeof(instance_type)};
  const size_t shared_memory_size{instance_size + estimated_size};

  auto alloc_result{k2::shared_memory_owner::alloc(shared_memory_size)};
  if (!alloc_result.has_value()) [[unlikely]] {
    kphp::log::warning("failed to allocate job worker shared memory: class -> {}, size -> {}, error code -> {}", instance.get_class(), shared_memory_size,
                       alloc_result.error());
    return std::unexpected{instance_publish_error::allocation_failed};
  }
  std::byte* const mem{alloc_result->get()};

  // deep-copy the object graph into the inner area and pin all copies with ExtraRefCnt::for_job_worker_communication
  // copies are never freed individually because the platform owns the shared memory block
  kphp::memory::pool_allocator allocator{kphp::memory::pool_allocator::external_memory{}, std::next(mem, instance_size), estimated_size,
                                         /*oom_handling_mem_size=*/0};
  if (!kphp::visitors::copy_instance_into_pool(instance_copy, allocator, ExtraRefCnt::for_job_worker_communication)) [[unlikely]] {
    kphp::log::warning("failed to deep-copy job worker instance into shared memory: class -> {}, estimated size -> {}", instance.get_class(), estimated_size);
    return std::unexpected{instance_publish_error::invalid_instance};
  }
  std::construct_at(reinterpret_cast<instance_type*>(mem), std::move(instance_copy));

  auto* wrapper{reinterpret_cast<instance_type*>(mem)}; // NOLINT(performance-no-int-to-ptr)
  const auto key{kphp::jw::make_shared_memory_key(reinterpret_cast<uint64_t>(wrapper->get()))};
  if (auto publish_result{alloc_result->publish(key, 0, publish_as_mut, true)}; !publish_result.has_value()) [[unlikely]] {
    kphp::log::warning("failed to publish job worker shared memory: class -> {}, error code -> {}", instance.get_class(), publish_result.error());
    return std::unexpected{instance_publish_error::publish_failed};
  }

  return std::move(*alloc_result);
}

int64_t start_no_reply_task(kphp::component::stream stream, k2::shared_memory_owner request_memory) noexcept {
  auto cleanup{[](kphp::component::stream stream, k2::shared_memory_owner request_memory) noexcept -> kphp::coro::task<> {
    // the no-reply server closes the stream once it has acquired its own reference to the request
    // keep the client's reference until then
    co_await stream.read_all([](std::span<const std::byte>) noexcept {});
    request_memory.reset();
  }(std::move(stream), std::move(request_memory))};
  kphp::log::assertion(kphp::coro::io_scheduler::get().spawn(std::move(cleanup)));
  return 0;
}

int64_t start_waiter_task(kphp::component::stream stream, k2::shared_memory_owner request_memory) noexcept {
  auto waiter{[](kphp::component::stream _stream, k2::shared_memory_owner request_owner) noexcept -> kphp::coro::task<class_instance<C$KphpJobWorkerResponse>> {
    // close the stream at co_return so the server can release its response memory
    // the coroutine frame may outlive the completed waiter
    auto stream{std::move(_stream)};

    std::array<std::byte, tl::K2InvokeJobWorkerResponse{}.footprint()> response_buffer{};
    auto read_result{co_await kphp::forks::id_managed(stream.read(std::span<std::byte>{response_buffer}))};
    // the job worker holds its own reference to the request until it exits
    request_owner.reset();
    if (!read_result.has_value() || read_result.value() != response_buffer.size()) {
      co_return kphp::jw::make_job_worker_error(JobWorkerError::nothing_replied_error, "job worker didn't reply");
    }

    tl::fetcher response_fetcher{std::span<const std::byte>{response_buffer}};
    tl::K2InvokeJobWorkerResponse tl_response{};
    if (!tl_response.fetch(response_fetcher) || tl_response.response_key_suffix.value == 0) {
      co_return kphp::jw::make_job_worker_error(JobWorkerError::nothing_replied_error, "invalid job worker response");
    }

    auto expected_result{k2::shared_memory_get(kphp::jw::make_shared_memory_key(tl_response.response_key_suffix.value))};
    if (!expected_result.has_value()) {
      co_return kphp::jw::make_job_worker_error(JobWorkerError::nothing_replied_error, "invalid job worker response");
    }
    std::span<const std::byte> response_memory{*expected_result};

    auto response_memory_releaser{
        vk::final_action{[mem = response_memory.data()]() noexcept { kphp::log::assertion(k2::shared_memory_release(mem).has_value()); }}};
    if (response_memory.size() < sizeof(class_instance<C$KphpJobWorkerResponse>)) {
      co_return kphp::jw::make_job_worker_error(JobWorkerError::nothing_replied_error, "invalid job worker response");
    }
    auto* response_wrapper{reinterpret_cast<class_instance<C$KphpJobWorkerResponse>*>(const_cast<std::byte*>(response_memory.data()))};
    auto response{*response_wrapper};

    kphp::visitors::instance_deep_copy_visitor copy_visitor{};
    if (!copy_visitor.process_instance(response)) [[unlikely]] {
      co_return kphp::jw::make_job_worker_error(JobWorkerError::nothing_replied_error, "failed to deep-copy job worker response");
    }
    co_return response;
  }(std::move(stream), std::move(request_memory))};

  return kphp::forks::start<class_instance<C$KphpJobWorkerResponse>>(std::move(waiter));
}

Optional<int64_t> start_one_job_worker(k2::shared_memory_owner request_memory, timeout_type timeout, bool no_reply,
                                       bool shared_memory_piece_is_external) noexcept {
  if (!job_workers_api_allowed()) {
    return false;
  }
  if (request_memory.is_null()) {
    kphp::log::warning("can't send job: the request shared memory shouldn't be null");
    return false;
  }

  // === stream ============================
  auto expected_stream{kphp::component::stream::open(JOB_WORKER_COMPONENT_NAME, k2::stream_kind::component)};
  if (!expected_stream.has_value()) [[unlikely]] {
    return false;
  }
  auto stream{std::move(*expected_stream)};

  const auto& request_wrapper{*reinterpret_cast<const class_instance<C$KphpJobWorkerRequest>*>(request_memory.get())};
  if (request_wrapper.get() == nullptr) {
    kphp::log::warning("can't send job: the request object shouldn't be null");
    return false;
  }
  const tl::K2InvokeJobWorkerRequest tl_request{.timeout = {.value = timeout.count()},
                                                .request_key_suffix = {.value = reinterpret_cast<uint64_t>(request_wrapper.get())},
                                                .no_reply = {.value = no_reply},
                                                .shared_memory_piece_is_external = {.value = shared_memory_piece_is_external}};
  tl::storer tls{tl_request.footprint()};
  tl_request.store(tls);

  const auto write_result{stream.write_non_blocking(tls.view())};
  if (!write_result.has_value()) [[unlikely]] {
    kphp::log::warning("can't send job {}: failed to write request to stream, error code -> {}", request_wrapper.get_class(), write_result.error());
    return false;
  }
  if (*write_result != tls.view().size()) [[unlikely]] {
    kphp::log::warning("can't send job {}: incomplete request write, written size -> {}, expected size -> {}", request_wrapper.get_class(), *write_result,
                       tls.view().size());
    return false;
  }

  // signal the end of the request to the server's read_all without closing the response side
  stream.shutdown_write();

  // === *** ============================
  if (no_reply) {
    return start_no_reply_task(std::move(stream), std::move(request_memory));
  }
  return start_waiter_task(std::move(stream), std::move(request_memory));
}

Optional<int64_t> kphp_job_worker_start_impl(const class_instance<C$KphpJobWorkerRequest>& request, timeout_type timeout, bool no_reply) noexcept {
  if (!job_workers_api_allowed()) {
    return false;
  }
  if (request.is_null()) {
    kphp::log::warning("can't send job: the request shouldn't be null");
    return false;
  }
  const auto normalized_timeout{normalize_job_timeout(timeout)};
  if (!normalized_timeout.has_value()) [[unlikely]] {
    return false;
  }

  auto expected_request_memory{deep_copy_and_publish_instance(request, true)};
  if (!expected_request_memory.has_value()) {
    return false;
  }

  return start_one_job_worker(std::move(*expected_request_memory), *normalized_timeout, no_reply, false);
}

kphp::coro::task<> release_common_memory(array<Optional<int64_t>> job_ids, k2::shared_memory_owner common_shared_memory) noexcept {
  // keep the common piece alive until all started jobs have replied or closed their streams
  // wait_concurrently waits for the waiter tasks without consuming their results
  for (const auto& it : std::as_const(job_ids)) {
    const auto& job_id{it.get_value()};
    if (job_id.has_value()) {
      kphp::log::assertion(co_await f$wait_concurrently(job_id.val()));
    }
  }
  common_shared_memory.reset();
}

} // namespace

// === Client =====================================================================================

Optional<int64_t> f$kphp_job_worker_start(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s) noexcept {
  return kphp_job_worker_start_impl(request, timeout_type{timeout_s}, false);
}

bool f$kphp_job_worker_start_no_reply(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s) noexcept {
  return kphp_job_worker_start_impl(request, timeout_type{timeout_s}, true).has_value();
}

array<Optional<int64_t>> f$kphp_job_worker_start_multi(const array<class_instance<C$KphpJobWorkerRequest>>& requests, double timeout_s) noexcept {
  if (!job_workers_api_allowed() || requests.empty()) {
    return {};
  }

  const auto timeout{normalize_job_timeout(timeout_type{timeout_s})};
  if (!timeout.has_value()) [[unlikely]] {
    return {};
  }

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
  k2::shared_memory_owner common_shared_memory{};
  if (!common_shared_memory_piece.is_null()) {
    auto expected_common_memory{deep_copy_and_publish_instance(common_shared_memory_piece, false)};
    if (!expected_common_memory.has_value()) {
      return {};
    }
    common_shared_memory = std::move(*expected_common_memory);
  }
  bool any_job_started{};
  array<Optional<int64_t>> result{requests.size()};

  for (const auto& it : requests) {
    const auto& request{it.get_value()};
    kphp::log::assertion(request.get() != nullptr);
    auto& request_inner{*request.get()};

    // temporarily detach the common piece to avoid copying it into each request
    // restore the original request even if the copy fails
    auto original_shared_memory_piece{request_inner.get_shared_memory_piece()};
    request_inner.set_shared_memory_piece({});
    auto expected_request_memory{deep_copy_and_publish_instance(request, true)};
    request_inner.set_shared_memory_piece(original_shared_memory_piece);

    if (!expected_request_memory.has_value()) {
      result.set_value(it.get_key(), false);
      continue;
    }

    if (!common_shared_memory.is_null()) {
      // attach the same separately published common piece to every copied request
      auto* copied_request{reinterpret_cast<class_instance<C$KphpJobWorkerRequest>*>(expected_request_memory->get())};
      const auto& shared_memory_piece{*reinterpret_cast<const class_instance<C$KphpJobWorkerSharedMemoryPiece>*>(common_shared_memory.get())};
      copied_request->get()->set_shared_memory_piece(shared_memory_piece);
    }
    const auto job_id{start_one_job_worker(std::move(*expected_request_memory), *timeout, false, !common_shared_memory.is_null())};
    any_job_started = any_job_started || job_id.has_value();
    result.set_value(it.get_key(), job_id);
  }

  if (any_job_started && !common_shared_memory.is_null()) {
    kphp::log::assertion(kphp::coro::io_scheduler::get().spawn(release_common_memory(result, std::move(common_shared_memory))));
  }

  return result;
}

// === Server =====================================================================================

kphp::coro::task<> kphp::jw::send_error_response(JobWorkerError error_code, const char* message) noexcept {
  auto& jw_server_state{JobWorkerServerInstanceState::get()};
  if (jw_server_state.no_reply || !jw_server_state.stream.has_value()) {
    co_return;
  }

  if (auto cleanup{send_response(make_job_worker_error(error_code, message))}; cleanup.has_value()) {
    co_await std::move(*cleanup);
  }
}

class_instance<C$KphpJobWorkerRequest> f$kphp_job_worker_fetch_request() noexcept {
  if (!f$is_kphp_job_workers_enabled()) {
    kphp::log::warning("can't fetch job: job workers disabled");
    return {};
  }
  auto& jw_server_state{JobWorkerServerInstanceState::get()};
  if (jw_server_state.request == nullptr) {
    kphp::log::warning("can't fetch job: there is no job request");
    return {};
  }
  return *jw_server_state.request;
}

std::expected<kphp::coro::task<>, JobWorkerError> kphp::jw::send_response(const class_instance<C$KphpJobWorkerResponse>& response) noexcept {
  auto& jw_server_state{JobWorkerServerInstanceState::get()};
  if (jw_server_state.no_reply) [[unlikely]] {
    kphp::log::warning("can't store job response {}: job has no-reply flag", response.get_class());
    return std::unexpected{JobWorkerError::store_response_cant_send_error};
  }
  if (!jw_server_state.stream.has_value()) [[unlikely]] {
    kphp::log::warning("can't store job response {}: the reply has already been sent", response.get_class());
    return std::unexpected{JobWorkerError::store_response_cant_send_error};
  }

  // === shared memory ============================
  auto expected_response_shared_memory{deep_copy_and_publish_instance(response, false)};
  if (!expected_response_shared_memory.has_value()) {
    switch (expected_response_shared_memory.error()) {
    case instance_publish_error::invalid_instance:
      return std::unexpected{JobWorkerError::store_response_incorrect_call_error};
    case instance_publish_error::allocation_failed:
      return std::unexpected{JobWorkerError::store_response_too_big_error};
    case instance_publish_error::publish_failed:
      return std::unexpected{JobWorkerError::store_response_cant_send_error};
    }
  }

  // === stream ============================
  auto& stream{jw_server_state.stream.value()};

  auto* response_wrapper{reinterpret_cast<class_instance<C$KphpJobWorkerResponse>*>(expected_response_shared_memory->get())};
  const tl::K2InvokeJobWorkerResponse tl_response{.response_key_suffix = {.value = reinterpret_cast<uint64_t>(response_wrapper->get())}};
  tl::storer tls{tl_response.footprint()};
  tl_response.store(tls);

  const auto write_result{stream.write_non_blocking(tls.view())};
  if (!write_result.has_value()) [[unlikely]] {
    kphp::log::warning("can't store job response {}: failed to write response to stream, error code -> {}", response.get_class(), write_result.error());
    return std::unexpected{JobWorkerError::store_response_cant_send_error};
  }
  if (*write_result != tls.view().size()) [[unlikely]] {
    kphp::log::warning("can't store job response {}: incomplete response write, written size -> {}, expected size -> {}", response.get_class(), *write_result,
                       tls.view().size());
    return std::unexpected{JobWorkerError::store_response_cant_send_error};
  }
  metrics::report_response_time();

  // === *** ============================
  // keep the worker and the published response alive until the client reads the response and closes the stream
  // otherwise the response may be released before the client acquires its own shared memory reference
  return [](kphp::component::stream stream, k2::shared_memory_owner response_shared_memory) noexcept -> kphp::coro::task<> {
    co_await kphp::coro::io_scheduler::get().poll(stream.descriptor(), kphp::coro::poll_op::close);
    response_shared_memory.reset();
    co_return;
  }(std::exchange(jw_server_state.stream, std::nullopt).value(), std::move(*expected_response_shared_memory));
}

int64_t f$kphp_job_worker_store_response(const class_instance<C$KphpJobWorkerResponse>& response) noexcept {
  auto& jw_server_state{JobWorkerServerInstanceState::get()};
  if (response.is_null()) {
    kphp::log::warning("can't store job response: the response shouldn't be null");
    return std::to_underlying(JobWorkerError::store_response_incorrect_call_error);
  }
  if (!f$is_kphp_job_workers_enabled()) {
    kphp::log::warning("can't store job response {}: job workers disabled", response.get_class());
    return std::to_underlying(JobWorkerError::store_response_incorrect_call_error);
  }
  if (jw_server_state.request == nullptr) {
    kphp::log::warning("can't store job response {}: this is not a job request", response.get_class());
    return std::to_underlying(JobWorkerError::store_response_incorrect_call_error);
  }

  auto cleanup{kphp::jw::send_response(response)};
  if (!cleanup.has_value()) {
    return std::to_underlying(cleanup.error());
  }

  kphp::log::assertion(kphp::coro::io_scheduler::get().spawn(std::move(*cleanup)));
  return 0;
}
