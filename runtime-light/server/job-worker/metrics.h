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

inline void report_request_time() noexcept {
  const auto start_time{std::exchange(JobWorkerServerInstanceState::get().start_time, std::nullopt)};
  if (!start_time.has_value()) {
    return;
  }

  const auto elapsed{std::chrono::duration_cast<std::chrono::microseconds>(kphp::time::now() - *start_time)};
  std::ignore = kphp::diagnostics::metric_sender::metric("k2_instance_time")
                    .tag("id_name", "job workers")
                    .tag("type", "total")
                    .send_value(static_cast<double>(elapsed.count()));
}

} // namespace kphp::jw::metrics
