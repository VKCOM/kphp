// Compiler for PHP (aka KPHP)
// Copyright (c) 2025 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "common/containers/final_action.h"
#include "runtime-common/core/allocator/script-allocator.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-common/core/std/containers.h"
#include "runtime-light/coroutine/event.h"
#include "runtime-light/coroutine/io-scheduler.h"
#include "runtime-light/coroutine/shared-task.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/coroutine/void-value.h"
#include "runtime-light/coroutine/when-any.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/stdlib/component/inter-component-session/details/function-wrapper.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/streams/stream.h"
#include "runtime-light/tl/tl-core.h"
#include "runtime-light/tl/tl-types.h"

namespace kphp::component::inter_component_session {

// The client for inter-component communication over a stream in a client-server manner
class client final {
  using query_id_type = uint64_t;
  using query2notifier_type = kphp::stl::map<query_id_type, kphp::coro::event, kphp::memory::script_allocator>;

public:
  enum class response_readiness : uint8_t { pending, ready };

private:
  struct refcountable_transport_type : public refcountable_php_classes<refcountable_transport_type> {
    kphp::component::stream stream;
  };
  using shared_transport_type = class_instance<refcountable_transport_type>;

  shared_transport_type transport;
  query_id_type query_count{};

  // ======== WRITER ========
  struct writer : public refcountable_php_classes<writer> {
    bool is_occupied{false};
    query_id_type occupied_by{0};
    query2notifier_type req_finish_notifier{};
    query2notifier_type transport_readiness_notifier{};
    kphp::stl::queue<query_id_type, kphp::memory::script_allocator> queue{};
    kphp::stl::map<query_id_type, int32_t, kphp::memory::script_allocator> req_status{};

    auto process_write(shared_transport_type t, query_id_type qid, std::span<const std::byte> payload) noexcept -> kphp::coro::task<void> {
      // Ensure that the notifier is present
      kphp::log::assertion(req_finish_notifier.contains(qid));

      // Wait until transport is available
      if (is_occupied) [[unlikely]] {
        transport_readiness_notifier.emplace(qid, kphp::coro::event{});
        queue.push(qid);
        co_await transport_readiness_notifier[qid];
      }
      // Ensure that transport is available
      kphp::log::assertion(is_occupied == false); // NOLINT
      // Capture the transport
      is_occupied = true;
      occupied_by = qid;

      // Write request size
      tl::InterComponentSessionRequestHeader req_header{.size = {payload.size_bytes()}};
      tl::storer tls{req_header.footprint()};
      req_header.store(tls);
      if (auto res{co_await t.get()->stream.write(tls.view())}; !res) [[unlikely]] {
        req_status[qid] = res.error();
        req_finish_notifier[qid].set();
        co_return;
      }

      // Ensure the transport is still held by this write
      kphp::log::assertion(is_occupied && occupied_by == qid);

      // Write payload
      if (auto res{co_await t.get()->stream.write(payload)}; !res) [[unlikely]] {
        req_status[qid] = res.error();
        req_finish_notifier[qid].set();
        co_return;
      }

      // Double-check transport ownership
      kphp::log::assertion(is_occupied && occupied_by == qid);

      // Release transport
      is_occupied = false;

      // Notify the next waiting query that the transport is available
      if (!queue.empty()) {
        auto q{queue.front()};
        queue.pop();
        transport_readiness_notifier[q].set();
      }

      req_status[qid] = k2::errno_ok;
      req_finish_notifier[qid].set();
      co_return;
    }

