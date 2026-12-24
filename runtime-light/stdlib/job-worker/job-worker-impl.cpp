// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-light/stdlib/job-worker/job-worker-impl.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include "common/containers/final_action.h"
#include "common/wrappers/overloaded.h"
#include "runtime-common/core/allocator/pool-allocator.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-light/coroutine/io-scheduler.h"
#include "runtime-light/coroutine/shared-task.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/server/job-worker/job-worker-server-state.h"
#include "runtime-light/server/job-worker/metrics.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/fork/fork-functions.h"
#include "runtime-light/stdlib/job-worker/job-worker-api.h"
#include "runtime-light/stdlib/job-worker/job-worker-reply.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"
#include "runtime-light/stdlib/job-worker/shared-memory-owner.h"
#include "runtime-light/stdlib/visitors/instance-deep-copy-visitor.h"
#include "runtime-light/stdlib/visitors/instance-deep-estimate-size-visitor.h"
#include "runtime-light/streams/stream.h"
#include "runtime-light/tl/tl-core.h"
#include "runtime-light/tl/tl-functions.h"
#include "runtime-light/tl/tl-types.h"

namespace kphp::jw {

namespace {

constexpr const char* JOB_WORKER_COMPONENT_NAME{"_self"};

using timeout_type = std::chrono::duration<double>;
constexpr timeout_type MIN_TIMEOUT{std::chrono::milliseconds{50}};
constexpr timeout_type MAX_TIMEOUT{std::chrono::days{1}};

enum class instance_publish_error : uint8_t {
  invalid_instance,
  allocation_failed,
  publish_failed,
};

class_instance<C$KphpJobWorkerResponse> make_job_worker_error(JobWorkerError error_code, std::string_view error_message) noexcept {
  auto error{make_instance<C$KphpJobWorkerResponseError>()};
  if (!error_message.empty()) {
    error.get()->error = string{error_message.data(), static_cast<string::size_type>(error_message.size())};
  }
  error.get()->error_code = std::to_underlying(error_code);
  return error;
}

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

uint64_t generate_nonce() noexcept {
  uint64_t nonce{};
  k2::os_rnd(sizeof(nonce), std::addressof(nonce));
  return nonce;
}

struct published_instance final {
  k2::shared_memory_owner memory;
  tl::JobWorkerSharedMemoryKey key;
};

// shared memory layout: class_instance shell | inner data
template<typename InstanceType>
std::expected<published_instance, instance_publish_error> deep_copy_and_publish_instance(const class_instance<InstanceType>& instance, shared_memory_kind kind,
                                                                                         uint64_t nonce) noexcept {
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

  const tl::JobWorkerSharedMemoryKey key{.address = {.value = reinterpret_cast<uint64_t>(mem)}, .nonce = {.value = nonce}};
  const auto name{format_shared_memory_key(kind, key)};
  const bool publish_as_mut{kind == shared_memory_kind::request};
  if (auto publish_result{alloc_result->publish(name, 0, publish_as_mut, true)}; !publish_result.has_value()) [[unlikely]] {
    kphp::log::warning("failed to publish job worker shared memory: class -> {}, error code -> {}", instance.get_class(), publish_result.error());
    return std::unexpected{instance_publish_error::publish_failed};
  }

  return published_instance{.memory = std::move(*alloc_result), .key = key};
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

    alignas(uint64_t) std::array<std::byte, tl::K2InvokeJobWorkerResponse{}.footprint()> response_buffer{};
    auto read_result{co_await kphp::forks::id_managed(stream.read(std::span<std::byte>{response_buffer}))};
    // the job worker holds its own reference to the request until it exits
    request_owner.reset();
    if (!read_result.has_value() || read_result.value() != response_buffer.size()) {
      co_return make_job_worker_error(JobWorkerError::nothing_replied_error, "job worker didn't reply");
    }

    tl::fetcher response_fetcher{std::span<const std::byte>{response_buffer}};
    tl::K2InvokeJobWorkerResponse tl_response{};
    if (!tl_response.fetch(response_fetcher)) {
      co_return make_job_worker_error(JobWorkerError::nothing_replied_error, "invalid job worker response");
    }

    const auto key{format_shared_memory_key(shared_memory_kind::response, tl_response.response_key)};
    auto expected_result{k2::shared_memory_get(key)};
    if (!expected_result.has_value()) {
      co_return make_job_worker_error(JobWorkerError::nothing_replied_error, "invalid job worker response");
    }
    std::span<const std::byte> response_memory{*expected_result};

    auto response_memory_releaser{
        vk::final_action{[mem = response_memory.data()]() noexcept { kphp::log::assertion(k2::shared_memory_release(mem).has_value()); }}};
    if (response_memory.size() < sizeof(class_instance<C$KphpJobWorkerResponse>)) {
      co_return make_job_worker_error(JobWorkerError::nothing_replied_error, "invalid job worker response");
    }
    auto* response_wrapper{reinterpret_cast<class_instance<C$KphpJobWorkerResponse>*>(const_cast<std::byte*>(response_memory.data()))};
    auto response{*response_wrapper};

    kphp::visitors::instance_deep_copy_visitor copy_visitor{};
    if (!copy_visitor.process_instance(response)) [[unlikely]] {
      co_return make_job_worker_error(JobWorkerError::nothing_replied_error, "failed to deep-copy job worker response");
    }
    co_return response;
  }(std::move(stream), std::move(request_memory))};

