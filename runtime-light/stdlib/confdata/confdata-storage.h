// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include "common/mixin/not_copyable.h"
#include "runtime-common/core/allocator/pool-allocator.h"
#include "runtime-common/core/allocator/runtime-allocator.h"
#include "runtime-common/core/allocator/script-allocator.h"
#include "runtime-common/core/memory-resource/resource_allocator.h"
#include "runtime-common/core/memory-resource/unsynchronized_pool_resource.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-common/core/std/containers.h"
#include "runtime-light/stdlib/confdata/predefined-wildcards.h"
#include "runtime-light/stdlib/diagnostics/logs.h"

namespace kphp::confdata {

enum class storage_error : uint8_t { misaligned_buffer, insufficient_buffer, size_overflow, memory_limit_exceeded, invalid_oom_handling_size, invalid_storage };

enum class mutation_error : uint8_t { not_enough_memory };

struct storage_memory_usage final {
  /** Outstanding allocator bytes, including objects awaiting reclamation. */
  size_t m_allocated{};
  /** Allocator frontier, including fragmentation that cannot be reused directly. */
  size_t m_used{};
  /** Usage at which the writer must rotate to a freshly synchronized piece. */
  size_t m_oom_threshold{};
  /** Complete allocator capacity, including OOM-handling headroom. */
  size_t m_capacity{};
};

struct key_views;

/**
 * A non-owning view of one confdata shared-memory piece.
 *
 * A writer initializes the piece, builds its initial sync sample, and
 * then publishes incremental samples through a 30-slot ring. Readers open the
 * same piece and address the immutable sample named by their reader lease.
 *
 * The shared-memory allocation owns every object reachable through this view.
 * Releasing the whole piece therefore requires no object-by-object teardown.
 */
class storage final : private vk::not_copyable {
  // === TYPES =====================================================================================
  using resource_type = memory_resource::unsynchronized_pool_resource;
  using retired_list = memory_resource::stl::forward_list<mixed, resource_type>;

public:
  using map_type = memory_resource::stl::map<string, mixed, resource_type, stl_string_less>;
  /** Opaque sample token exchanged by the confdata component's reader-lease protocol. */
  using sample_id = uint32_t;

  class sync_size_hints;
  class editor;

private:
  using sync_size_hints_ref = std::optional<std::reference_wrapper<const sync_size_hints>>;

  struct retired_allocations final {
    /** Detached arrays and keys whose child allocations remain owned elsewhere. */
    retired_list m_detached_allocations;
    /** Logical values and nested keys that this generation owned recursively. */
    retired_list m_owned_values;

    explicit retired_allocations(resource_type& resource) noexcept;

    auto empty() const noexcept -> bool;
    auto swap(retired_allocations& other) noexcept -> void;
  };

  struct sample final {
    /** Number of connected readers whose lease names this sample. */
    size_t m_readers{};
    /** Whether this sample was superseded and awaits ordered reclamation. */
    bool m_retired{};
    /** Immutable confdata representation visible to readers of this sample. */
    map_type m_values;
    /** Allocations detached while the following sample was being constructed. */
    retired_allocations m_retired_allocations;

    explicit sample(resource_type& resource) noexcept;
  };

  struct shared_state;

  friend class editor;

  // === MEMBERS ==================================================================================
public:
  static constexpr size_t SAMPLE_COUNT{30};
  static constexpr sample_id INVALID_SAMPLE_ID{std::numeric_limits<sample_id>::max()};

private:
  // Common local view state used in both writer and reader roles.
  /** Header constructed at the beginning of the shared-memory piece. */
  shared_state* m_state{};
  /** Complete logical extent of the shared-memory piece. */
  std::span<std::byte> m_memory;

  // Writer-local state. A reader-side view leaves these members at their defaults.
  /** Writer-local current sample; readers receive their sample ID in the lease. */
  sample_id m_active_sample{INVALID_SAMPLE_ID};
  /** Enforces the single-writer, single-unpublished-update invariant. */
  bool m_update_in_progress{};
  /** Distinguishes a fresh sync piece from an incrementally updated one. */
  bool m_has_committed_sample{};
  /** Writer-local usage boundary that leaves the configured recovery headroom. */
  size_t m_oom_threshold{};

  // === METHODS ==================================================================================
public:
  // Common layout and view API.
  static constexpr auto memory_alignment() noexcept -> size_t;
  static auto memory_size(size_t memory_limit) noexcept -> std::expected<size_t, storage_error>;
  static auto is_valid_sample_id(sample_id id) noexcept -> bool;

  auto is_initialized() const noexcept -> bool;
  /** Detaches this local view without modifying the shared-memory piece. */
  auto close() noexcept -> void;
  auto wildcards() const noexcept -> const predefined_wildcards&;

