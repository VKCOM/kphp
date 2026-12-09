// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-light/components/kphp/state/instance-state.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

#include "runtime-common/core/allocator/script-allocator.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-common/core/std/containers.h"
#include "runtime-light/components/kphp/state/component-state.h"
#include "runtime-light/core/globals/php-init-scripts.h"
#include "runtime-light/core/globals/php-script-globals.h"
#include "runtime-light/coroutine/task.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/server/cli/init-functions.h"
#include "runtime-light/server/http/http-server-state.h"
#include "runtime-light/server/http/init-functions.h"
#include "runtime-light/server/rpc/init-functions.h"
#include "runtime-light/stdlib/component/component-api.h"
#include "runtime-light/stdlib/confdata/confdata-constants.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/diagnostics/metrics.h"
#include "runtime-light/stdlib/fork/fork-functions.h"
#include "runtime-light/stdlib/fork/fork-state.h"
#include "runtime-light/stdlib/time/time-functions.h"
#include "runtime-light/streams/read-ext.h"
#include "runtime-light/streams/stream.h"
#include "runtime-light/tl/tl-core.h"
#include "runtime-light/tl/tl-functions.h"
#include "runtime-light/tl/tl-types.h"

namespace {

template<image_kind kind>
consteval std::string_view resolve_sapi_name() noexcept {
  if constexpr (kind == image_kind::cli) {
    return "cli";
  } else if constexpr (kind == image_kind::server) {
    return "server";
  } else if constexpr (kind == image_kind::oneshot) {
    return "oneshot";
  } else if constexpr (kind == image_kind::multishot) {
    return "multishot";
  } else {
    return "invalid interface";
  }
}

} // namespace

// === initialization =============================================================================

void InstanceState::init_script_execution() noexcept {
  runtime_context.init();
  kphp::coro::task<> script_task{};
  init_php_scripts_in_each_worker(php_script_mutable_globals_singleton, script_task);

  auto main_task{std::invoke(
      [](kphp::coro::task<> script_task) noexcept -> kphp::coro::task<> {
        // wrap script with additional check for unhandled exception
        script_task = std::invoke(
            [](kphp::coro::task<> script_task) noexcept -> kphp::coro::task<> {
              auto& script_exception{ForkInstanceState::get().current_info().get().thrown_exception};
              co_await script_task;
              if (auto exception{std::move(script_exception)}; !exception.is_null()) [[unlikely]] {
                kphp::log::error("unhandled exception {}", std::move(exception));
              }
            },
            std::move(script_task));
        kphp::forks::start(std::move(script_task));
        co_return;
      },
      std::move(script_task))};
  // initialize async stack
  auto& main_task_async_stack_frame{main_task.get_handle().promise().get_async_stack_frame()};
  main_task_async_stack_frame.async_stack_root = std::addressof(coroutine_instance_state.coroutine_stack_root);
  coroutine_instance_state.coroutine_stack_root.top_async_stack_frame = std::addressof(main_task_async_stack_frame);
  // spawn main task onto the scheduler
  kphp::log::assertion(io_scheduler.spawn(std::move(main_task)));
}

kphp::coro::task<> InstanceState::init_cli_instance() noexcept {
  instance_kind_ = instance_kind::cli;
  auto opt_output_stream{co_await kphp::component::stream::accept()};
  kphp::log::assertion(opt_output_stream.has_value());
  kphp::cli::init_cli_server(std::move(*opt_output_stream));
}

