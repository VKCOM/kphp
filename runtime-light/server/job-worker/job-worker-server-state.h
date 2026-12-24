// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <chrono>
#include <optional>

#include "common/mixin/not_copyable.h"
#include "runtime-light/coroutine/event.h"
#include "runtime-light/stdlib/job-worker/job-worker-reply.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"

struct JobWorkerServerInstanceState final : private vk::not_copyable {
  kphp::jw::reply::state reply;
  class_instance<C$KphpJobWorkerRequest>* request{};
  std::optional<kphp::coro::event> job_done;
  std::optional<std::chrono::steady_clock::time_point> start_time;

  JobWorkerServerInstanceState() noexcept = default;

  static JobWorkerServerInstanceState& get() noexcept;
};