  return kphp::forks::start<class_instance<C$KphpJobWorkerResponse>>(std::move(waiter));
}

Optional<int64_t> start_one_job_worker(published_instance request, timeout_type timeout, bool no_reply,
                                       tl::JobWorkerSharedMemoryKey common_piece_key = {}) noexcept {
  if (!job_workers_api_allowed()) {
    return false;
  }
  if (request.memory.is_null()) {
    kphp::log::warning("can't send job: the request shared memory shouldn't be null");
    return false;
  }

  // === stream ============================
  auto expected_stream{kphp::component::stream::open(JOB_WORKER_COMPONENT_NAME, k2::stream_kind::component)};
  if (!expected_stream.has_value()) [[unlikely]] {
    return false;
  }
  auto stream{std::move(*expected_stream)};

  const auto& request_wrapper{*reinterpret_cast<const class_instance<C$KphpJobWorkerRequest>*>(request.memory.get())};
  if (request_wrapper.get() == nullptr) {
    kphp::log::warning("can't send job: the request object shouldn't be null");
    return false;
  }
  const tl::K2InvokeJobWorkerRequest tl_request{
      .no_reply = {.value = no_reply}, .timeout = {.value = timeout.count()}, .request_key = request.key, .common_piece_key = common_piece_key};
  tl::storer tls{tl_request.footprint()};
  tl_request.store(tls);

  // We rely on being able to write the entire TL request to the stream in one non-blocking call.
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
    return start_no_reply_task(std::move(stream), std::move(request.memory));
  }
  return start_waiter_task(std::move(stream), std::move(request.memory));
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

reply::cleanup_task_or_error write_response(reply::pending& pending, const class_instance<C$KphpJobWorkerResponse>& response) noexcept {
  // === shared memory ============================
  auto published_response{deep_copy_and_publish_instance(response, shared_memory_kind::response, generate_nonce())};
  if (!published_response.has_value()) {
    switch (published_response.error()) {
    case instance_publish_error::invalid_instance:
      return std::unexpected{JobWorkerError::store_response_incorrect_call_error};
    case instance_publish_error::allocation_failed:
      return std::unexpected{JobWorkerError::store_response_too_big_error};
    case instance_publish_error::publish_failed:
      return std::unexpected{JobWorkerError::store_response_cant_send_error};
    }
  }

  // === stream ============================
  const tl::K2InvokeJobWorkerResponse tl_response{.response_key = published_response->key};
  tl::storer tls{tl_response.footprint()};
  tl_response.store(tls);

  // We rely on being able to write the entire TL response to the stream in one non-blocking call.
  const auto write_result{pending.stream.write_non_blocking(tls.view())};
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
  return [](kphp::component::stream _response_stream, k2::shared_memory_owner response_shared_memory) noexcept -> kphp::coro::shared_task<> {
    // The shared task can outlive its execution. Release both resources before final_suspend.
    auto response_stream{std::move(_response_stream)};
    co_await kphp::coro::io_scheduler::get().poll(response_stream.descriptor(), kphp::coro::poll_op::close);
    response_shared_memory.reset();
  }(std::move(pending.stream), std::move(published_response->memory));
}

} // namespace