kphp::coro::task<> InstanceState::init_server_instance() noexcept {
  static constexpr std::string_view SERVER_SOFTWARE_VALUE = "K2/KPHP";
  static constexpr std::string_view SERVER_SIGNATURE_VALUE = "K2/KPHP Server v0.0.1";

  { // common initialization
    auto& server{php_script_mutable_globals_singleton.get_superglobals().v$_SERVER};
    using namespace PhpServerSuperGlobalIndices;
    server.set_value(string{SERVER_SOFTWARE.data(), SERVER_SOFTWARE.size()}, string{SERVER_SOFTWARE_VALUE.data(), SERVER_SOFTWARE_VALUE.size()});
    server.set_value(string{SERVER_SIGNATURE.data(), SERVER_SIGNATURE.size()}, string{SERVER_SIGNATURE_VALUE.data(), SERVER_SIGNATURE_VALUE.size()});
  }

  auto opt_request_stream{co_await kphp::component::stream::accept()};
  kphp::log::assertion(opt_request_stream.has_value());
  auto request_stream{std::move(*opt_request_stream)};

  kphp::stl::vector<std::byte, kphp::memory::script_allocator> request{};
  if (auto expected{co_await kphp::component::fetch_request(request_stream, kphp::component::read_ext::append(request))}; !expected) [[unlikely]] {
    kphp::log::error("failed to read a request: stream -> {}", request_stream.descriptor());
  }

  tl::magic request_magic{};
  tl::fetcher tlf{request};
  kphp::log::assertion(request_magic.fetch(tlf));

  switch (request_magic.value) {
  case tl::K2_INVOKE_HTTP_MAGIC:
    instance_kind_ = instance_kind::http_server;
    kphp::http::init_server(std::move(request_stream), std::move(request));
    break;
  case tl::K2_INVOKE_RPC_MAGIC:
    instance_kind_ = instance_kind::rpc_server;
    kphp::rpc::init_server(std::move(request_stream), std::move(request));
    break;
  case tl::K2_INVOKE_JOB_WORKER_MAGIC:
    kphp::log::error("job worker server is currently not supported");
  default:
    kphp::log::error("unexpected server request with magic: {:#x}", request_magic.value);
  }
}

template<image_kind kind>
kphp::coro::task<> InstanceState::run_instance_prologue() noexcept {
  static_assert(kind != image_kind::invalid);
  image_kind_ = kind;

  // common initialization
  {
    const auto time_mcs{f$_microtime_float()};
    constexpr auto sapi_name{resolve_sapi_name<kind>()};

    auto& superglobals{php_script_mutable_globals_singleton.get_superglobals()};
    superglobals.v$_ENV = component_state.env;

    using namespace PhpServerSuperGlobalIndices;
    superglobals.v$_SERVER.set_value(string{REQUEST_TIME.data(), REQUEST_TIME.size()}, static_cast<int64_t>(time_mcs));
    superglobals.v$_SERVER.set_value(string{REQUEST_TIME_FLOAT.data(), REQUEST_TIME_FLOAT.size()}, static_cast<double>(time_mcs));
    superglobals.v$d$PHP_SAPI = string{sapi_name.data(), sapi_name.size()};
  }

  if (k2::component_access(kphp::confdata::COMPONENT_LINK_ALIAS) == k2::errno_ok) { // TODO: we want to do it during either component state init or warmup
    const auto started_at{kphp::time::now()};
    co_await confdata_instance_state.init();
    const auto elapsed{std::chrono::duration_cast<std::chrono::microseconds>(kphp::time::now() - started_at)};

    // Match k2-node's StatsHouse tag slots and microsecond units.
    using tag = std::pair<std::string_view, std::string_view>;
    const std::array tags{tag{"3", k2::describe()->image_name}, tag{"4", "confdata_init"}};
    std::ignore = kphp::diagnostics::metric::empty().send_value("k2_instance_time", tags, static_cast<double>(elapsed.count()));
  } else {
    kphp::log::info("confdata initialization skipped: component link '{}' is unavailable", kphp::confdata::COMPONENT_LINK_ALIAS);
  }

  if constexpr (kind == image_kind::cli || kind == image_kind::server) {
    // TODO set these headers in CLI and HTTP modes only
    static constexpr std::string_view DEFAULT_SERVER_NAME{"nginx/0.3.33"};
    static constexpr std::string_view DEFAULT_CONTENT_TYPE{"text/html; charset=windows-1251"};

    http_server_instance_state.add_header(kphp::http::headers::SERVER, DEFAULT_SERVER_NAME, false);
    http_server_instance_state.add_header(kphp::http::headers::CONTENT_TYPE, DEFAULT_CONTENT_TYPE, false);
  }

  // specific initialization
  if constexpr (kind == image_kind::cli) {
    co_await init_cli_instance();
  } else if constexpr (kind == image_kind::server) {
    co_await init_server_instance();
  }
}

