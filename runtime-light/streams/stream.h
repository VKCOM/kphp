// Compiler for PHP (aka KPHP)
// Copyright (c) 2025 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include "runtime-light/coroutine/io-scheduler.h"
#include "runtime-light/coroutine/poll.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/metaprogramming/concepts.h"
#include "runtime-light/stdlib/diagnostics/logs.h"

namespace kphp::component {

class stream {
  bool m_non_blocking{false};
  k2::descriptor m_descriptor{k2::INVALID_PLATFORM_DESCRIPTOR};
  kphp::coro::io_scheduler& m_scheduler{kphp::coro::io_scheduler::get()};

  explicit stream(k2::descriptor descriptor) noexcept
      : m_descriptor(descriptor) {}

  auto read_non_blocking(std::span<std::byte> buf) const noexcept -> std::expected<size_t, int32_t>;
  auto write_non_blocking(std::span<const std::byte> buf) const noexcept -> std::expected<size_t, int32_t>;

public:
  stream(stream&& other) noexcept
      : m_descriptor(std::exchange(other.m_descriptor, k2::INVALID_PLATFORM_DESCRIPTOR)) {}

  auto operator=(stream&& other) noexcept -> stream& {
    if (this != std::addressof(other)) {
      reset(std::exchange(other.m_descriptor, k2::INVALID_PLATFORM_DESCRIPTOR));
    }
    return *this;
  }

  ~stream() {
    if (m_descriptor != k2::INVALID_PLATFORM_DESCRIPTOR) {
      reset(k2::INVALID_PLATFORM_DESCRIPTOR);
    }
  }

  stream(const stream&) = delete;
  auto operator=(const stream&) -> stream& = delete;

  static auto open(std::string_view target, k2::stream_kind stream_kind) noexcept -> std::expected<kphp::component::stream, int32_t>;
  template<kphp::concepts::duration duration_type = std::chrono::milliseconds>
  static auto accept(duration_type timeout = duration_type::zero()) noexcept -> kphp::coro::task<std::optional<kphp::component::stream>>;

  auto descriptor() const noexcept -> k2::descriptor;
  auto reset(k2::descriptor descriptor) noexcept -> void;
  auto status() const noexcept -> k2::StreamStatus;
  auto set_blocking(bool blocking) noexcept -> void;

  auto read(std::span<std::byte> buf) const noexcept -> kphp::coro::task<std::expected<size_t, int32_t>>;
  // Obtain a fresh destination after each poll. The caller may revoke a borrowed buffer while suspended.
  // The provider must return a non-empty span of at most size - offset bytes while there is data left to read.
  template<std::invocable<size_t> F>
  requires std::convertible_to<std::invoke_result_t<F, size_t>, std::span<std::byte>>
  auto read(size_t size, F buffer_at) const noexcept -> kphp::coro::task<std::expected<size_t, int32_t>>;
  template<std::invocable<std::span<const std::byte>> F>
  auto read_all(F f) const noexcept -> kphp::coro::task<std::expected<void, int32_t>>;