    static auto write(class_instance<writer> owner, shared_transport_type transport, query_id_type qid,
                      tl::storer payload) noexcept -> kphp::coro::task<std::expected<void, int32_t>> {
      auto& state{*owner.get()};
      state.req_finish_notifier.emplace(qid, kphp::coro::event{});

      // A frame must finish writing even if the querying fork is cancelled. The
      // detached writer owns both the serialized request and its writer state.
      static constexpr auto write_frame{
          [](class_instance<writer> frame_owner, shared_transport_type transport, query_id_type qid, tl::storer payload) noexcept -> kphp::coro::task<> {
            co_await frame_owner.get()->process_write(std::move(transport), qid, payload.view());
          }};
      kphp::coro::io_scheduler::get().start(write_frame(owner, std::move(transport), qid, std::move(payload)));
      co_await state.req_finish_notifier[qid];

      kphp::log::assertion(state.req_status.contains(qid));
      if (const auto status{state.req_status[qid]}; status != k2::errno_ok) {
        co_return std::unexpected{status};
      }
      co_return std::expected<void, int32_t>{};
    }
  };
  class_instance<writer> writer_state{};

  // ======== READER ========
  struct reader {
    struct refcountable_ctx_type : public refcountable_php_classes<refcountable_ctx_type> {
      query2notifier_type resp_finish_notifier{};
      kphp::stl::map<query_id_type, details::function_wrapper<std::span<std::byte>, size_t>, kphp::memory::script_allocator> query2resp_buffer_provider{};
      kphp::stl::map<query_id_type, std::span<std::byte>, kphp::memory::script_allocator> query2resp{};
      kphp::coro::event interrupted{};
      std::optional<int32_t> error{};
    };
    using shared_ctx_type = class_instance<refcountable_ctx_type>;

    // The following reader state is intended to be initialized once for a new client.
    // It is assumed that "copying" (ref count increase) will be the common case, rather than moving.
    shared_ctx_type ctx;
    kphp::coro::shared_task<void> interrupter;
    kphp::coro::shared_task<void> runner;

    reader(const shared_ctx_type& _ctx, shared_transport_type _t) noexcept
        : ctx(_ctx),
          interrupter(reader::wait_until_interrupt(_ctx)),
          runner(reader::run(_ctx, std::move(_t), interrupter)) {};

    static auto run(shared_ctx_type ctx, shared_transport_type t, kphp::coro::shared_task<void> interrupter) noexcept -> kphp::coro::shared_task<void> {
      static constexpr size_t DISCARD_CHUNK_SIZE{2048};
      tl::InterComponentSessionResponseHeader resp_header{};
      std::array<std::byte, resp_header.footprint()> resp_header_buf{};
      std::array<std::byte, DISCARD_CHUNK_SIZE> discard_buffer{};

      while (!ctx.get()->interrupted.is_set()) {
        // Read response header or interrupt
        auto read_header_res{co_await kphp::coro::when_any(t.get()->stream.read(resp_header_buf), interrupter)};
        // An interrupt has occurred
        if (std::holds_alternative<kphp::coro::void_value>(read_header_res)) [[unlikely]] {
          kphp::log::debug("reader has been interrupted");
          break;
        } else if (auto res{std::get<std::expected<size_t, int32_t>>(read_header_res)}; !res) [[unlikely]] {
          kphp::log::warning("an error occurred while reading the header from a stream: {}", res.error());
          ctx.get()->error = res.error();
          break;
        }

        // Parse response id and size
        tl::fetcher tlf{resp_header_buf};
        if (!resp_header.fetch(tlf)) [[unlikely]] {
          ctx.get()->error = k2::errno_einval;
          break;
        }
        const auto qid{resp_header.id.value};
        const auto size{static_cast<size_t>(resp_header.size.value)};
        kphp::log::debug("read {} bytes for query #{} ", size, qid);

        // Ensure that buffer for response is provided
        auto& buffer_providers{ctx.get()->query2resp_buffer_provider};
        const auto it_buffer_provider{buffer_providers.find(qid)};

        const auto resp{it_buffer_provider != buffer_providers.end() ? it_buffer_provider->second(size) : std::span<std::byte>{}};
        const auto buffer_at{[&buffer_providers, &discard_buffer, qid, size, resp](size_t offset) noexcept {
          if (buffer_providers.contains(qid)) [[likely]] {
            return resp.subspan(offset);
          }
          // The query can be cancelled while the reader is parked. Drain the rest
          // of the frame without touching its former owner's response buffer.
          return std::span<std::byte>{discard_buffer}.first(std::min(discard_buffer.size(), size - offset));
        }};
        if (auto res{co_await t.get()->stream.read(size, buffer_at)}; !res) [[unlikely]] {
          kphp::log::warning("an error occurred while reading the payload from a stream: {}", res.error());
          ctx.get()->error = res.error();
          break;
        }
        if (!buffer_providers.contains(qid)) {
          continue;
        }
        ctx.get()->query2resp[qid] = resp;
        kphp::log::assertion(ctx.get()->resp_finish_notifier.contains(qid));
        ctx.get()->resp_finish_notifier[qid].set();
      }

      // An error occurred, notify all waiting queries
      for (auto& [_, notifier] : ctx.get()->resp_finish_notifier) {
        if (!notifier.is_set()) [[unlikely]] {
          notifier.set();
        }
      }
    }

