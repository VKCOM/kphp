// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <array>
#include <optional>
#include <string_view>
#include <utility>

#include "runtime-light/components/confdata/confdata-proxy/sync-functions.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/diagnostics/metrics.h"

namespace kphp::confdata::metrics {

// The component constructs these once, at its initialization: the metrics are
// component-scoped, every instance writes the same pre-registered series.
struct capacity final {
  std::array<std::optional<kphp::diagnostics::gauge_sender>, 4> m_memory;
  std::array<std::optional<kphp::diagnostics::gauge_sender>, 2> m_pieces;

  capacity() noexcept {
    if (auto memory{kphp::diagnostics::gauge_metric::create("k2_kphp_confdata_memory", {"kind"})}; !memory) [[unlikely]] {
      kphp::log::warning("failed to register `k2_kphp_confdata_memory` gauge: error -> {}", memory.error());
    } else {
      const auto series_of{[&memory](std::string_view kind) noexcept -> std::optional<kphp::diagnostics::gauge_sender> {
        auto sender{memory->series({{"kind", kind}})};
        if (!sender) [[unlikely]] {
          kphp::log::warning("failed to register a series of `k2_kphp_confdata_memory`: error -> {}", sender.error());
          return std::nullopt;
        }
        return *sender;
      }};
      m_memory = {series_of("limit"), series_of("used"), series_of("real_used"), series_of("oom_threshold")};
    }

    if (auto pieces{kphp::diagnostics::gauge_metric::create("k2_kphp_confdata_pieces", {"state"})}; !pieces) [[unlikely]] {
      kphp::log::warning("failed to register `k2_kphp_confdata_pieces` gauge: error -> {}", pieces.error());
    } else {
      const auto series_of{[&pieces](std::string_view state) noexcept -> std::optional<kphp::diagnostics::gauge_sender> {
        auto sender{pieces->series({{"state", state}})};
        if (!sender) [[unlikely]] {
          kphp::log::warning("failed to register a series of `k2_kphp_confdata_pieces`: error -> {}", sender.error());
          return std::nullopt;
        }
        return *sender;
      }};
      m_pieces = {series_of("current"), series_of("retired")};
    }
  }
};

struct events final {
  std::array<std::optional<kphp::diagnostics::counter_sender>, 2> m_events;

  events() noexcept {
    if (auto events{kphp::diagnostics::counter_metric::create("k2_kphp_confdata_events", {"kind"})}; !events) [[unlikely]] {
      kphp::log::warning("failed to register `k2_kphp_confdata_events` counter: error -> {}", events.error());
    } else {
      const auto series_of{[&events](std::string_view kind) noexcept -> std::optional<kphp::diagnostics::counter_sender> {
        auto sender{events->series({{"kind", kind}})};
        if (!sender) [[unlikely]] {
          kphp::log::warning("failed to register a series of `k2_kphp_confdata_events`: error -> {}", sender.error());
          return std::nullopt;
        }
        return *sender;
      }};
      m_events = {series_of("update"), series_of("delete")};
    }
  }
};

struct update_failures final {
  std::array<std::optional<kphp::diagnostics::counter_sender>, 5> m_failures;
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::transport) == 0);
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::old_offset) == 1);
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::malformed_response) == 2);
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::not_synced) == 3);
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::batch_rejected) == 4);

  std::optional<kphp::diagnostics::gauge_sender> m_old_offset;

  update_failures() noexcept {
    if (auto failures{kphp::diagnostics::counter_metric::create("k2_kphp_confdata_update_fails", {"error"})}; !failures) [[unlikely]] {
      kphp::log::warning("failed to register `k2_kphp_confdata_update_fails` counter: error -> {}", failures.error());
    } else {
      const auto series_of{[&failures](std::string_view error) noexcept -> std::optional<kphp::diagnostics::counter_sender> {
        auto sender{failures->series({{"error", error}})};
        if (!sender) [[unlikely]] {
          kphp::log::warning("failed to register a series of `k2_kphp_confdata_update_fails`: error -> {}", sender.error());
          return std::nullopt;
        }
        return *sender;
      }};
      m_failures = {series_of("transport"), series_of("old_offset"), series_of("malformed_response"), series_of("not_synced"), series_of("batch_rejected")};
    }

    if (auto old_offset{kphp::diagnostics::gauge_metric::create("k2_kphp_confdata_update_fails_old_offset", {})}; !old_offset) [[unlikely]] {
      kphp::log::warning("failed to register `k2_kphp_confdata_update_fails_old_offset` gauge: error -> {}", old_offset.error());
    } else {
      const auto series_of{[&old_offset]() noexcept -> std::optional<kphp::diagnostics::gauge_sender> {
        auto sender{old_offset->series({})};
        if (!sender) [[unlikely]] {
          kphp::log::warning("failed to register a series of `k2_kphp_confdata_update_fails_old_offset`: error -> {}", sender.error());
          return std::nullopt;
        }
        return *sender;
      }};
      m_old_offset = series_of();
    }
  }
};

} // namespace kphp::confdata::metrics
