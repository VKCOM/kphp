// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-light/components/confdata/state/instance-state.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

#include "runtime-common/stdlib/serialization/json-functions.h"
#include "runtime-common/stdlib/serialization/serialize-functions.h"
#include "runtime-light/components/confdata/confdata-proxy/sync-functions.h"
#include "runtime-light/components/confdata/confdata-proxy/tl.h"
#include "runtime-light/components/confdata/state/component-state.h"
#include "runtime-light/coroutine/event.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/coroutine/when-all.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/stdlib/confdata/confdata-reader-lease.h"
#include "runtime-light/stdlib/confdata/confdata-storage.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/diagnostics/metrics.h"
#include "runtime-light/streams/connection.h"
#include "runtime-light/streams/stream.h"

namespace {

constexpr auto CONFDATA_RETRY_INTERVAL{std::chrono::seconds{1}};
constexpr auto CONFDATA_METRICS_INTERVAL{std::chrono::seconds{1}};

// Event decoding stays component-local: only the writer sees serialization
// flags, while readers consume the already-decoded shared `mixed` values.
template<typename predicate>
auto decode_value(const tl::confdata::keyValuePair& event, predicate&& check_is_enough_memory_for) noexcept -> mixed {
  if (event.is_php_serialized.value && event.is_json_serialized.value) [[unlikely]] {
    kphp::log::warning("confdata value has both php_serialized and json_serialized flags set: key -> {}", event.key.value);
    return {};
  }

  if (event.is_php_serialized.value) {
    return unserialize_raw(event.value.value.data(), static_cast<string::size_type>(event.value.value.size()), check_is_enough_memory_for);
  } else if (event.is_json_serialized.value) {
    return json_decode(event.value.value, {}, check_is_enough_memory_for).value_or(mixed{});
  }

  if (event.value.value.size() > string::max_size() ||
      !std::forward<predicate>(check_is_enough_memory_for)(string::estimate_memory_usage(event.value.value.size()))) [[unlikely]] {
    return {};
  }

  return string{event.value.value.data(), static_cast<string::size_type>(event.value.value.size())};
}

} // namespace

template<>
struct std::formatter<InstanceState::confdata_sync_error> {
  template<typename parse_context_type>
  constexpr auto parse(parse_context_type& ctx) const noexcept {
    return ctx.begin();
  }

  template<typename format_context_type>
  auto format(const InstanceState::confdata_sync_error& error, format_context_type& ctx) const noexcept {
    using stage = InstanceState::confdata_sync_error::stage;

    std::string_view stage_name{"unknown"};
    switch (error.m_stage) {
    case stage::memory_size:
      stage_name = "memory size calculation";
      break;
    case stage::shared_memory_allocation:
      stage_name = "shared memory allocation";
      break;
    case stage::storage_initialization:
      stage_name = "storage initialization";
      break;
    case stage::wildcard_initialization:
      stage_name = "predefined wildcard initialization";
      break;
    case stage::oom_threshold:
      stage_name = "OOM threshold check";
      break;
    case stage::synchronization:
      stage_name = "clean synchronization";
      break;
    case stage::replay:
      stage_name = "snapshot replay";
      break;
    case stage::shared_memory_publication:
      stage_name = "shared memory publication";
      break;
    }
    return std::format_to(ctx.out(), "{}: error -> {}", stage_name, error.m_code);
  }
};

// ================================================================================================

class InstanceState::reader_session final {
  /** Owner that removes a retired piece after this reader disconnects. */
  InstanceState& m_instance_state;
  /** Stable iterator to the registry node containing this session's sample. */
  confdata_piece_list::iterator m_piece_it;
  /** Ring sample pinned in the piece referenced by `m_piece_it`. */
  kphp::confdata::storage::sample_id m_sample_id;

public:
  reader_session(InstanceState& instance_state, confdata_piece_list::iterator piece_it) noexcept
      : m_instance_state{instance_state},
        m_piece_it{piece_it},
        m_sample_id{m_piece_it->acquire_active_sample()} {}

  ~reader_session() {
    m_instance_state.release_reader(m_piece_it, m_sample_id);
  }

  reader_session(const reader_session&) = delete;
  reader_session(reader_session&&) = delete;
  auto operator=(const reader_session&) -> reader_session& = delete;
  auto operator=(reader_session&&) -> reader_session& = delete;