    // Dummy routine for waiting until an interrupt (stop) event occurs
    static auto wait_until_interrupt(shared_ctx_type ctx) noexcept -> kphp::coro::shared_task<void> {
      co_await ctx.get()->interrupted;
      co_return;
    }

    // Semantics of this method considers that the state will be changed. That is why it is not marked as `const`
    auto register_query(query_id_type qid, details::function_wrapper<std::span<std::byte>, size_t>&& buffer_provider) noexcept -> void { // NOLINT
      // We do not read a response twice
      kphp::log::assertion(ctx.get()->resp_finish_notifier.contains(qid) == false); // NOLINT

      // Register storage provider for a response
      ctx.get()->query2resp_buffer_provider.emplace(qid, std::move(buffer_provider));

      // Register notifier
      ctx.get()->resp_finish_notifier.emplace(qid, kphp::coro::event{});
    }
  } reader;

  explicit client(kphp::component::stream&& s) noexcept
      : transport(make_instance<refcountable_transport_type>(refcountable_transport_type{.stream = std::move(s)})),
        writer_state{make_instance<writer>()},
        reader({make_instance<reader::refcountable_ctx_type>(), transport}) {
    auto& scheduler{kphp::coro::io_scheduler::get()};
    // Interrupter is needed to immediately stop the reader at the end of the client's lifetime
    scheduler.start(reader.interrupter);
    // Run reader as a "service"
    scheduler.start(reader.runner);
  }

public:
  ~client() {
    // If client has been moved, skip shutting down the reader.
    // Otherwise, shut down the reader.
    if (query_count != std::numeric_limits<query_id_type>::max()) {
      reader.ctx.get()->interrupted.set();
    }
  }

  // 'transport' and 'reader' are designed to be allocated once as refcountable class instances.
  // Moving is similar to copying, but simply increases the reference count for the 'transport' and 'reader' fields.
  // This approach is motivated by the fact that the 'reader-service' cannot be easily moved because the 'reader-service' depends on the transport and cannot be
  // easily stopped.
  client(client&& other) noexcept
      : transport(other.transport), // NOLINT // Intentionally call of copy constructor for shared transport
        query_count(std::exchange(other.query_count, std::numeric_limits<query_id_type>::max())),
        writer_state{std::move(other.writer_state)},
        reader(other.reader) /* Intentionally call of copy constructor for shared reader  */ {}

  auto operator=(client&& other) noexcept -> client& {
    if (this != std::addressof(other)) {
      transport = other.transport; // Intentionally call of copy assignment for shared transport
      query_count = std::exchange(other.query_count, std::numeric_limits<query_id_type>::max());
      writer_state = std::move(other.writer_state);
      reader = other.reader; // Intentionally call of copy assignment for shared reader
    }
    return *this;
  }

  client(const client&) = delete;
  auto operator=(const client&) -> client& = delete;

  static inline auto create(std::string_view component_name) noexcept -> std::expected<client, int32_t>;

  template<std::invocable<size_t> B, std::invocable<std::span<std::byte>> R>
  requires std::is_convertible_v<std::invoke_result_t<B, size_t>, std::span<std::byte>> &&
               std::same_as<std::invoke_result_t<R, std::span<std::byte>>, client::response_readiness>
  auto query(tl::storer request, B response_buffer_provider, R response_handler) noexcept -> kphp::coro::task<std::expected<void, int32_t>>;

