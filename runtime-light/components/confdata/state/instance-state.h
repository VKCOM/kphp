// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

#include "common/mixin/not_copyable.h"
#include "runtime-common/core/allocator/script-allocator.h"
#include "runtime-common/core/std/containers.h"
#include "runtime-light/allocator/allocator-state.h"
#include "runtime-light/components/confdata/confdata-proxy/sync-functions.h"
#include "runtime-light/components/confdata/metrics.h"
#include "runtime-light/components/confdata/state/component-state.h"
#include "runtime-light/coroutine/coroutine-state.h"
#include "runtime-light/coroutine/event.h"
#include "runtime-light/coroutine/io-scheduler.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/stdlib/confdata/confdata-storage.h"
#include "runtime-light/stdlib/string/string-state.h"
#include "runtime-light/streams/stream.h"

struct InstanceState final : vk::not_copyable {
  // === TYPES ====================================================================================
  enum class warmup_status : uint8_t { pending, done };

  struct confdata_sync_error;

private:
  class confdata_piece;
  using confdata_piece_list = kphp::stl::list<confdata_piece, kphp::memory::script_allocator>;

  class reader_session;
  struct soft_oom_recovery {};

  // === MEMBERS ==================================================================================
  static constexpr auto INIT_INSTANCE_COROUTINE_ALLOCATOR_SIZE{static_cast<size_t>(16U * 1024U * 1024U)};               // 16MiB
  static constexpr auto DEFAULT_MIN_INSTANCE_EXTRA_COROUTINE_MEMORY_POOL_SIZE{static_cast<size_t>(1U * 1024U * 1024U)}; // 1MiB

  const ComponentState& m_component_state{ComponentState::get()};

public:
  AllocatorState m_allocator_state{m_component_state.m_initial_instance_memory_size, m_component_state.m_min_instance_extra_memory_size, 0};
  warmup_status m_warmup_status{warmup_status::pending};
  kphp::confdata::pagination m_pagination{};

private:
  /** Owns retired pieces still used by readers followed by the current piece. */
  confdata_piece_list m_confdata_pieces;
  /** Signalled when a piece slot becomes available or a piece enters soft OOM with a slot available. */
  kphp::coro::event m_resync_ready;

  uint64_t m_update_events_count{};
  uint64_t m_delete_events_count{};
  kphp::confdata::metrics::events m_events_metrics;

  kphp::confdata::metrics::capacity m_capacity_metrics;

  kphp::confdata::metrics::update_failures m_update_failure_metrics;
  std::array<uint64_t, std::tuple_size_v<decltype(m_update_failure_metrics.m_failures)>> m_update_failure_counts{};
  std::optional<int64_t> m_update_failure_old_offset; // We only report the last old offset

public:
  kphp::coro::instance_state m_coroutine_instance_state{INIT_INSTANCE_COROUTINE_ALLOCATOR_SIZE, DEFAULT_MIN_INSTANCE_EXTRA_COROUTINE_MEMORY_POOL_SIZE, 0};
  kphp::coro::io_scheduler m_io_scheduler{m_coroutine_instance_state};

  StringInstanceState m_string_state;

  // === METHODS ==================================================================================
  InstanceState() noexcept = default;
  static auto get() noexcept -> InstanceState&;

  auto init() noexcept -> void;

private:
  auto run() noexcept -> kphp::coro::task<>;
  auto accept_loop() noexcept -> kphp::coro::task<>;
  auto service_loop() noexcept -> kphp::coro::task<>;
  auto metrics_loop() noexcept -> kphp::coro::task<>;

  auto report_events_metrics(k2::SystemTime timestamp) noexcept -> void;
  auto report_capacity_metrics(k2::SystemTime timestamp) noexcept -> void;
  auto report_update_failure_metrics(k2::SystemTime timestamp) noexcept -> void;