  auto sample_id() const noexcept -> kphp::confdata::storage::sample_id {
    return m_sample_id;
  }

  auto shared_memory_name() const noexcept -> std::string_view {
    return m_piece_it->shared_memory_name();
  }
};

// ================================================================================================

InstanceState::confdata_piece::confdata_piece(const creation_token& /* token */, void* memory) noexcept
    : m_memory{memory} {
  // Each piece appends its own random suffix; reader leases carry the complete allocation name.
  static constexpr std::string_view SHARED_MEMORY_NAME_PREFIX{"#kphp-confdata/"};

  // A fresh nonce distinguishes pieces across rotations, writer instances, and restarts.
  std::array<uint64_t, 2> nonce{};
  k2::os_rnd(sizeof(nonce), nonce.data());
  std::format_to(std::back_inserter(m_shared_memory_name), "{}{:016x}{:016x}", SHARED_MEMORY_NAME_PREFIX, nonce[0], nonce[1]);
}

InstanceState::confdata_piece::~confdata_piece() {
  if (m_storage.is_initialized()) {
    m_storage.close();
  }
  if (const auto released{k2::shared_memory_release(m_memory)}; !released) [[unlikely]] {
    kphp::log::warning("failed to free confdata shared memory: error -> {}", released.error());
  }
}

auto InstanceState::confdata_piece::create(confdata_piece_list& owner, size_t memory_limit, size_t oom_handling_size,
                                           std::span<const std::string_view> predefined_wildcards) noexcept
    -> std::expected<confdata_piece_list::iterator, confdata_sync_error> {
  kphp::log::assertion(owner.empty());

  const auto shared_memory_size{kphp::confdata::storage::memory_size(memory_limit)};
  if (!shared_memory_size) [[unlikely]] {
    return std::unexpected{confdata_sync_error{.m_stage = confdata_sync_error::stage::memory_size,
                                               .m_code = static_cast<int32_t>(std::to_underlying(shared_memory_size.error()))}};
  }

  const auto shared_memory{k2::shared_memory_alloc(*shared_memory_size, kphp::confdata::storage::memory_alignment())};
  if (!shared_memory) [[unlikely]] {
    return std::unexpected{confdata_sync_error{.m_stage = confdata_sync_error::stage::shared_memory_allocation, .m_code = shared_memory.error()}};
  }

  const auto piece_it{owner.emplace(owner.end(), creation_token{}, *shared_memory)};
  if (const auto initialized{piece_it->m_storage.init({static_cast<std::byte*>(*shared_memory), *shared_memory_size}, oom_handling_size)}; !initialized)
      [[unlikely]] {
    const confdata_sync_error error{.m_stage = confdata_sync_error::stage::storage_initialization,
                                    .m_code = static_cast<int32_t>(std::to_underlying(initialized.error()))};
    owner.erase(piece_it);
    return std::unexpected{error};
  }
  if (const auto initialized{piece_it->m_storage.initialize_wildcards(predefined_wildcards)}; !initialized) [[unlikely]] {
    const auto oom{initialized.error() == kphp::confdata::predefined_wildcards_error::not_enough_memory};
    const confdata_sync_error error{.m_stage = oom ? confdata_sync_error::stage::oom_threshold : confdata_sync_error::stage::wildcard_initialization,
                                    .m_code = oom ? k2::errno_enomem : static_cast<int32_t>(std::to_underlying(initialized.error()))};
    owner.erase(piece_it);
    return std::unexpected{error};
  }
  return piece_it;
}

auto InstanceState::confdata_piece::storage() noexcept -> kphp::confdata::storage& {
  return m_storage;
}

auto InstanceState::confdata_piece::shared_memory_name() const noexcept -> std::string_view {
  return m_shared_memory_name;
}

auto InstanceState::confdata_piece::acquire_active_sample() noexcept -> kphp::confdata::storage::sample_id {
  ++m_readers;
  return m_storage.acquire_active_sample();
}

auto InstanceState::confdata_piece::release_sample(kphp::confdata::storage::sample_id sample_id) noexcept -> void {
  kphp::log::assertion(m_readers != 0);
  m_storage.release_sample(sample_id);
  --m_readers;
}

auto InstanceState::confdata_piece::has_readers() const noexcept -> bool {
  return m_readers != 0;
}

// ================================================================================================