template kphp::coro::task<> InstanceState::run_instance_prologue<image_kind::cli>();
template kphp::coro::task<> InstanceState::run_instance_prologue<image_kind::server>();
template kphp::coro::task<> InstanceState::run_instance_prologue<image_kind::oneshot>();
template kphp::coro::task<> InstanceState::run_instance_prologue<image_kind::multishot>();

// === finalization ===============================================================================

kphp::coro::task<> InstanceState::finalize_cli_instance() noexcept {
  co_await kphp::cli::finalize_cli_server();
}

kphp::coro::task<> InstanceState::finalize_server_instance() const noexcept {
  switch (instance_kind()) {
  case instance_kind::http_server: {
    co_await kphp::http::finalize_server();
    break;
  }
  case instance_kind::rpc_server:
  case instance_kind::job_server:
    break;
  default:
    kphp::log::error("unexpected instance kind: {}", std::to_underlying(instance_kind()));
  }
  co_return;
}

void InstanceState::request_shutdown(std::optional<int32_t> exit_code) noexcept {
  if (exit_code) {
    if (shutdown_state_ == shutdown_state::finished) {
      k2::exit(*exit_code);
    }
    shutdown_exit_code_ = exit_code;
    if (shutdown_state_ == shutdown_state::finalizing &&
        (instance_kind() != instance_kind::http_server || http_server_instance_state.response_state != kphp::http::response_state::sending_headers)) {
      // Let an in-flight response finish. The only PHP executed by finalization itself
      // is the HTTP headers callback, which can be abandoned before the response is sent.
      return;
    }
  } else if (shutdown_state_ != shutdown_state::not_started) {
    return;
  }

  if (!fork_instance_state.set_shutdown_pending(true)) {
    io_scheduler.spawn_control(start_instance_epilogue());
  }
}

kphp::coro::task<> InstanceState::start_instance_epilogue() noexcept {
  // Cut off old continuations before running any PHP in the new shutdown fork.
  fork_instance_state.cancel_unfinished();
  wait_queue_instance_state.discard_pending();
  fork_instance_state.set_shutdown_pending(false);
  kphp::forks::start(run_instance_epilogue(shutdown_state_ == shutdown_state::not_started));
  co_return;
}

kphp::coro::task<> InstanceState::run_instance_epilogue(bool run_callbacks) noexcept {
  if (run_callbacks) {
    shutdown_state_ = shutdown_state::callbacks;
    while (!shutdown_functions.empty()) {
      auto callback{std::move(shutdown_functions.front())};
      shutdown_functions.pop_front();
      co_await kphp::forks::id_managed(std::move(callback));
    }
  } else {
    // exit() during shutdown skips the remaining callbacks.
    shutdown_functions.clear();
  }

  shutdown_state_ = shutdown_state::finalizing;
  switch (image_kind()) {
  case image_kind::oneshot:
  case image_kind::multishot:
    break;
  case image_kind::cli:
    co_await kphp::forks::id_managed(finalize_cli_instance());
    break;
  case image_kind::server:
    co_await kphp::forks::id_managed(finalize_server_instance());
    break;
  default:
    kphp::log::error("unexpected image kind: {}", std::to_underlying(image_kind()));
  }
  shutdown_state_ = shutdown_state::finished;

  // Stop session with internal Web component
  if (auto& web_state{WebInstanceState::get()}; web_state.session.has_value()) {
    web_state.session_is_finished = true;
    web_state.session.reset();
  }
  confdata_instance_state.release();

  if (shutdown_exit_code_) {
    k2::exit(*shutdown_exit_code_);
  }
  if (component_state.exit_after_response) {
    k2::exit(0);
  }
}