  template<std::invocable<size_t> B>
  requires std::is_convertible_v<std::invoke_result_t<B, size_t>, std::span<std::byte>>
  auto query(tl::storer request, B response_buffer_provider) noexcept -> kphp::coro::task<std::expected<std::span<std::byte>, int32_t>>;
};

inline auto client::create(std::string_view component_name) noexcept -> std::expected<client, int32_t> {
  auto expected{kphp::component::stream::open(component_name, k2::stream_kind::component)};
  if (!expected) [[unlikely]] {
    return std::unexpected{expected.error()};
  }
  // Create and move the stream into the session
  return std::expected<client, int32_t>{client{std::move(*expected)}};
}

template<std::invocable<size_t> B, std::invocable<std::span<std::byte>> R>
requires std::is_convertible_v<std::invoke_result_t<B, size_t>, std::span<std::byte>> &&
             std::same_as<std::invoke_result_t<R, std::span<std::byte>>, client::response_readiness>
auto client::query(tl::storer request, B response_buffer_provider, R response_handler) noexcept -> kphp::coro::task<std::expected<void, int32_t>> {
  // If any reader error has previously occurred
  if (reader.ctx.get() == nullptr) [[unlikely]] {
    co_return std::unexpected(k2::errno_eshutdown);
  }

  kphp::log::assertion(query_count < std::numeric_limits<query_id_type>::max());
  const auto query_id{query_count++};

  // Ensure that query will be invalidated after accidental cancellation
  const vk::final_action finalizer{[reader_ctx = reader.ctx, &query_id] noexcept { reader_ctx.get()->query2resp_buffer_provider.erase(query_id); }};

  // Register a new query and send the request
  reader.register_query(query_id, details::function_wrapper<std::span<std::byte>, size_t>{std::move(response_buffer_provider)});
  kphp::log::debug("client creates query #{}", query_id);
  if (auto res{co_await writer::write(writer_state, transport, query_id, std::move(request))}; !res) [[unlikely]] {
    co_return std::move(res);
  }
  kphp::log::debug("client wrote request for query #{}", query_id);

  auto response_readiness_status{response_readiness::pending};

  kphp::log::debug("client now is reading responses for query #{}", query_id);
  // Wait for a new response until the handler returns ready
  while (response_readiness_status != response_readiness::ready) {
    // Suspend on the response notifier
    co_await reader.ctx.get()->resp_finish_notifier[query_id];

    // First, unset the notifier
    reader.ctx.get()->resp_finish_notifier[query_id].unset();

    // If reader has been interrupted do not invoke the handler and finish normally
    if (reader.ctx.get()->interrupted.is_set()) {
      co_return std::expected<void, int32_t>{};
    }

    // If any reader error has occurred
    if (reader.ctx.get()->error) [[unlikely]] {
      co_return std::unexpected(*(reader.ctx.get()->error));
    }

    // Invoke handler and pass the response slice
    response_readiness_status = std::invoke(std::move(response_handler), reader.ctx.get()->query2resp[query_id]);
  }
  co_return std::expected<void, int32_t>{};
}

template<std::invocable<size_t> B>
requires std::is_convertible_v<std::invoke_result_t<B, size_t>, std::span<std::byte>>
auto client::query(tl::storer request, B response_buffer_provider) noexcept -> kphp::coro::task<std::expected<std::span<std::byte>, int32_t>> {
  std::span<std::byte> response{};
  auto res{
      co_await query(std::move(request), std::move(response_buffer_provider), [&response](std::span<std::byte> resp) noexcept -> client::response_readiness {
        response = resp;
        return response_readiness::ready;
      })};
  if (!res.has_value()) [[unlikely]] {
    co_return std::unexpected{res.error()};
  }
  co_return std::expected<std::span<std::byte>, int32_t>{response};
}

} // namespace kphp::component::inter_component_session