  auto release_reader(confdata_piece_list::iterator piece_it, kphp::confdata::storage::sample_id sample_id) noexcept -> void;
  auto serve_reader_lease(kphp::component::stream reader_stream) noexcept -> kphp::coro::task<>;
  auto erase_if_retired_and_unused(confdata_piece_list::iterator piece_it) noexcept -> void;

  auto can_create_piece() const noexcept -> bool;
  auto wait_for_soft_oom_recovery(const confdata_piece& piece, bool retry) noexcept -> kphp::coro::task<soft_oom_recovery>;
  auto enter_soft_oom(confdata_piece& piece) noexcept -> void;
  auto enter_hard_oom(confdata_piece& piece) noexcept -> void;
  auto sync_with_retry(std::string_view confdata_proxy_actor) noexcept -> kphp::coro::task<>;
  auto update_until_resync(std::string_view confdata_proxy_actor, confdata_piece& piece) noexcept -> kphp::coro::task<>;
  auto perform_sync(std::string_view confdata_proxy_actor) noexcept -> kphp::coro::task<std::expected<void, confdata_sync_error>>;
  auto perform_update(confdata_piece& piece, std::span<const tl::confdata::KeyValuePair> events) noexcept -> std::expected<void, kphp::confdata::update_error>;
  auto apply_events(confdata_piece& piece, std::optional<kphp::confdata::storage::editor>& editor, std::span<const tl::confdata::KeyValuePair> events,
                    bool loading_snapshot) noexcept -> std::expected<void, kphp::confdata::update_error>;
  auto check_memory_usage(confdata_piece& piece, bool loading_snapshot) noexcept -> std::optional<kphp::confdata::update_error>;
};

struct InstanceState::confdata_sync_error final {
  enum class stage : uint8_t {
    memory_size,
    shared_memory_allocation,
    storage_initialization,
    wildcard_initialization,
    oom_threshold,
    synchronization,
    replay,
    snapshot_application,
    shared_memory_publication,
    piece_limit
  };

  /** Step that failed while preparing and publishing the replacement piece. */
  stage m_stage;
  /** Error code produced by that step's underlying API. */
  int32_t m_code;
};

class InstanceState::confdata_piece final {
public:
  enum class oom_mode : uint8_t { none, soft, hard };

private:
  class creation_token final {
    friend class confdata_piece;

    creation_token() noexcept = default;
  };

  /** K2 allocation owned and eventually released wholesale by this piece. */
  void* m_memory{};
  /** Immutable allocation identity used by every lease issued for this piece. */
  kphp::stl::string<kphp::memory::script_allocator> m_shared_memory_name;
  /** Number of reader sessions that still refer to this piece. */
  size_t m_readers{};
  /** Non-owning writer view over the allocation. */
  kphp::confdata::storage m_storage;
  oom_mode m_oom_mode{oom_mode::none};

public:
  /** Public for allocator-aware container construction; only `create()` can provide the token. */
  confdata_piece(const creation_token& /* token */, void* memory) noexcept;
  ~confdata_piece();

  confdata_piece(const confdata_piece&) = delete;
  confdata_piece(confdata_piece&&) = delete;
  auto operator=(const confdata_piece&) -> confdata_piece& = delete;
  auto operator=(confdata_piece&&) -> confdata_piece& = delete;

  static auto create(confdata_piece_list& owner, size_t memory_limit, size_t oom_handling_size,
                     std::span<const std::string_view> predefined_wildcards) noexcept -> std::expected<confdata_piece_list::iterator, confdata_sync_error>;

  auto storage() noexcept -> kphp::confdata::storage&;
  auto get_oom_mode() const noexcept -> oom_mode;
  auto set_oom_mode(oom_mode mode) noexcept -> void;
  auto shared_memory_name() const noexcept -> std::string_view;
  auto has_readers() const noexcept -> bool;
  auto acquire_active_sample() noexcept -> kphp::confdata::storage::sample_id;
  auto release_sample(kphp::confdata::storage::sample_id sample_id) noexcept -> void;
};

inline auto InstanceState::get() noexcept -> InstanceState& {
  return *k2::instance_state();
}