  auto write(std::span<const std::byte> buf) const noexcept -> kphp::coro::task<std::expected<size_t, int32_t>>;
  auto write_all(std::span<const std::byte> buf) const noexcept -> kphp::coro::task<std::expected<void, int32_t>>;
  auto shutdown_write() noexcept -> void; // mark it non-const to indicate that it actually changes the stream's state
};

// ================================================================================================

inline auto stream::read_non_blocking(std::span<std::byte> buf) const noexcept -> std::expected<size_t, int32_t> {
  switch (status().read_status) {
  case k2::IOStatus::IOBlocked:
    return std::expected<size_t, int32_t>{0};
  case k2::IOStatus::IOClosed:
    return std::unexpected{k2::errno_ebadfd};
  case k2::IOStatus::IOAvailable:
    return k2::read(m_descriptor, buf);
  }
}

inline auto stream::write_non_blocking(std::span<const std::byte> buf) const noexcept -> std::expected<size_t, int32_t> {
  switch (status().write_status) {
  case k2::IOStatus::IOBlocked:
    return std::expected<size_t, int32_t>{0};
  case k2::IOStatus::IOClosed:
    return std::unexpected{k2::errno_ebadfd};
  case k2::IOStatus::IOAvailable:
    return k2::write(m_descriptor, buf);
  }
}

inline auto stream::open(std::string_view target, k2::stream_kind stream_kind) noexcept -> std::expected<kphp::component::stream, int32_t> {
  int32_t errc{};
  k2::descriptor descriptor{k2::INVALID_PLATFORM_DESCRIPTOR};
  switch (stream_kind) {
  case k2::stream_kind::component:
    errc = k2::open(std::addressof(descriptor), target.size(), target.data());
    break;
  case k2::stream_kind::tcp:
    errc = k2::tcp_connect(std::addressof(descriptor), target.data(), target.size());
    break;
  case k2::stream_kind::udp:
    errc = k2::udp_connect(std::addressof(descriptor), target.data(), target.size());
    break;
  }

  if (errc != k2::errno_ok) [[unlikely]] {
    kphp::log::warning("failed to open a stream: name -> {}, stream kind -> {}, error code -> {}", target, std::to_underlying(stream_kind), errc);
    return std::unexpected{errc};
  }

  kphp::log::debug("opened a stream: name -> {}, descriptor -> {}", target, descriptor);
  return std::expected<kphp::component::stream, int32_t>{stream{descriptor}};
}

template<kphp::concepts::duration duration_type>
auto stream::accept(duration_type timeout) noexcept -> kphp::coro::task<std::optional<kphp::component::stream>> {
  const auto descriptor{co_await kphp::coro::io_scheduler::get().accept(timeout)};
  if (descriptor == k2::INVALID_PLATFORM_DESCRIPTOR) [[unlikely]] {
    kphp::log::warning("failed to accept a stream within a specified timeout: {}", timeout);
    co_return std::nullopt;
  }

  kphp::log::debug("accepted a stream: descriptor -> {}", descriptor);
  co_return stream{descriptor};
}

inline auto stream::descriptor() const noexcept -> k2::descriptor {
  return m_descriptor;
}

inline auto stream::reset(k2::descriptor descriptor) noexcept -> void {
  if (descriptor == m_descriptor) [[unlikely]] {
    return;
  }
  k2::free_descriptor(std::exchange(m_descriptor, descriptor));
}

inline auto stream::status() const noexcept -> k2::StreamStatus {
  k2::StreamStatus stream_status{};
  k2::stream_status(descriptor(), std::addressof(stream_status));
  return stream_status;
}

inline auto stream::set_blocking(bool blocking) noexcept -> void {
  m_non_blocking = !blocking;
}

inline auto stream::read(std::span<std::byte> buf) const noexcept -> kphp::coro::task<std::expected<size_t, int32_t>> {
  return read(buf.size(), [buf](size_t offset) noexcept { return buf.subspan(offset); });
}

template<std::invocable<size_t> F>
requires std::convertible_to<std::invoke_result_t<F, size_t>, std::span<std::byte>>
auto stream::read(size_t size, F buffer_at) const noexcept -> kphp::coro::task<std::expected<size_t, int32_t>> {
  if (m_non_blocking) {
    co_return read_non_blocking(std::invoke(buffer_at, 0));
  }

  for (size_t read{}; read < size;) {
    switch (co_await m_scheduler.poll(m_descriptor, kphp::coro::poll_op::read)) {
    case kphp::coro::poll_status::event:
      [[likely]] read += k2::read(m_descriptor, std::invoke(buffer_at, read));
      break;
    case kphp::coro::poll_status::closed:
      [[likely]] co_return std::expected<size_t, int32_t>{read};
    case kphp::coro::poll_status::error:
      co_return std::unexpected{k2::errno_efault};
    case kphp::coro::poll_status::timeout:
      co_return std::unexpected{k2::errno_ecanceled};
    }
  }
  co_return std::expected<size_t, int32_t>{size};
}

template<std::invocable<std::span<const std::byte>> F>
auto stream::read_all(F f) const noexcept -> kphp::coro::task<std::expected<void, int32_t>> {
  static constexpr size_t CHUNK_SIZE = 2048;
  std::array<std::byte, CHUNK_SIZE> chunk; // NOLINT

  for (;;) {
    auto expected{co_await read(chunk)};
    if (!expected || *expected == 0) {
      co_return expected.transform([](auto) noexcept {});
    }
    kphp::log::assertion(*expected <= CHUNK_SIZE);
    std::invoke(f, std::span<const std::byte>{chunk}.first(*expected));
  }
}

inline auto stream::write(std::span<const std::byte> buf) const noexcept -> kphp::coro::task<std::expected<size_t, int32_t>> {
  if (m_non_blocking) {
    co_return write_non_blocking(buf);
  }

  for (size_t written{}; written < buf.size();) {
    switch (co_await m_scheduler.poll(m_descriptor, kphp::coro::poll_op::write)) {
    case kphp::coro::poll_status::event:
      [[likely]] written += k2::write(m_descriptor, buf.subspan(written));
      break;
    case kphp::coro::poll_status::closed:
      [[likely]] co_return std::expected<size_t, int32_t>{written};
    case kphp::coro::poll_status::error:
      co_return std::unexpected{k2::errno_efault};
    case kphp::coro::poll_status::timeout:
      co_return std::unexpected{k2::errno_ecanceled};
    }
  }
  co_return std::expected<size_t, int32_t>{buf.size()};
}

inline auto stream::write_all(std::span<const std::byte> buf) const noexcept -> kphp::coro::task<std::expected<void, int32_t>> {
  auto expected{co_await write(buf)};
  if (!expected) [[unlikely]] {
    co_return std::unexpected{expected.error()};
  }

  if (*expected != buf.size()) [[unlikely]] {
    co_return std::unexpected{k2::errno_eshutdown};
  }
  co_return std::expected<void, int32_t>{};
}

inline auto stream::shutdown_write() noexcept -> void { // NOLINT
  k2::shutdown_write(m_descriptor);
}

} // namespace kphp::component
