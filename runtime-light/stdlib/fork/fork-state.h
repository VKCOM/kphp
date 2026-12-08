// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <concepts>
#include <coroutine>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <utility>

#include "common/mixin/not_copyable.h"
#include "runtime-common/core/allocator/script-allocator.h"
#include "runtime-common/core/std/containers.h"
#include "runtime-light/coroutine/detail/task-self-deleting.h"
#include "runtime-light/coroutine/event.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/stdlib/diagnostics/exception-types.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/fork/fork-storage.h"

namespace kphp::forks {

inline constexpr int64_t INVALID_ID = -1;

} // namespace kphp::forks

struct ForkInstanceState final : private vk::not_copyable {
  struct fork_info final {
    enum class status : uint8_t { running, completed, cancelled };

    status state{status::running};
    bool awaited{};
    Throwable thrown_exception;
    kphp::forks::details::storage result{};

    // The registry, not a waiter, controls the lifetime of suspended PHP execution.
    std::coroutine_handle<> runner{};
    std::optional<kphp::coro::event> completion{};

    kphp::coro::task<> wait_for_completion() noexcept {
      if (state == status::running) {
        if (!completion) {
          completion.emplace();
        }
        co_await *completion;
      }
    }

    void complete() noexcept {
      runner = {}; // The runner deletes itself at final suspend on this path.
      state = status::completed;
      if (completion) {
        completion->set();
        completion.reset();
      }
    }
  };

private:
  static constexpr auto FORK_ID_INIT{std::numeric_limits<int64_t>::max()};

  int64_t next_fork_id{FORK_ID_INIT};
  kphp::stl::unordered_map<int64_t, fork_info, kphp::memory::script_allocator> forks;
  bool shutdown_pending_{};

public:
  int64_t current_id{FORK_ID_INIT};

  ForkInstanceState() noexcept = default;

  static ForkInstanceState& get() noexcept;

  [[nodiscard]] bool shutdown_pending() const noexcept {
    return shutdown_pending_;
  }

  bool set_shutdown_pending(bool pending) noexcept {
    return std::exchange(shutdown_pending_, pending);
  }

  template<typename return_type>
  std::pair<int64_t, std::coroutine_handle<>> create_fork(kphp::coro::task<return_type> task) noexcept {
    static constexpr auto fork_coroutine{
        [](kphp::coro::task<return_type> task, int64_t fork_id, fork_info& info) noexcept -> kphp::coro::detail::task_self_deleting::task_self_deleting {
          ForkInstanceState::get().current_id = fork_id;

          if constexpr (std::same_as<return_type, void>) {
            co_await std::move(task);
            info.result.store();
          } else {
            info.result.store<return_type>(co_await std::move(task));
          }
          info.complete();
        }};

    const int64_t fork_id{next_fork_id--};
    auto& info{forks.try_emplace(fork_id).first->second};
    info.runner = fork_coroutine(std::move(task), fork_id, info).get_handle();
    return {fork_id, info.runner};
  }

  // Call only between scheduler dispatches, when no PHP runner is on the native stack.
  void cancel_unfinished() noexcept {
    // Destruction can notify other waiters. Mark the whole batch before tearing down any runner.
    for (auto& [_, info] : forks) {
      if (info.state == fork_info::status::running) {
        info.state = fork_info::status::cancelled;
      }
    }
    for (auto& [_, info] : forks) {
      if (auto runner{std::exchange(info.runner, {})}) {
        runner.destroy();
      }
    }
  }

  std::optional<std::reference_wrapper<fork_info>> get_info(int64_t fork_id) noexcept {
    if (auto it{forks.find(fork_id)}; it != forks.end()) [[likely]] {
      return it->second;
    }
    return std::nullopt;
  }

  std::reference_wrapper<fork_info> current_info() noexcept {
    auto opt_fork_info{get_info(current_id)};
    kphp::log::assertion(opt_fork_info.has_value());
    return *opt_fork_info;
  }
};