auto InstanceState::release_reader(confdata_piece_list::iterator piece_it, kphp::confdata::storage::sample_id sample_id) noexcept -> void {
  piece_it->release_sample(sample_id);
  erase_if_retired_and_unused(piece_it);
}

auto InstanceState::erase_if_retired_and_unused(confdata_piece_list::iterator piece_it) noexcept -> void {
  kphp::log::assertion(!m_confdata_pieces.empty());
  kphp::log::assertion(piece_it != m_confdata_pieces.end());
  // The last piece is current; all preceding pieces are retired
  if (piece_it != std::prev(m_confdata_pieces.end()) && !piece_it->has_readers()) {
    m_confdata_pieces.erase(piece_it);
  }
}

auto InstanceState::init() noexcept -> void {
  auto main_task{run()};
  // initialize async stack
  auto& main_task_async_stack_frame{main_task.get_handle().promise().get_async_stack_frame()};
  main_task_async_stack_frame.async_stack_root = std::addressof(m_coroutine_instance_state.coroutine_stack_root);
  m_coroutine_instance_state.coroutine_stack_root.top_async_stack_frame = std::addressof(main_task_async_stack_frame);
  // spawn main task onto the scheduler
  kphp::log::assertion(m_io_scheduler.spawn(std::move(main_task)));
}

auto InstanceState::run() noexcept -> kphp::coro::task<> {
  co_await kphp::coro::when_all(service_loop(), accept_loop(), metrics_loop()); // all never return
  kphp::log::assertion(false);
}

auto InstanceState::metrics_loop() noexcept -> kphp::coro::task<> {
  for (;;) {
    k2::SystemTime now{};
    k2::system_time(std::addressof(now));
    report_events_metrics(now.since_epoch_ns);
    report_capacity_metrics(now.since_epoch_ns);
    report_update_failure_metrics(now.since_epoch_ns);
    co_await m_io_scheduler.schedule(CONFDATA_METRICS_INTERVAL);
  }
}

auto InstanceState::report_events_metrics(uint64_t timestamp) noexcept -> void {
  const auto send{[timestamp](kphp::diagnostics::metric_sender& sender, uint64_t& counter) noexcept {
    // FIXME: needs to be fixed in platform
    // Zero counts currently abort the platform's metrics batch flush.
    if (counter == 0) {
      return;
    }

    const auto count{static_cast<uint32_t>(std::min<uint64_t>(counter, std::numeric_limits<uint32_t>::max()))};

    std::ignore = sender.send_count(count, timestamp)
                      .transform([&counter, count] noexcept { counter -= count; })
                      .or_else([](int32_t error) noexcept -> std::expected<void, int32_t> {
                        kphp::log::warning("failed to report confdata events metrics: error -> {}", error);
                        return std::unexpected{error};
                      });
  }};

  send(m_events_metrics.m_events[0], m_update_events_count);
  send(m_events_metrics.m_events[1], m_delete_events_count);
}

auto InstanceState::report_update_failure_metrics(uint64_t timestamp) noexcept -> void {
  for (size_t index{}; index < m_update_failure_counts.size(); ++index) {
    auto& counter{m_update_failure_counts[index]};
    // FIXME: needs to be fixed in platform
    // Zero counts currently abort the platform's metrics batch flush.
    if (counter == 0) {
      continue;
    }

    const auto count{static_cast<uint32_t>(std::min<uint64_t>(counter, std::numeric_limits<uint32_t>::max()))};
    std::ignore = m_update_failure_metrics.m_failures[index]
                      .send_count(count, timestamp)
                      .transform([&counter, count] noexcept { counter -= count; })
                      .or_else([](int32_t error) noexcept -> std::expected<void, int32_t> {
                        kphp::log::warning("failed to report confdata update failure metrics: error -> {}", error);
                        return std::unexpected{error};
                      });
  }

  std::ignore = m_update_failure_old_offset.transform([this, timestamp](auto old_offset) noexcept {
    return m_update_failure_metrics.m_old_offset.send_value(static_cast<double>(old_offset), timestamp)
        .transform([this] noexcept { m_update_failure_old_offset.reset(); })
        .or_else([](int32_t error) noexcept -> std::expected<void, int32_t> {
          kphp::log::warning("failed to report 'old_offset' confdata update failure: error -> {}", error);
          return std::unexpected{error};
        });
  });
}

