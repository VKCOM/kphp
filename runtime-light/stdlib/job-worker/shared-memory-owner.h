// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>

#include "common/mixin/movable_only.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/stdlib/diagnostics/logs.h"

namespace k2 {

class shared_memory_owner final : private vk::movable_only {
private:
  struct deleter {
    void operator()(std::byte* memory) const noexcept {
      kphp::log::assertion(k2::shared_memory_release(memory).has_value());
    }
  };

  std::unique_ptr<std::byte, deleter> m_memory;

  explicit shared_memory_owner(std::byte* memory) noexcept
      : m_memory{memory} {}

public:
  shared_memory_owner() noexcept = default;

  static std::expected<shared_memory_owner, int32_t> alloc(size_t size) noexcept {
    auto result{k2::shared_memory_alloc(size)};
    if (!result.has_value()) [[unlikely]] {
      return std::unexpected{result.error()};
    }
    return shared_memory_owner{static_cast<std::byte*>(*result)};
  }

  std::expected<void, int32_t> publish(std::string_view name, uint64_t ttl, bool as_mut, bool ignore_if_exist) noexcept {
    auto result{k2::shared_memory_publish(name, m_memory.get(), ttl, as_mut, ignore_if_exist)};
    if (!result.has_value()) [[unlikely]] {
      const auto released{k2::shared_memory_release(m_memory.release())};
      kphp::log::assertion(released.has_value() || released.error() == k2::errno_enoent);
    }
    return result;
  }

  std::byte* get() const noexcept {
    return m_memory.get();
  }

  bool is_null() const noexcept {
    return m_memory == nullptr;
  }

  void reset() noexcept {
    m_memory.reset();
  }
};

} // namespace k2
