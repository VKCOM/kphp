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
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include "runtime-common/stdlib/serialization/json-functions.h"
#include "runtime-common/stdlib/serialization/serialize-functions.h"
#include "runtime-light/components/confdata/confdata-proxy/sync-functions.h"
#include "runtime-light/components/confdata/confdata-proxy/tl.h"
#include "runtime-light/components/confdata/state/component-state.h"
#include "runtime-light/coroutine/event.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/coroutine/when-all.h"
#include "runtime-light/coroutine/when-any.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/stdlib/confdata/confdata-reader-lease.h"
#include "runtime-light/stdlib/confdata/confdata-storage.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/diagnostics/metrics.h"
#include "runtime-light/streams/connection.h"
#include "runtime-light/streams/stream.h"

namespace {

constexpr auto CONFDATA_RETRY_INTERVAL{std::chrono::seconds{3}};
constexpr auto CONFDATA_METRICS_INTERVAL{std::chrono::seconds{3}};
constexpr auto CONFDATA_UPDATE_INTERVAL{std::chrono::seconds{3}};

// Event decoding stays component-local: only the writer sees serialization
// flags, while readers consume the already-decoded shared `mixed` values.
auto decode_value(const tl::confdata::keyValuePair& event) noexcept -> mixed {
  if (event.is_php_serialized.value && event.is_json_serialized.value) [[unlikely]] {
    kphp::log::warning("confdata value has both php_serialized and json_serialized flags set: key -> {}", event.key.value);
    return {};
  }
  if (event.is_php_serialized.value) {
    return unserialize_raw(event.value.value.data(), static_cast<string::size_type>(event.value.value.size()));
  } else if (event.is_json_serialized.value) {
    return json_decode(event.value.value).value_or(mixed{});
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
    case stage::snapshot_application:
      stage_name = "snapshot event application";
      break;
    case stage::shared_memory_publication:
      stage_name = "shared memory publication";
      break;
    case stage::piece_limit:
      stage_name = "piece limit";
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

auto InstanceState::confdata_piece::get_oom_mode() const noexcept -> oom_mode {
  return m_oom_mode;
}

auto InstanceState::confdata_piece::set_oom_mode(oom_mode mode) noexcept -> void {
  m_oom_mode = mode;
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
    const bool at_piece_limit{!can_create_piece()};
    m_confdata_pieces.erase(piece_it);
    if (at_piece_limit) {
      m_resync_ready.set();
    }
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
    report_events_metrics(now);
    report_capacity_metrics(now);
    report_update_failure_metrics(now);
    co_await m_io_scheduler.schedule(CONFDATA_METRICS_INTERVAL);
  }
}

auto InstanceState::report_events_metrics(const k2::SystemTime& timestamp) noexcept -> void {
  const auto send{[timestamp](const std::optional<kphp::diagnostics::counter_sender>& sender, uint64_t& counter) noexcept {
    if (counter == 0 || !sender) {
      return;
    }

    const auto count{static_cast<uint32_t>(std::min<uint64_t>(counter, std::numeric_limits<uint32_t>::max()))};
    std::ignore = sender->send_count(count, timestamp)
                      .transform([&counter, count] noexcept { counter -= count; })
                      .or_else([](int32_t error) noexcept -> std::expected<void, int32_t> {
                        kphp::log::warning("failed to report confdata events metrics: error -> {}", error);
                        return std::unexpected{error};
                      });
  }};

  send(m_component_state.m_events_metrics.m_events[0], m_update_events_count);
  send(m_component_state.m_events_metrics.m_events[1], m_delete_events_count);
}

auto InstanceState::report_update_failure_metrics(const k2::SystemTime& timestamp) noexcept -> void {
  std::ranges::for_each(std::views::zip(m_component_state.m_update_failure_metrics.m_failures, m_update_failure_counts), [timestamp](auto&& metric) noexcept {
    auto& [sender, counter]{metric};
    if (counter == 0 || !sender) {
      return;
    }

    const auto count{static_cast<uint32_t>(std::min<uint64_t>(counter, std::numeric_limits<uint32_t>::max()))};
    std::ignore = sender->send_count(count, timestamp)
                      .transform([&counter, count] noexcept { counter -= count; })
                      .or_else([](int32_t error) noexcept -> std::expected<void, int32_t> {
                        kphp::log::warning("failed to report confdata update failure metrics: error -> {}", error);
                        return std::unexpected{error};
                      });
  });

  std::ignore = m_update_failure_old_offset.transform([this, &timestamp](auto old_offset) noexcept {
    const auto& sender{m_component_state.m_update_failure_metrics.m_old_offset};
    if (!sender) {
      // The series was never registered: nothing will ever report it.
      return std::expected<void, int32_t>{};
    }
    return sender->send_value(static_cast<double>(old_offset), timestamp)
        .transform([this] noexcept { m_update_failure_old_offset.reset(); })
        .or_else([](int32_t error) noexcept -> std::expected<void, int32_t> {
          kphp::log::warning("failed to report 'old_offset' confdata update failure: error -> {}", error);
          return std::unexpected{error};
        });
  });
}

auto InstanceState::report_capacity_metrics(const k2::SystemTime& timestamp) noexcept -> void {
  const auto send{[&timestamp](const std::optional<kphp::diagnostics::gauge_sender>& sender, size_t value) noexcept {
    if (!sender) {
      return;
    }
    std::ignore = sender->send_value(static_cast<double>(value), timestamp).or_else([](int32_t error) noexcept -> std::expected<void, int32_t> {
      kphp::log::warning("failed to report confdata capacity metrics: error -> {}", error);
      return std::unexpected{error};
    });
  }};

  if (!m_confdata_pieces.empty()) {
    auto& current{m_confdata_pieces.back().storage()};
    const auto usage{current.memory_usage()};
    send(m_component_state.m_capacity_metrics.m_memory[0], usage.m_capacity);
    send(m_component_state.m_capacity_metrics.m_memory[1], usage.m_allocated);
    send(m_component_state.m_capacity_metrics.m_memory[2], usage.m_used);
    send(m_component_state.m_capacity_metrics.m_memory[3], usage.m_oom_threshold);
  }

  // These are tracked logical extents, including headers, not RSS or proof of K2 allocation release.
  const size_t current_count{m_confdata_pieces.empty() ? 0U : 1U};
  send(m_component_state.m_capacity_metrics.m_pieces[0], current_count);
  send(m_component_state.m_capacity_metrics.m_pieces[1], m_confdata_pieces.size() - current_count);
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

auto InstanceState::can_create_piece() const noexcept -> bool {
  return m_confdata_pieces.size() < m_component_state.m_confdata_max_pieces;
}

auto InstanceState::wait_for_soft_oom_recovery(const confdata_piece& piece, bool retry) noexcept -> kphp::coro::task<soft_oom_recovery> {
  if (retry) {
    co_await m_io_scheduler.schedule(CONFDATA_RETRY_INTERVAL);
  }
  while (piece.get_oom_mode() != confdata_piece::oom_mode::soft || !can_create_piece()) {
    m_resync_ready.unset();
    co_await m_resync_ready;
    // Entering soft OOM can wake this coroutine from inside an update. Let the batch finish first.
    co_await m_io_scheduler.schedule();
  }
  co_return soft_oom_recovery{};
}

auto InstanceState::enter_soft_oom(confdata_piece& piece) noexcept -> void {
  if (piece.get_oom_mode() == confdata_piece::oom_mode::none) {
    piece.set_oom_mode(confdata_piece::oom_mode::soft);
    kphp::log::warning("confdata entered soft OOM, ignoring new keys until the current piece is replaced");
    if (can_create_piece()) {
      m_resync_ready.set();
    }
  }
}

auto InstanceState::enter_hard_oom(confdata_piece& piece) noexcept -> void {
  piece.set_oom_mode(confdata_piece::oom_mode::hard);
  kphp::log::warning("confdata entered hard OOM at offset {}; pausing incremental updates", m_pagination.m_offset);
}

auto InstanceState::perform_sync(std::string_view confdata_proxy_actor) noexcept -> kphp::coro::task<std::expected<void, confdata_sync_error>> {
  // Only the writer creates pieces. Readers can free slots while the snapshot is fetched.
  if (!can_create_piece()) [[unlikely]] {
    co_return std::unexpected{confdata_sync_error{.m_stage = confdata_sync_error::stage::piece_limit, .m_code = k2::errno_eagain}};
  }

  kphp::log::debug("starting sync: actor -> {}", confdata_proxy_actor);
  // kPHP scans the encoded snapshot before materializing it so wildcard arrays
  // can reserve sufficient capacity before insertion. Retain the paginated
  // proxy responses and replay those same bytes after collecting size hints.
  kphp::confdata::storage::sync_size_hints size_hints{};
  auto snapshot{co_await kphp::confdata::sync(confdata_proxy_actor, [&size_hints](std::span<const tl::confdata::KeyValuePair> events) noexcept {
    static constexpr auto NOT_EMPTY_EVENT{[](const auto& event) noexcept { return !event.inner.value.value.empty(); }};
    std::ranges::for_each(events | std::views::filter(NOT_EMPTY_EVENT), [&size_hints](const auto& event) noexcept { size_hints.add(event.inner.key.value); });
    return true;
  })};
  if (!snapshot) [[unlikely]] {
    co_return std::unexpected{
        confdata_sync_error{.m_stage = confdata_sync_error::stage::synchronization, .m_code = static_cast<int32_t>(std::to_underlying(snapshot.error()))}};
  }
  size_hints.finish();

  kphp::log::debug("snapshot fetched: pages -> {}, offset -> {}", snapshot->m_pages.size(), snapshot->m_pagination.m_offset);
  // A separate one-node list owns the unpublished piece and later permits a
  // zero-allocation transfer into the registry.
  confdata_piece_list pending_piece{};
  const auto created_piece{confdata_piece::create(pending_piece, m_component_state.m_confdata_piece_memory_size, m_component_state.m_confdata_oom_handling_size,
                                                  m_component_state.m_predefined_wildcards)};
  if (!created_piece) [[unlikely]] {
    co_return std::unexpected{created_piece.error()};
  }
  auto& piece{**created_piece};
  auto& storage{piece.storage()};
  if (check_memory_usage(piece, /*loading_snapshot=*/true)) [[unlikely]] {
    co_return std::unexpected{confdata_sync_error{.m_stage = confdata_sync_error::stage::oom_threshold, .m_code = k2::errno_enomem}};
  }

  std::optional<kphp::confdata::storage::editor> sync_editor{storage.start_sync(size_hints)};
  std::expected<void, kphp::confdata::update_error> batch_result{};
  const auto replay_page{[this, &piece, &sync_editor, &batch_result](std::span<const tl::confdata::KeyValuePair> events) noexcept {
    batch_result = apply_events(piece, sync_editor, events, /*loading_snapshot=*/true);
    return batch_result.has_value();
  }};
  if (const auto replay_result{kphp::confdata::replay(std::move(snapshot->m_pages), replay_page)}; !replay_result) [[unlikely]] {
    if (!batch_result) {
      const auto error{batch_result.error()};
      if (error == kphp::confdata::update_error::not_enough_memory || error == kphp::confdata::update_error::soft_oom) {
        co_return std::unexpected{confdata_sync_error{.m_stage = confdata_sync_error::stage::oom_threshold, .m_code = k2::errno_enomem}};
      }
      co_return std::unexpected{
          confdata_sync_error{.m_stage = confdata_sync_error::stage::snapshot_application, .m_code = static_cast<int32_t>(std::to_underlying(error))}};
    }
    co_return std::unexpected{
        confdata_sync_error{.m_stage = confdata_sync_error::stage::replay, .m_code = static_cast<int32_t>(std::to_underlying(replay_result.error()))}};
  }
  sync_editor->commit();

  const auto diagnostic_sample{storage.acquire_active_sample()};
  const auto diagnostic_sections{storage.values(diagnostic_sample).size()};
  storage.release_sample(diagnostic_sample);
  kphp::log::debug("snapshot committed: sample -> {}, sections -> {}, used bytes -> {}", diagnostic_sample, diagnostic_sections, storage.memory_usage().m_used);
  // A lease must keep resolving to its pinned piece even if another sync completes before the reader maps it.
  // Reject name collisions rather than replacing an allocation that an outstanding lease may still name.
  if (const auto published{k2::shared_memory_publish(piece.shared_memory_name(), storage.memory().data(), 0, true, false)}; !published) [[unlikely]] {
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
  co_await sync_with_retry(confdata_proxy_actor);
  m_warmup_status = InstanceState::warmup_status::done;

  bool retry_soft_oom_recovery{};
  for (;;) {
    auto& piece{m_confdata_pieces.back()};
    const auto resync{
        co_await kphp::coro::when_any(update_until_resync(confdata_proxy_actor, piece), wait_for_soft_oom_recovery(piece, retry_soft_oom_recovery))};
    if (std::holds_alternative<soft_oom_recovery>(resync)) {
      // Recover skipped keys from a fresh snapshot. Keep applying existing-key updates between attempts.
      const auto sync_result{co_await perform_sync(confdata_proxy_actor)};
      retry_soft_oom_recovery = !sync_result;
      if (!sync_result) {
        kphp::log::warning("failed to prepare a synchronized confdata shared-memory piece: {}; retrying", sync_result.error());
      }
    } else {
      co_await sync_with_retry(confdata_proxy_actor);
      retry_soft_oom_recovery = false;
    }
  }
}

auto InstanceState::sync_with_retry(std::string_view confdata_proxy_actor) noexcept -> kphp::coro::task<> {
  for (;;) {
    const auto sync_result{co_await perform_sync(confdata_proxy_actor)};
    if (sync_result) {
      co_return;
    }
    if (sync_result.error().m_stage == confdata_sync_error::stage::piece_limit) {
      kphp::log::warning("confdata resync is waiting for a piece slot (limit -> {})", m_component_state.m_confdata_max_pieces);
      m_resync_ready.unset();
      co_await m_resync_ready;
      continue;
    }
    kphp::log::warning("failed to prepare a synchronized confdata shared-memory piece: {}; retrying", sync_result.error());
    co_await m_io_scheduler.schedule(CONFDATA_RETRY_INTERVAL);
  }
}

auto InstanceState::update_until_resync(std::string_view confdata_proxy_actor, confdata_piece& piece) noexcept -> kphp::coro::task<> {
  for (;;) {
    std::expected<void, kphp::confdata::update_error> batch_result{};
    const auto update{co_await kphp::confdata::update(confdata_proxy_actor, m_pagination,
                                                      [this, &piece, &batch_result](std::span<const tl::confdata::KeyValuePair> events) noexcept {
                                                        batch_result = perform_update(piece, events);
                                                        return batch_result.has_value();
                                                      })};
    if (update) {
      co_await m_io_scheduler.schedule(CONFDATA_UPDATE_INTERVAL);
      continue;
    }
    kphp::log::assertion(std::to_underlying(update.error()) < m_update_failure_counts.size());
    ++m_update_failure_counts[std::to_underlying(update.error())];

    switch (update.error()) {
    case kphp::confdata::subscribe_error::old_offset:
      m_update_failure_old_offset = m_pagination.m_offset;
      [[fallthrough]];
    case kphp::confdata::subscribe_error::not_synced:
      // local version is too old: clean re-sync required
      kphp::log::warning("confdata update requires a fresh snapshot: error -> {}", std::to_underlying(update.error()));
      break;
    case kphp::confdata::subscribe_error::transport:
    case kphp::confdata::subscribe_error::malformed_response:
      // pagination is still valid; the longpoll resumes from the last applied position
      kphp::log::warning("confdata update failed: error -> {}, retrying", std::to_underlying(update.error()));
      co_await m_io_scheduler.schedule(CONFDATA_RETRY_INTERVAL);
      continue;
    case kphp::confdata::subscribe_error::batch_rejected:
      kphp::log::assertion(!batch_result);
      if (batch_result.error() == kphp::confdata::update_error::not_enough_memory) {
        enter_hard_oom(piece);
        co_return;
      }
      if (batch_result.error() == kphp::confdata::update_error::sample_busy && !can_create_piece()) {
        const auto& storage{piece.storage()};
        while (!can_create_piece() && !storage.has_update_slot()) {
          co_await m_io_scheduler.schedule(CONFDATA_RETRY_INTERVAL);
        }
        if (storage.has_update_slot()) {
          continue; // retry from the last committed cursor
        }
      }
      kphp::log::warning("the current confdata shared-memory piece cannot accept an update; resyncing");
      break;
    }
    co_await m_io_scheduler.schedule(CONFDATA_RETRY_INTERVAL);
    co_return;
  }
}

auto InstanceState::check_memory_usage(confdata_piece& piece, bool loading_snapshot) noexcept -> std::optional<kphp::confdata::update_error> {
  const auto usage{piece.storage().memory_usage()};
  if (usage.m_used > usage.m_oom_threshold) {
    return kphp::confdata::update_error::not_enough_memory;
  }
  if (usage.m_used > m_component_state.m_confdata_soft_oom_threshold) {
    if (loading_snapshot) {
      return kphp::confdata::update_error::soft_oom;
    }
    enter_soft_oom(piece);
  }
  return std::nullopt;
}

auto InstanceState::apply_events(confdata_piece& piece, std::optional<kphp::confdata::storage::editor>& editor,
                                 std::span<const tl::confdata::KeyValuePair> events,
                                 bool loading_snapshot) noexcept -> std::expected<void, kphp::confdata::update_error> {
  auto& storage{piece.storage()};
  const auto skip_new_key{[&piece, &storage, &editor](std::string_view key) noexcept {
    return piece.get_oom_mode() == confdata_piece::oom_mode::soft && !(editor ? editor->contains_key(key) : storage.contains_active_key(key));
  }};
  for (const auto& event : events) {
    const auto key{event.inner.key.value};
    if (key.size() > kphp::confdata::MAX_KEY_LENGTH) [[unlikely]] {
      kphp::log::warning("confdata event key is too long and was ignored: size -> {}", key.size());
      continue;
    }
    if (!editor && !skip_new_key(key)) {
      auto started{storage.start_update()};
      if (!started) [[unlikely]] {
        return std::unexpected{started.error()};
      }
      editor.emplace(std::move(*started));
      if (const auto error{check_memory_usage(piece, loading_snapshot)}; error) [[unlikely]] {
        return std::unexpected{*error};
      }
    }
    const auto value{event.inner.value.value};
    if (skip_new_key(key)) {
      // Like legacy kPHP, preflight the value even when soft OOM skips the insertion.
      if (!value.empty() && !storage.has_enough_memory_for_value(value.size())) [[unlikely]] {
        return std::unexpected{kphp::confdata::update_error::not_enough_memory};
      }
      continue;
    }
    const auto applied{value.empty() ? (++m_delete_events_count, editor->erase(key))
                                     : (++m_update_events_count, editor->upsert(key, value.size(), [&event] noexcept { return decode_value(event.inner); }))};
    if (!applied) [[unlikely]] {
      const auto usage{storage.memory_usage()};
      kphp::log::warning("not enough confdata shared memory to apply event: key -> {}, used -> {}, threshold -> {}, capacity -> {}", key, usage.m_used,
                         usage.m_oom_threshold, usage.m_capacity);
      return std::unexpected{applied.error()};
    }
    if (const auto error{check_memory_usage(piece, loading_snapshot)}; error) [[unlikely]] {
      return std::unexpected{*error};
    }
  }
  return {};
}

auto InstanceState::perform_update(confdata_piece& piece,
                                   std::span<const tl::confdata::KeyValuePair> events) noexcept -> std::expected<void, kphp::confdata::update_error> {
  if (const auto error{check_memory_usage(piece, /*loading_snapshot=*/false)}; error) [[unlikely]] {
    return std::unexpected{*error};
  }
  std::optional<kphp::confdata::storage::editor> editor;
  const auto applied{apply_events(piece, editor, events, /*loading_snapshot=*/false)};
  if (applied && editor && editor->changed()) {
    editor->commit();
  }
  return applied;
}