  // Writer-side API.
  /**
   * Constructs a new writer-side storage in `memory`.
   *
   * `oom_handling_size` remains allocatable so an in-flight operation can
   * finish safely, but reaching that final part of the pool asks the writer to
   * discard the unpublished update and rotate to a new piece.
   */
  auto init(std::span<std::byte> memory, size_t oom_handling_size = 0) noexcept -> std::expected<void, storage_error>;
  /** Builds the immutable wildcard index, rejecting allocations that would reach the OOM threshold. */
  auto initialize_wildcards(std::span<const std::string_view> wildcards) noexcept -> std::expected<void, predefined_wildcards_error>;
  auto memory() const noexcept -> std::span<const std::byte>;
  auto memory_usage() const noexcept -> storage_memory_usage;
  auto is_oom_threshold_reached() const noexcept -> bool;
  /** Pins the current sample for a newly connected reader. */
  auto acquire_active_sample() noexcept -> sample_id;
  /** Releases the sample when that reader disconnects. */
  auto release_sample(sample_id id) noexcept -> void;
  /** Starts the initial empty sample used by a sync on a fresh piece. */
  auto start_sync() noexcept -> editor;
  /** Starts a sync whose wildcard arrays are created using a completed snapshot sizing pass. */
  auto start_sync(const sync_size_hints& size_hints) noexcept -> editor;
  /** Starts an incremental update by copying the current immutable map. */
  auto start_update() noexcept -> std::optional<editor>;

  // Reader-side API.
  /** Opens an initialized reader-side storage. */
  auto open(std::span<const std::byte> memory) noexcept -> std::expected<void, storage_error>;
  auto values(sample_id id) const noexcept -> const map_type&;

private:
  template<std::invocable callback_type>
  requires std::same_as<std::invoke_result_t<callback_type>, void> && std::is_nothrow_invocable_v<callback_type>
  auto with_storage_allocator(callback_type&& callback) noexcept -> void;

  auto allocator() noexcept -> kphp::memory::pool_allocator&;
  auto resource() noexcept -> resource_type&;
  auto has_enough_memory(std::initializer_list<size_t> allocations) noexcept -> bool;
  auto begin_update(bool copy_active_sample, sync_size_hints_ref size_hints = {}) noexcept -> std::optional<editor>;
  auto commit(editor& update) noexcept -> void;
  auto cancel(editor& update) noexcept -> void;
  auto reclaim_retired_samples() noexcept -> void;
  auto reclaim_sample(sample_id id) noexcept -> void;
};

inline constexpr auto storage::memory_alignment() noexcept -> size_t {
  return alignof(std::max_align_t);
}

template<std::invocable callback_type>
requires std::same_as<std::invoke_result_t<callback_type>, void> && std::is_nothrow_invocable_v<callback_type>
auto storage::with_storage_allocator(callback_type&& callback) noexcept -> void {
  RuntimeAllocator::get().with_allocator(allocator(), std::forward<callback_type>(callback));
}

inline auto storage::is_initialized() const noexcept -> bool {
  return m_state != nullptr;
}

inline auto storage::memory() const noexcept -> std::span<const std::byte> {
  return m_memory;
}

/**
 * Compact wildcard-section capacity bounds collected during a count-only snapshot pass.
 *
 * Snapshot events may arrive in any order, so counts are accumulated in an ordered
 * map. The map owns one key per wildcard section rather than one key per event, and
 * its transparent comparator avoids allocating temporary strings during lookups.
 * Repeated upserts can overestimate a final cardinality, but never cause replay to
 * outgrow the reserved capacity.
 */
class storage::sync_size_hints final : private vk::not_copyable {
  using hint_string = kphp::stl::string<kphp::memory::script_allocator>;

  struct transparent_comparator final {
    using is_transparent = void;

    auto operator()(std::string_view lhs, std::string_view rhs) const noexcept -> bool {
      return lhs < rhs;
    }
  };

  using hint_map = kphp::stl::map<hint_string, size_t, kphp::memory::script_allocator, transparent_comparator>;

  hint_map m_hints;
  bool m_finished{};

  auto add_section(std::string_view section) noexcept -> void;
  auto section_size(std::string_view section) const noexcept -> size_t;

  friend class storage;
  friend class editor;

public:
  /** Accounts one non-deleted snapshot key. */
  auto add(std::string_view key) noexcept -> void;
  /** Completes the pass and prepares hints for lookups by a sync editor. */
  auto finish() noexcept -> void;
};

/**
 * The unpublished working copy of the next sample.
 *
 * Its map and retirement lists allocate from the owning shared-memory piece,
 * while the editor object itself remains local to the writer. Destruction
 * rolls the update back unless `commit()` has published it.
 */
class storage::editor final {
  friend class storage;

