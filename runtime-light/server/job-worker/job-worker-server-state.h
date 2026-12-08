// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <chrono>
#include <optional>

#include "common/mixin/not_copyable.h"
#include "runtime-light/coroutine/event.h"
#include "runtime-light/stdlib/job-worker/job-worker.h"
#include "runtime-light/streams/stream.h"

struct JobWorkerServerInstanceState final : private vk::not_copyable {
  std::optional<kphp::component::stream> stream;
  class_instance<C$KphpJobWorkerRequest>* request{};
  std::optional<kphp::coro::event> job_done;
  std::optional<std::chrono::steady_clock::time_point> start_time;
  bool no_reply{};

  JobWorkerServerInstanceState() noexcept = default;

  static JobWorkerServerInstanceState& get() noexcept;
};