kphp::stl::string<kphp::memory::script_allocator> format_shared_memory_key(shared_memory_kind kind, const tl::JobWorkerSharedMemoryKey& key) noexcept {
  static constexpr std::string_view PREFIX{"#job-worker/"};
  static constexpr size_t UINT64_HEX_DIGITS{16};
  kphp::stl::string<kphp::memory::script_allocator> name;
  name.reserve(PREFIX.size() + 1 + 1 + UINT64_HEX_DIGITS + 1 + UINT64_HEX_DIGITS);
  std::format_to(std::back_inserter(name), "{}{}/{:016x}/{:016x}", PREFIX, std::to_underlying(kind), key.address.value, key.nonce.value);
  return name;
}

// === Client =====================================================================================

Optional<int64_t> start(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s, bool no_reply) noexcept {
  if (!job_workers_api_allowed()) {
    return false;
  }
  if (request.is_null()) {
    kphp::log::warning("can't send job: the request shouldn't be null");
    return false;
  }
  const auto normalized_timeout{normalize_job_timeout(timeout_type{timeout_s})};
  if (!normalized_timeout.has_value()) [[unlikely]] {
    return false;
  }

  auto published_request{deep_copy_and_publish_instance(request, shared_memory_kind::request, generate_nonce())};
  if (!published_request.has_value()) {
    return false;
  }

  return start_one_job_worker(std::move(*published_request), *normalized_timeout, no_reply);
}

array<Optional<int64_t>> start_multi(const array<class_instance<C$KphpJobWorkerRequest>>& requests, double timeout_s) noexcept {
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
  const auto batch_nonce{generate_nonce()};
  published_instance common_piece{};
  if (!common_shared_memory_piece.is_null()) {
    auto published_common_piece{deep_copy_and_publish_instance(common_shared_memory_piece, shared_memory_kind::common_piece, batch_nonce)};
    if (!published_common_piece.has_value()) {
      return {};
    }
    common_piece = std::move(*published_common_piece);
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
    auto published_request{deep_copy_and_publish_instance(request, shared_memory_kind::request, batch_nonce)};
    request_inner.set_shared_memory_piece(original_shared_memory_piece);

    if (!published_request.has_value()) {
      result.set_value(it.get_key(), false);
      continue;
    }

    // Leave the copy detached. Each worker attaches the common piece after acquiring both blocks.
    const auto job_id{start_one_job_worker(std::move(*published_request), *timeout, false, common_piece.key)};
    any_job_started = any_job_started || job_id.has_value();
    result.set_value(it.get_key(), job_id);
  }

  if (any_job_started && !common_piece.memory.is_null()) {
    kphp::log::assertion(kphp::coro::io_scheduler::get().spawn(release_common_memory(result, std::move(common_piece.memory))));
  }

  return result;
}

// === Server =====================================================================================

reply::cleanup_task_or_error try_send_response(reply::state& reply_state, const class_instance<C$KphpJobWorkerResponse>& response) noexcept {
  const overloaded visitor{
      [&response](reply::not_requested) noexcept {
        kphp::log::warning("can't store job response {}: job has no-reply flag", response.get_class());
        return std::unexpected{JobWorkerError::store_response_cant_send_error};
      },
      [&response](reply::pending& pending) noexcept { return write_response(pending, response); },
      [&response](const reply::sent&) noexcept {
        kphp::log::warning("can't store job response {}: the reply has already been sent", response.get_class());
        return std::unexpected{JobWorkerError::store_response_cant_send_error};
      },
  };
  auto cleanup{std::visit<reply::cleanup_task_or_error>(visitor, reply_state)};
  if (cleanup.has_value()) {
    reply_state.emplace<reply::sent>(*cleanup);
  }
  return cleanup;
}

kphp::coro::task<> finish_reply_or_send_error(reply_error error) noexcept {
  auto& reply_state{JobWorkerServerInstanceState::get().reply};
  if (std::holds_alternative<reply::pending>(reply_state)) {
    // On success, try_send_response stores the cleanup task in reply::sent.
    std::ignore = try_send_response(reply_state, make_job_worker_error(error.code, error.message));
  }

  if (const auto* sent{std::get_if<reply::sent>(&reply_state)}) {
    co_await sent->cleanup;
  }
}

} // namespace kphp::jw