  /** Nullable non-owning owner; null after this editor is moved, committed, or cancelled. */
  storage* m_owner{};
  /** Ring slot reserved for this unpublished working copy. */
  sample_id m_destination{INVALID_SAMPLE_ID};
  /** Optional instance-local sizing metadata that outlives this clean-sync editor. */
  sync_size_hints_ref m_sync_size_hints;
  /** Complete map that will become the destination sample at commit. */
  map_type m_values;
  /** Allocations removed from the current sample while building this map. */
  retired_allocations m_retired_allocations;
  /** Deduplicates the same logical value stored in multiple wildcard sections. */
  mixed m_last_retired_value;
  bool m_changed{};
  /** A failed preflight makes the entire unpublished batch uncommittable. */
  bool m_memory_exhausted{};

  editor(storage& owner, sample_id destination, bool copy_active_sample, sync_size_hints_ref size_hints) noexcept;

  auto check_has_enough_memory(std::initializer_list<size_t> allocations) noexcept -> bool;
  auto apply_upsert(std::string_view key, const mixed& value) noexcept -> bool;
  auto apply_erase(std::string_view key) noexcept -> bool;
  auto upsert_one(const key_views& views, const mixed& value) noexcept -> bool;
  auto erase_one(const key_views& views) noexcept -> bool;
  auto retire_value(const mixed& value) noexcept -> void;
  auto retire_for_shallow_destruction(const mixed& value) noexcept -> void;
  auto retire_for_recursive_destruction(const mixed& value) noexcept -> void;

public:
  /**
   * Predicate handed to the value factory of `upsert`: `(bytes)` says whether the shared pool can still take an
   * allocation of that many bytes. A refusal is remembered by the editor and fails the whole upsert.
   */
  class memory_check final {
    editor& m_editor;

  public:
    explicit memory_check(editor& owner) noexcept
        : m_editor{owner} {}

    auto operator()(size_t bytes) noexcept -> bool {
      return m_editor.check_has_enough_memory({bytes});
    }
  };

  editor(editor&& other) noexcept;
  editor(const editor&) = delete;
  auto operator=(const editor& other) -> editor& = delete;
  auto operator=(editor&& other) -> editor& = delete;
  ~editor();

  /**
   * Constructs `value_factory(memory_check&)` under this piece's shared allocator and
   * applies the resulting value to every denormalized representation of `key`.
   * The factory must call the `memory_check` before each allocation it makes; if the check ever refuses,
   * the factory's result is discarded and nothing is applied.
   * `encoded_value_size` supplies the legacy 10x decoding memory estimate.
   * On memory failure, this editor must be cancelled; earlier changes are unpublished.
   */
  template<typename value_factory_type>
  requires std::is_nothrow_invocable_r_v<mixed, value_factory_type, memory_check&>
  [[nodiscard]] auto upsert(std::string_view key, size_t encoded_value_size,
                            value_factory_type&& value_factory) noexcept -> std::expected<bool, mutation_error>;
  /** Applies one deletion to every denormalized representation of `key`. */
  [[nodiscard]] auto erase(std::string_view key) noexcept -> std::expected<bool, mutation_error>;
  auto changed() const noexcept -> bool;
  /** Atomically publishes this working copy as the active sample. */
  auto commit() noexcept -> void;
  /** Discards this working copy. Calling this more than once is harmless. */
  auto cancel() noexcept -> void;
};

template<typename value_factory_type>
requires std::is_nothrow_invocable_r_v<mixed, value_factory_type, storage::editor::memory_check&>
auto storage::editor::upsert(std::string_view key, size_t encoded_value_size,
                             value_factory_type&& value_factory) noexcept -> std::expected<bool, mutation_error> {
  kphp::log::assertion(m_owner != nullptr);
  // Match legacy confdata's heuristic decoding allowance. Include a string
  // header so small raw values also fit, and reject arithmetic overflow.
  constexpr size_t decoding_factor{10};
  const auto value_bytes{encoded_value_size > std::numeric_limits<size_t>::max() / decoding_factor ? std::numeric_limits<size_t>::max()
                                                                                                   : encoded_value_size * decoding_factor};
  if (!check_has_enough_memory({value_bytes, string::estimate_memory_usage(0)})) [[unlikely]] {
    return std::unexpected{mutation_error::not_enough_memory};
  }

  bool changed{};
  m_owner->with_storage_allocator([this, key, &value_factory, &changed] noexcept {
    memory_check is_enough_memory_for{*this};
    const mixed value{std::invoke(std::forward<value_factory_type>(value_factory), is_enough_memory_for)};
    if (!m_memory_exhausted) [[likely]] {
      changed = apply_upsert(key, value);
    }
    m_last_retired_value.clear();
  });
  m_changed = changed || m_changed;
  if (m_memory_exhausted) [[unlikely]] {
    return std::unexpected{mutation_error::not_enough_memory};
  }
  return changed;
}

} // namespace kphp::confdata
