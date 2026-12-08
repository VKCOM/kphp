// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <chrono>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

#include "runtime-light/server/job-worker/job-worker-server-state.h"
#include "runtime-light/stdlib/diagnostics/metrics.h"
#include "runtime-light/stdlib/time/time-functions.h"

namespace kphp::jw::metrics {

inline void report_request_error(std::string_view error) noexcept {
  std::ignore = kphp::diagnostics::metric_sender::metric("k2_job_request_errors").tag("error", error).send_increment();
}

inline void report_time(std::string_view type, std::optional<std::chrono::steady_clock::time_point> start_time) noexcept {
  if (!start_time.has_value()) {
    return;
  }

  const auto elapsed{std::chrono::duration_cast<std::chrono::microseconds>(kphp::time::now() - *start_time)};
  std::ignore = kphp::diagnostics::metric_sender::metric("k2_job_request_time").tag("type", type).send_value(static_cast<double>(elapsed.count()));
}

inline void report_response_time() noexcept {
  report_time("response", JobWorkerServerInstanceState::get().start_time);
}

inline void report_total_time() noexcept {
  // the PHP script may finish while the timeout handler is waiting for the client to read the error response
  // consume the start time to avoid reporting total time twice
  report_time("total", std::exchange(JobWorkerServerInstanceState::get().start_time, std::nullopt));
}

} // namespace kphp::jw::metrics
