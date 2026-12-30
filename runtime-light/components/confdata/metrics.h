// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <array>
#include <string_view>
#include <utility>

#include "runtime-light/components/confdata/confdata-proxy/sync-functions.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/diagnostics/metrics.h"

namespace kphp::confdata::metrics {

struct capacity final {
  std::array<kphp::diagnostics::gauge_sender, 4> m_memory{[] noexcept {
    const auto memory{kphp::diagnostics::gauge_metric::create("k2_kphp_confdata_memory", {"kind"})};
    if (!memory) [[unlikely]] {
      kphp::log::error("failed to register `k2_kphp_confdata_memory` gauge: error -> {}", memory.error());
    }
    const auto series_of{[&memory](std::string_view kind) noexcept {
      auto sender{memory->series({{"kind", kind}})};
      if (!sender) [[unlikely]] {
        kphp::log::error("failed to register a series of `k2_kphp_confdata_memory`: error -> {}", sender.error());
      }
      return *sender;
    }};
    return std::array{series_of("limit"), series_of("used"), series_of("real_used"), series_of("oom_threshold")};
  }()};

  std::array<kphp::diagnostics::gauge_sender, 2> m_pieces{[] noexcept {
    const auto pieces{kphp::diagnostics::gauge_metric::create("k2_kphp_confdata_pieces", {"state"})};
    if (!pieces) [[unlikely]] {
      kphp::log::error("failed to register `k2_kphp_confdata_pieces` gauge: error -> {}", pieces.error());
    }
    const auto series_of{[&pieces](std::string_view state) noexcept {
      auto sender{pieces->series({{"state", state}})};
      if (!sender) [[unlikely]] {
        kphp::log::error("failed to register a series of `k2_kphp_confdata_pieces`: error -> {}", sender.error());
      }
      return *sender;
    }};
    return std::array{series_of("current"), series_of("retired")};
  }()};
};

struct events final {
  std::array<kphp::diagnostics::counter_sender, 2> m_events{[] noexcept {
    const auto events{kphp::diagnostics::counter_metric::create("k2_kphp_confdata_events", {"kind"})};
    if (!events) [[unlikely]] {
      kphp::log::error("failed to register `k2_kphp_confdata_events` counter: error -> {}", events.error());
    }
    const auto series_of{[&events](std::string_view kind) noexcept {
      auto sender{events->series({{"kind", kind}})};
      if (!sender) [[unlikely]] {
        kphp::log::error("failed to register a series of `k2_kphp_confdata_events`: error -> {}", sender.error());
      }
      return *sender;
    }};
    return std::array{series_of("update"), series_of("delete")};
  }()};
};

struct update_failures final {
  std::array<kphp::diagnostics::counter_sender, 5> m_failures{[] noexcept {
    const auto failures{kphp::diagnostics::counter_metric::create("k2_kphp_confdata_update_fails", {"error"})};
    if (!failures) [[unlikely]] {
      kphp::log::error("failed to register `k2_kphp_confdata_update_fails` counter: error -> {}", failures.error());
    }
    const auto series_of{[&failures](std::string_view error) noexcept {
      auto sender{failures->series({{"error", error}})};
      if (!sender) [[unlikely]] {
        kphp::log::error("failed to register a series of `k2_kphp_confdata_update_fails`: error -> {}", sender.error());
      }
      return *sender;
    }};
    return std::array{series_of("transport"), series_of("old_offset"), series_of("malformed_response"), series_of("not_synced"), series_of("batch_rejected")};
  }()};

  static_assert(std::to_underlying(kphp::confdata::subscribe_error::transport) == 0);
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::old_offset) == 1);
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::malformed_response) == 2);
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::not_synced) == 3);
  static_assert(std::to_underlying(kphp::confdata::subscribe_error::batch_rejected) == 4);

  kphp::diagnostics::gauge_sender m_old_offset{[] noexcept {
    const auto metric{kphp::diagnostics::gauge_metric::create("k2_kphp_confdata_update_fails_old_offset", {})};
    if (!metric) [[unlikely]] {
      kphp::log::error("failed to register `k2_kphp_confdata_update_fails_old_offset` gauge: error -> {}", metric.error());
    }
    auto sender{metric->series({})};
    if (!sender) [[unlikely]] {
      kphp::log::error("failed to register a series of `k2_kphp_confdata_update_fails_old_offset`: error -> {}", sender.error());
    }
    return *sender;
  }()};
};

} // namespace kphp::confdata::metrics
