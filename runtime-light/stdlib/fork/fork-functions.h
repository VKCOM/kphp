// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <algorithm>
#include <chrono>
#include <concepts>
#include <coroutine>
#include <cstdint>
#include <functional>
#include <optional>
#include <type_traits>
#include <utility>

#include "runtime-common/core/core-types/decl/optional.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-light/coroutine/async-stack.h"
#include "runtime-light/coroutine/concepts.h"
#include "runtime-light/coroutine/coroutine-state.h"
#include "runtime-light/coroutine/io-scheduler.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/coroutine/type-traits.h"
#include "runtime-light/stdlib/diagnostics/exception-functions.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/fork/fork-state.h"
#include "runtime-light/stdlib/fork/fork-storage.h"

namespace kphp::forks {

class scoped_id_managed {
  ForkInstanceState& state{ForkInstanceState::get()};
  int64_t fork_id{state.current_id};

public:
  scoped_id_managed() noexcept = default;

  ~scoped_id_managed() {
    state.current_id = fork_id;
  }

  scoped_id_managed(const scoped_id_managed&) = delete;
  scoped_id_managed(scoped_id_managed&&) = delete;
  scoped_id_managed& operator=(const scoped_id_managed&) = delete;
  scoped_id_managed& operator=(scoped_id_managed&&) = delete;
};

template<kphp::coro::concepts::awaitable awaitable_type>
auto id_managed(awaitable_type awaitable) noexcept -> kphp::coro::task<typename kphp::coro::awaitable_traits<awaitable_type>::awaiter_return_type> {
  auto& fork_instance_st{ForkInstanceState::get()};
  const auto saved_fork_id{fork_instance_st.current_id};
  if constexpr (std::is_void_v<typename kphp::coro::awaitable_traits<awaitable_type>::awaiter_return_type>) {
    co_await std::move(awaitable);
    // An inline wakeup can reach this point before the scheduler has cancelled the fork.
    if (fork_instance_st.shutdown_pending()) [[unlikely]] {
      co_await std::suspend_always{};
    }
    fork_instance_st.current_id = saved_fork_id;
    co_return;
  } else {
    auto value{co_await std::move(awaitable)};
    if (fork_instance_st.shutdown_pending()) [[unlikely]] {
      co_await std::suspend_always{};
    }
    fork_instance_st.current_id = saved_fork_id;
    co_return std::move(value);
  }
}

template<typename return_type>
auto start(kphp::coro::task<return_type> task) noexcept -> int64_t {
  auto& fork_instance_st{ForkInstanceState::get()};
  auto [fork_id, runner]{fork_instance_st.create_fork(std::move(task))};
  const scoped_id_managed restore_id{};
  auto& stack_root{kphp::coro::instance_state::get().coroutine_stack_root};
  auto* caller_frame{stack_root.top_async_stack_frame};
  kphp::coro::resume(runner, stack_root);
  stack_root.top_async_stack_frame = caller_frame;
  return fork_id;
}

template<typename return_type>
[[nodiscard]] auto start_interruptible(kphp::coro::task<return_type> task) noexcept {
  struct start_operation {
    kphp::coro::task<return_type> task;
    int64_t fork_id{INVALID_ID};

    constexpr bool await_ready() const noexcept {
      return false;
    }

    bool await_suspend(std::coroutine_handle<>) noexcept {
      const auto& instance{ForkInstanceState::get()};
      if (instance.shutdown_pending()) [[unlikely]] {
        return true;
      }
      fork_id = start(std::move(task));
      // The child may have called exit() inline. Let the scheduler unwind and cancel
      // the parent instead of letting PHP continue past fork().
      return instance.shutdown_pending();
    }

    int64_t await_resume() const noexcept {
      return fork_id;
    }
  };
  return start_operation{std::move(task)};
}

template<typename return_type, kphp::concepts::duration duration_type>
auto wait(int64_t fork_id, duration_type timeout) noexcept -> kphp::coro::task<std::optional<return_type>> {
  using status = ForkInstanceState::fork_info::status;
  auto& fork_instance_st{ForkInstanceState::get()};
  auto opt_info{fork_instance_st.get_info(fork_id)};
  if (!opt_info || opt_info->get().state == status::cancelled || opt_info->get().awaited) [[unlikely]] {
    // TODO: uncomment this warning after we stabilize K2
    // kphp::log::warning("fork does not exist or has already been awaited by another fork: id -> {}", fork_id);
    co_return std::nullopt;
  }

  auto& fork_info{opt_info->get()};
  // Important: capture current fork's info pre-co_await.
  // Fork ID is not automatically preserved across suspension points
  auto& current_fork_info{fork_instance_st.current_info().get()};

  if (fork_info.state == status::running) {
    if (timeout == duration_type::zero()) {
      co_return std::nullopt;
    }

    // WARNING: must be synchronized with runtime-light/stdlib/curl/curl-easy-functions.h::f$curl_exec_concurrently(...)
    using namespace std::chrono_literals;
    constexpr auto MAX_TIMEOUT{std::chrono::duration_cast<duration_type>(24h)};
    timeout = (std::clamp(timeout, duration_type::zero(), MAX_TIMEOUT) != timeout) ? MAX_TIMEOUT : timeout;

    if (auto completed{co_await kphp::coro::io_scheduler::get().schedule(fork_info.wait_for_completion(), timeout)};
        !completed || fork_instance_st.shutdown_pending() || fork_info.state != status::completed || fork_info.awaited) {
      co_return std::nullopt;
    }
  }

  // Only wait() consumes the result and transfers the exception to the waiting fork.
  kphp::log::assertion(std::exchange(current_fork_info.thrown_exception, std::move(fork_info.thrown_exception)).is_null());
  fork_info.awaited = true;
  co_return fork_info.result.template load<return_type>();
}

} // namespace kphp::forks

