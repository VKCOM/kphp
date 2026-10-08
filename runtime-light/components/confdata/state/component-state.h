// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include "common/mixin/not_copyable.h"
#include "runtime-common/core/allocator/script-allocator.h"
#include "runtime-common/core/std/containers.h"
#include "runtime-light/allocator/allocator-state.h"
#include "runtime-light/components/confdata/metrics.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/stdlib/diagnostics/logs.h"

struct ComponentState final : private vk::not_copyable {
  // === MEMBERS ==================================================================================
private:
  static constexpr std::string_view CONFDATA_PIECE_MEMORY_SIZE_ARG{"confdata-piece-memory-size"};
  static constexpr std::string_view CONFDATA_MAX_PIECES_ARG{"confdata-max-pieces"};
  static constexpr std::string_view CONFDATA_OOM_HANDLING_SIZE_ARG{"confdata-oom-handling-size"};
  static constexpr std::string_view CONFDATA_PROXY_ACTOR_NAME_ARG{"confdata-proxy-actor-name"};
  static constexpr std::string_view PREDEFINED_WILDCARDS_ARG{"predefined-wildcards"};
  static constexpr std::string_view INITIAL_INSTANCE_MEMORY_SIZE_ARG{"initial-instance-memory-size"};
  static constexpr std::string_view MIN_INSTANCE_EXTRA_MEMORY_SIZE_ARG{"min-instance-extra-memory-size"};
  static constexpr auto INIT_COMPONENT_ALLOCATOR_SIZE{static_cast<size_t>(1024U * 1024U)};                 // 1MiB
  static constexpr auto DEFAULT_MIN_COMPONENT_EXTRA_MEMORY_POOL_SIZE = static_cast<size_t>(1024U * 1024U); // 1MiB
  static constexpr auto DEFAULT_INIT_INSTANCE_ALLOCATOR_SIZE{static_cast<size_t>(64U * 1024U * 1024U)};    // 64MiB
  static constexpr auto DEFAULT_MIN_INSTANCE_EXTRA_MEMORY_SIZE{64U * 1024U * 1024U};                       // 64MiB
  /** The default confdata memory thresholds in legacy kPHP. */
  static constexpr double DEFAULT_SOFT_OOM_RATIO{0.85};
  static constexpr double DEFAULT_HARD_OOM_RATIO{0.95};

public:
  AllocatorState m_allocator_state{INIT_COMPONENT_ALLOCATOR_SIZE, DEFAULT_MIN_COMPONENT_EXTRA_MEMORY_POOL_SIZE, 0};

private:
  const uint32_t m_argc{k2::args_count()};
  // Owns the immutable multiline argument referenced by m_predefined_wildcards.
  kphp::stl::string<kphp::memory::script_allocator> m_predefined_wildcards_storage;

public:
  /** Total allocator payload available in each shared-memory piece. */
  size_t m_confdata_piece_memory_size{};
  /**
   * Maximum number of live shared-memory pieces, including the current piece, retired pieces
   * pinned by readers, and a replacement under construction. A limit of 1 permits only the initial piece.
   */
  size_t m_confdata_max_pieces{std::numeric_limits<size_t>::max()};
  /** Actual usage above this boundary puts a piece in soft OOM. */
  size_t m_confdata_soft_oom_threshold{};
  /** Bytes between the hard OOM boundary and the end of the allocator payload. Defaults to 5% of the payload. */
  size_t m_confdata_oom_handling_size{};
  kphp::stl::string<kphp::memory::script_allocator> m_confdata_proxy_actor_name;
  kphp::stl::vector<std::string_view, kphp::memory::script_allocator> m_predefined_wildcards;
  size_t m_initial_instance_memory_size{DEFAULT_INIT_INSTANCE_ALLOCATOR_SIZE};
  size_t m_min_instance_extra_memory_size{DEFAULT_MIN_INSTANCE_EXTRA_MEMORY_SIZE};

  // The metric families are registered and their series are bound here, at component
  // initialization: the metrics are component-scoped, all instances write the same series.
  kphp::confdata::metrics::events m_events_metrics;
  kphp::confdata::metrics::capacity m_capacity_metrics;
  kphp::confdata::metrics::update_failures m_update_failure_metrics;

  // === METHODS ==================================================================================
  ComponentState() noexcept;
  static auto get() noexcept -> const ComponentState&;
  static auto get_mutable() noexcept -> ComponentState&;

private:
  auto parse_confdata_piece_memory_size_arg(std::string_view) noexcept -> void;
  auto parse_confdata_max_pieces_arg(std::string_view) noexcept -> void;
  auto parse_confdata_oom_handling_size_arg(std::string_view) noexcept -> void;
  auto parse_confdata_proxy_actor_name_arg(std::string_view) noexcept -> void;
  auto parse_predefined_wildcards_arg(std::string_view) noexcept -> void;
  auto parse_initial_instance_memory_size_arg(std::string_view) noexcept -> void;
  auto parse_min_instance_extra_memory_size_arg(std::string_view) noexcept -> void;
  auto parse_args() noexcept -> void;
};

inline ComponentState::ComponentState() noexcept {
  parse_args();

  if (m_confdata_piece_memory_size == 0) {
    kphp::log::error("{} argument is required and must be a positive number", CONFDATA_PIECE_MEMORY_SIZE_ARG);
  }
  m_confdata_soft_oom_threshold = static_cast<size_t>(DEFAULT_SOFT_OOM_RATIO * static_cast<double>(m_confdata_piece_memory_size));
  if (m_confdata_oom_handling_size == 0) {
    const auto hard_oom_threshold{static_cast<size_t>(DEFAULT_HARD_OOM_RATIO * static_cast<double>(m_confdata_piece_memory_size))};
    m_confdata_oom_handling_size = m_confdata_piece_memory_size - hard_oom_threshold;
  }
  if (m_confdata_oom_handling_size >= m_confdata_piece_memory_size) {
    kphp::log::error("{} must be smaller than {}", CONFDATA_OOM_HANDLING_SIZE_ARG, CONFDATA_PIECE_MEMORY_SIZE_ARG);
  }
  if (m_confdata_proxy_actor_name.empty()) {
    kphp::log::error("{} argument is required", CONFDATA_PROXY_ACTOR_NAME_ARG);
  }
}

inline auto ComponentState::get() noexcept -> const ComponentState& {
  return *k2::component_state();
}

inline auto ComponentState::get_mutable() noexcept -> ComponentState& {
  return const_cast<ComponentState&>(ComponentState::get());
}