auto InstanceState::report_capacity_metrics(uint64_t timestamp) noexcept -> void {
  const auto send{[timestamp](kphp::diagnostics::metric_sender& sender, size_t value) noexcept {
    std::ignore = sender.send_value(static_cast<double>(value), timestamp).or_else([](int32_t error) noexcept -> std::expected<void, int32_t> {
      kphp::log::warning("failed to report confdata capacity metrics: error -> {}", error);
      return std::unexpected{error};
    });
  }};

  if (!m_confdata_pieces.empty()) {
    auto& current{m_confdata_pieces.back().storage()};
    const auto usage{current.memory_usage()};
    send(m_capacity_metrics.m_memory[0], usage.m_capacity);
    send(m_capacity_metrics.m_memory[1], usage.m_allocated);
    send(m_capacity_metrics.m_memory[2], usage.m_used);
    send(m_capacity_metrics.m_memory[3], usage.m_oom_threshold);
  }

  // These are tracked logical extents, including headers, not RSS or proof of K2 allocation release.
  const size_t current_count{m_confdata_pieces.empty() ? 0U : 1U};
  send(m_capacity_metrics.m_pieces[0], current_count);
  send(m_capacity_metrics.m_pieces[1], m_confdata_pieces.size() - current_count);
}

auto InstanceState::accept_loop() noexcept -> kphp::coro::task<> {
  for (;;) {
    auto stream{co_await kphp::component::stream::accept()};
    if (!stream.has_value()) [[unlikely]] {
      continue;
    }

    kphp::log::debug("accepted a stream: descriptor -> {}", stream->descriptor());
    if (!m_io_scheduler.start(serve_reader_lease(std::move(*stream)))) [[unlikely]] {
      kphp::log::warning("failed to serve a confdata reader lease");
    }
  }
}

auto InstanceState::serve_reader_lease(kphp::component::stream reader_stream) noexcept -> kphp::coro::task<> {
  // Outlive the connection, whose destructor unregisters the handler capturing this event.
  kphp::coro::event reader_disconnected{};
  auto connection{kphp::component::connection::from_stream(std::move(reader_stream))};
  if (!connection) [[unlikely]] {
    co_return kphp::log::warning("failed to create a confdata reader connection: error -> {}", connection.error());
  }

  if (m_confdata_pieces.empty()) [[unlikely]] {
    co_return kphp::log::warning("can't serve a confdata reader lease: can't find confdata piece");
  }

  if (const auto registered{connection->register_abort_handler([&reader_disconnected] noexcept { reader_disconnected.set(); })}; !registered) [[unlikely]] {
    co_return kphp::log::warning("failed to watch a confdata reader connection: error -> {}", registered.error());
  }

  reader_session session{*this, std::prev(m_confdata_pieces.end())};
  kphp::log::debug("issuing reader lease: sample -> {}, sections -> {}", session.sample_id(),
                   m_confdata_pieces.back().storage().values(session.sample_id()).size());
  const auto lease{kphp::confdata::reader_lease::create(session.shared_memory_name(), session.sample_id())};
  // The generated shared-memory name and internally acquired sample ID must be valid.
  // Failure here is an internal invariant violation, not a recoverable client error.
  kphp::log::assertion(lease.has_value());
  if (const auto written{co_await connection->get_stream().write_all(std::as_bytes(std::span{std::addressof(*lease), 1}))}; !written) [[unlikely]] {
    co_return kphp::log::warning("failed to write a confdata reader lease: error -> {}", written.error());
  }

  co_await reader_disconnected;
}