template<std::default_initializable return_type>
requires(is_optional<return_type>::value || std::same_as<return_type, mixed> || is_class_instance<return_type>::value)
kphp::coro::task<return_type> f$wait(int64_t fork_id, double timeout = -1.0) noexcept {
  auto opt_result{co_await kphp::forks::id_managed(kphp::forks::wait<return_type>(fork_id, std::chrono::duration<double>{timeout}))};
  co_return opt_result ? return_type{*std::move(opt_result)} : return_type{};
}

template<typename return_type>
requires(is_optional<return_type>::value || std::same_as<return_type, mixed> || is_class_instance<return_type>::value)
kphp::coro::task<return_type> f$wait(Optional<int64_t> opt_fork_id, double timeout = -1.0) noexcept {
  co_return co_await f$wait<return_type>(opt_fork_id.has_value() ? opt_fork_id.val() : kphp::forks::INVALID_ID, timeout);
}

template<typename return_type>
requires(is_optional<return_type>::value || std::same_as<return_type, mixed> || is_class_instance<return_type>::value)
kphp::coro::task<return_type> f$wait_synchronously(int64_t fork_id) noexcept {
  co_return co_await f$wait<return_type>(fork_id);
}

template<typename return_type>
requires(is_optional<return_type>::value || std::same_as<return_type, mixed> || is_class_instance<return_type>::value)
kphp::coro::task<return_type> f$wait_synchronously(Optional<int64_t> opt_fork_id) noexcept {
  co_return co_await f$wait<return_type>(opt_fork_id);
}

// ================================================================================================

inline kphp::coro::task<bool> f$wait_concurrently(int64_t fork_id) noexcept {
  using status = ForkInstanceState::fork_info::status;
  auto& fork_instance_st{ForkInstanceState::get()};
  auto opt_info{fork_instance_st.get_info(fork_id)};
  if (!opt_info || opt_info->get().state == status::cancelled) [[unlikely]] {
    co_return false;
  }

  auto& fork_info{opt_info->get()};
  if (fork_info.state == status::running) {
    co_await kphp::forks::id_managed(fork_info.wait_for_completion());
  }
  co_return true;
}

inline kphp::coro::task<bool> f$wait_concurrently(Optional<int64_t> opt_fork_id) noexcept {
  co_return co_await f$wait_concurrently(opt_fork_id.has_value() ? opt_fork_id.val() : kphp::forks::INVALID_ID);
}

inline kphp::coro::task<bool> f$wait_concurrently(const mixed& fork_id) noexcept {
  co_return co_await f$wait_concurrently(fork_id.to_int());
}

template<typename T>
kphp::coro::task<T> f$wait_multi(array<int64_t> fork_ids) noexcept {
  T res{};
  for (const auto& it : std::as_const(fork_ids)) {
    res.set_value(it.get_key(), TRY_CALL_CORO(typename T::value_type, T, co_await f$wait<typename T::value_type>(it.get_value())));
  }
  co_return std::move(res);
}

template<typename T>
kphp::coro::task<T> f$wait_multi(array<Optional<int64_t>> fork_ids) noexcept {
  const auto ids{array<int64_t>::convert_from(fork_ids)};
  co_return co_await f$wait_multi<T>(ids);
}

// ================================================================================================

inline kphp::coro::task<> f$sched_yield() noexcept {
  co_await kphp::forks::id_managed(kphp::coro::io_scheduler::get().schedule());
}

inline kphp::coro::task<> f$sched_yield_sleep(double duration) noexcept {
  co_await kphp::forks::id_managed(kphp::coro::io_scheduler::get().schedule(std::chrono::duration<double>{duration}));
}

// ================================================================================================

inline int64_t f$get_running_fork_id() noexcept {
  return ForkInstanceState::get().current_id;
}
