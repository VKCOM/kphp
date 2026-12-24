// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-light/stdlib/job-worker/job-worker-api.h"

#include <cstdint>
#include <utility>

#include "runtime-common/core/runtime-core.h"
#include "runtime-light/coroutine/io-scheduler.h"
#include "runtime-light/server/job-worker/job-worker-server-state.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/job-worker/job-worker-impl.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"

// === Client =====================================================================================

Optional<int64_t> f$kphp_job_worker_start(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s) noexcept {
  return kphp::jw::start(request, timeout_s, /*no_reply=*/false);
}

// TODO: An early client exit can free the request's shared memory before the worker acquires it, even if this returns true.
bool f$kphp_job_worker_start_no_reply(const class_instance<C$KphpJobWorkerRequest>& request, double timeout_s) noexcept {
  return kphp::jw::start(request, timeout_s, /*no_reply=*/true).has_value();
}

array<Optional<int64_t>> f$kphp_job_worker_start_multi(const array<class_instance<C$KphpJobWorkerRequest>>& requests, double timeout_s) noexcept {
  return kphp::jw::start_multi(requests, timeout_s);
}

// === Server =====================================================================================

class_instance<C$KphpJobWorkerRequest> f$kphp_job_worker_fetch_request() noexcept {
  if (!f$is_kphp_job_workers_enabled()) {
    kphp::log::warning("can't fetch job: job workers disabled");
    return {};
  }
  auto& jw_server_state{JobWorkerServerInstanceState::get()};
  if (jw_server_state.request == nullptr) {
    kphp::log::warning("can't fetch job: there is no job request");
    return {};
  }
  return *jw_server_state.request;
}

int64_t f$kphp_job_worker_store_response(const class_instance<C$KphpJobWorkerResponse>& response) noexcept {
  auto& jw_server_state{JobWorkerServerInstanceState::get()};
  if (response.is_null()) {
    kphp::log::warning("can't store job response: the response shouldn't be null");
    return std::to_underlying(JobWorkerError::store_response_incorrect_call_error);
  }
  if (!f$is_kphp_job_workers_enabled()) {
    kphp::log::warning("can't store job response {}: job workers disabled", response.get_class());
    return std::to_underlying(JobWorkerError::store_response_incorrect_call_error);
  }
  if (jw_server_state.request == nullptr) {
    kphp::log::warning("can't store job response {}: this is not a job request", response.get_class());
    return std::to_underlying(JobWorkerError::store_response_incorrect_call_error);
  }

  auto cleanup{kphp::jw::try_send_response(jw_server_state.reply, response)};
  if (!cleanup.has_value()) {
    return std::to_underlying(cleanup.error());
  }

  kphp::log::assertion(kphp::coro::io_scheduler::get().spawn(std::move(*cleanup)));
  return 0;
}