auto InstanceState::perform_sync(std::string_view confdata_proxy_actor) noexcept -> kphp::coro::task<std::expected<void, confdata_sync_error>> {
  kphp::log::debug("starting sync: actor -> {}", confdata_proxy_actor);
  // kPHP scans the encoded snapshot before materializing it so wildcard arrays
  // can reserve sufficient capacity before insertion. Retain the paginated
  // proxy responses and replay those same bytes after collecting size hints.
  kphp::confdata::storage::sync_size_hints size_hints{m_component_state.m_instance_oom_handling_size};
  bool size_hints_fit{true};
  auto snapshot{co_await kphp::confdata::sync(
      confdata_proxy_actor,
      [&size_hints, &size_hints_fit](std::span<const tl::confdata::KeyValuePair> events) noexcept {
        for (const auto& event : events) {
          if (!event.inner.value.value.empty() && !size_hints.add(event.inner.key.value)) [[unlikely]] {
            size_hints_fit = false;
            return false;
          }
        }

        return true;
      },
      m_component_state.m_instance_oom_handling_size)};

  if (!snapshot) [[unlikely]] {
    auto error{snapshot.error()};
    if (!size_hints_fit) [[unlikely]] {
      kphp::log::warning("snapshot size hints don't fit into the instance memory");
      error = kphp::confdata::subscribe_error::not_enough_memory;
    }

    co_return std::unexpected{
        confdata_sync_error{.m_stage = confdata_sync_error::stage::synchronization, .m_code = static_cast<int32_t>(std::to_underlying(error))}};
  }

  size_hints.finish();

  size_t encoded_bytes{};
  for (const auto& page : snapshot->m_pages) {
    encoded_bytes += page.size();
  }
  kphp::log::debug("snapshot fetched: pages -> {}, encoded bytes -> {}, offset -> {}", snapshot->m_pages.size(), encoded_bytes,
                   snapshot->m_pagination.m_offset);
  // A separate one-node list owns the unpublished piece and later permits a
  // zero-allocation transfer into the registry.
  confdata_piece_list pending_piece{};
  const auto created_piece{confdata_piece::create(pending_piece, m_component_state.m_confdata_piece_memory_size, m_component_state.m_confdata_oom_handling_size,
                                                  m_component_state.m_predefined_wildcards)};
  if (!created_piece) [[unlikely]] {
    co_return std::unexpected{created_piece.error()};
  }
  auto& piece{**created_piece};

  auto sync_editor{piece.storage().start_sync(size_hints)};
  const auto replay_result{kphp::confdata::replay(
      std::move(snapshot->m_pages),
      [this, &storage = piece.storage(), &sync_editor](std::span<const tl::confdata::KeyValuePair> events) noexcept {
        return apply_events(storage, sync_editor, events);
      },
      m_component_state.m_instance_oom_handling_size)};
  if (!replay_result) [[unlikely]] {
    sync_editor.cancel();
    co_return std::unexpected{
        confdata_sync_error{.m_stage = confdata_sync_error::stage::replay, .m_code = static_cast<int32_t>(std::to_underlying(replay_result.error()))}};
  }
  sync_editor.commit();

  const auto diagnostic_sample{piece.storage().acquire_active_sample()};
  const auto diagnostic_sections{piece.storage().values(diagnostic_sample).size()};
  piece.storage().release_sample(diagnostic_sample);
  kphp::log::debug("snapshot committed: sample -> {}, sections -> {}, used bytes -> {}", diagnostic_sample, diagnostic_sections,
                   piece.storage().memory_usage().m_used);
  // A lease must keep resolving to its pinned piece even if another sync completes before the reader maps it.
  // Reject name collisions rather than replacing an allocation that an outstanding lease may still name.
  if (const auto published{k2::shared_memory_publish(piece.shared_memory_name(), piece.storage().memory().data(), 0, true, false)}; !published) [[unlikely]] {
    co_return std::unexpected{
        confdata_sync_error{.m_stage = confdata_sync_error::stage::shared_memory_publication, .m_code = static_cast<int32_t>(published.error())}};
  }

  // Only successfully synchronized and published pieces enter the registry,
  // so its last element is always the current piece.
  const auto retired_piece_it{m_confdata_pieces.empty() ? m_confdata_pieces.end() : std::prev(m_confdata_pieces.end())};
  m_confdata_pieces.splice(m_confdata_pieces.end(), pending_piece);
  if (retired_piece_it != m_confdata_pieces.end()) {
    erase_if_retired_and_unused(retired_piece_it);
  }
  m_pagination = std::move(snapshot->m_pagination);
  kphp::log::info("shared memory published: name -> {}, sample -> {}, sections -> {}, offset -> {}", piece.shared_memory_name(), diagnostic_sample,
                  diagnostic_sections, m_pagination.m_offset);
  co_return std::expected<void, confdata_sync_error>{};
}

auto InstanceState::service_loop() noexcept -> kphp::coro::task<> {
  const std::string_view confdata_proxy_actor{m_component_state.m_confdata_proxy_actor_name};

  for (;;) {
    if (!m_pagination.m_has_synced) {
      const auto sync_result{co_await perform_sync(confdata_proxy_actor)};
      if (!sync_result) [[unlikely]] {
        // Before the first successful sync no readers are served yet, so the misconfiguration must be visible immediately.
        // Afterwards the current piece keeps serving data while the sync is retried.
        if (sync_result.error().is_not_enough_memory() && m_warmup_status == InstanceState::warmup_status::pending) {
          kphp::log::error("the instance memory is too small to synchronize confdata for the first time: {}", sync_result.error());
        }

        kphp::log::warning("failed to prepare a synchronized confdata shared-memory piece: {}; retrying", sync_result.error());

        co_await m_io_scheduler.schedule(CONFDATA_RETRY_INTERVAL);

        continue;
      }

      m_warmup_status = InstanceState::warmup_status::done;
    }

    auto update{co_await kphp::confdata::update(
        confdata_proxy_actor, m_pagination, [this](std::span<const tl::confdata::KeyValuePair> events) noexcept { return perform_update(events); },
        m_component_state.m_instance_oom_handling_size)};
    // update returns only on error; m_pagination was advanced in place up to the last applied batch
    kphp::log::assertion(!update.has_value());
    kphp::log::assertion(std::to_underlying(update.error()) < m_update_failure_counts.size());
    ++m_update_failure_counts[std::to_underlying(update.error())];

    switch (update.error()) {
    case kphp::confdata::subscribe_error::old_offset:
      m_update_failure_old_offset = m_pagination.m_offset;
      [[fallthrough]];
    case kphp::confdata::subscribe_error::not_synced:
      // local version is too old: clean re-sync required
      kphp::log::warning("confdata update failed: error -> {}, resyncing", std::to_underlying(update.error()));
      m_pagination = {};
      break;
    case kphp::confdata::subscribe_error::transport:
    case kphp::confdata::subscribe_error::malformed_response:
      // pagination is still valid; the longpoll resumes from the last applied position
      kphp::log::warning("confdata update failed: error -> {}, retrying", std::to_underlying(update.error()));
      break;
    case kphp::confdata::subscribe_error::batch_rejected:
      // The rejected batch did not advance pagination or alter the active
      // sample. Reset pagination so the next iteration takes the clean-sync
      // path while the current piece keeps serving its readers.
      kphp::log::warning("the current confdata shared-memory piece can't accept an update; resyncing");
      m_pagination = {};
      break;
    case kphp::confdata::subscribe_error::not_enough_memory:
      // The proxy would send the same oversized batch again from the current position, so retrying can't help.
      // A clean sync fetches the up-to-date state in pages; the current piece keeps serving its readers meanwhile.
      kphp::log::warning("confdata update doesn't fit into the instance memory; resyncing");
      m_pagination = {};
      break;
    }
    co_await m_io_scheduler.schedule(CONFDATA_RETRY_INTERVAL);
  }
}

auto InstanceState::apply_events(kphp::confdata::storage& storage, kphp::confdata::storage::editor& editor,
                                 std::span<const tl::confdata::KeyValuePair> events) noexcept -> bool {
  for (const auto& event : events) {
    if (event.inner.key.value.size() > kphp::confdata::MAX_KEY_LENGTH) [[unlikely]] {
      kphp::log::warning("confdata event key is too long and was ignored: size -> {}", event.inner.key.value.size());
      continue;
    }

    const auto decode{[&event](kphp::confdata::storage::editor::memory_check check) noexcept { return decode_value(event.inner, check); }};
    const auto applied{event.inner.value.value.empty() ? (++m_delete_events_count, editor.erase(event.inner.key.value))
                                                       : (++m_update_events_count, editor.upsert(event.inner.key.value, decode))};
    if (!applied) [[unlikely]] {
      const auto usage{storage.memory_usage()};
      kphp::log::warning("not enough confdata shared memory to apply event: key -> {}, used -> {}, threshold -> {}, capacity -> {}", event.inner.key.value,
                         usage.m_used, usage.m_oom_threshold, usage.m_capacity);
      return false;
    }
  }
  return true;
}

auto InstanceState::perform_update(std::span<const tl::confdata::KeyValuePair> events) noexcept -> bool {
  kphp::log::assertion(!m_confdata_pieces.empty());
  auto& storage{m_confdata_pieces.back().storage()};
  auto editor{storage.start_update()};
  if (!editor) [[unlikely]] {
    return false;
  }
  if (!apply_events(storage, *editor, events)) [[unlikely]] {
    return false;
  }
  if (editor->changed()) {
    editor->commit();
  }
  return true;
}
