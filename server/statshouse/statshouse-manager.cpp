// Compiler for PHP (aka KPHP)
// Copyright (c) 2023 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "server/statshouse/statshouse-manager.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <variant>

#include "common/precise-time.h"
#include "common/resolver.h"
#include "common/wrappers/overloaded.h"
#include "runtime/instance-cache.h"
#include "runtime/interface.h"
#include "runtime/runtime-builtin-stats.h"
#include "server/confdata-stats.h"
#include "server/job-workers/shared-memory-manager.h"
#include "server/json-logger.h"
#include "server/php-queries.h"
#include "server/php-runner.h"
#include "server/server-config.h"
#include "server/server-stats.h"
#include "server/shared-data.h"

namespace {
template<typename T>
T unpack(const std::atomic<T> &value) {
  return value.load(std::memory_order_relaxed);
}

inline size_t get_memory_used(size_t acquired, size_t released, size_t buffer_size) {
  return acquired > released ? (acquired - released) * buffer_size : 0;
}

// GCC 8 inlines copies of pack_string() (third-party/statshouse.h) into add_request_stats() and merges them
// (cross-jumping), after which it loses the relation between `len` and the source object and emits
// false positive -Warray-bounds for the "return_code" literal. Hiding the literal behind a noinline
// function (GCC 8 only) keeps its bounds invisible to the merged copies.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ == 8
__attribute__((noinline))
#endif
std::string_view get_return_code_tag_name() {
  return "return_code";
}

const char *get_current_worker_type() {
  switch (process_type) {
    case ProcessType::http_worker: return "http";
    case ProcessType::rpc_worker:  return "rpc";
    case ProcessType::job_worker:  return "job";
    default: return "";
  }
}

const char *script_error_to_str(script_error_t error) {
  switch (error) {
    case script_error_t::no_error:                return "ok";
    case script_error_t::memory_limit:            return "memory_limit";
    case script_error_t::timeout:                 return "timeout";
    case script_error_t::exception:               return "exception";
    case script_error_t::stack_overflow:          return "stack_overflow";
    case script_error_t::php_assert:              return "php_assert";
    case script_error_t::http_connection_close:   return "http_connection_close";
    case script_error_t::rpc_connection_close:    return "rpc_connection_close";
    case script_error_t::net_event_error:         return "net_event_error";
    case script_error_t::post_data_loading_error: return "post_data_loading_error";
    default:                                      return "unclassified_error";
  }
}
} // namespace

StatsHouseManager::StatsHouseManager(const std::string &ip, int port)
  : client(ip, port){};

void StatsHouseManager::set_common_tags() {
  const auto &config = vk::singleton<ServerConfig>::get();
  if (!config.get_environment().empty()) {
    client.set_environment(config.get_environment());
  }
  client.set_tag_cluster(config.get_cluster_name());
  client.set_tag_host(kdb_gethostname());
  client.set_tag_dc_name(config.get_dc_name());
}

void StatsHouseManager::generic_cron_check_if_tag_host_needed() {
  using namespace std::chrono_literals;

  static SharedData::time_point last_check_tp;
  auto now_tp = SharedData::clock::now();

  // check is done every 5 sec
  if (now_tp - last_check_tp < 5s) {
    return;
  }
  last_check_tp = now_tp;

  auto &shared_data = vk::singleton<SharedData>::get();

  if (need_write_enable_tag_host) {
    // if php script called kphp_turn_on_host_tag_in_inner_statshouse_metrics_toggle()
    // we store current time in shared memory to make other processes enable host tag.
    // NB: so far it never happens in master process
    shared_data.store_start_use_host_in_statshouse_metrics_timestamp(now_tp);
    need_write_enable_tag_host = false;
    client.enable_tag_host();
    return;
  }

  // then every process checks the timestamp from shared memory to decide whether to enable host tag or not
  auto tp = shared_data.load_start_use_host_in_statshouse_metrics_timestamp();
  if (now_tp - tp < 30s) {
    client.enable_tag_host();
  } else {
    // if 30 secs has already passed, disable tag host
    client.disable_tag_host();
  }
}

void StatsHouseManager::add_request_stats(uint64_t script_time_ns, uint64_t net_time_ns, uint64_t script_max_running_interval_ns,  script_error_t error,
                                          const memory_resource::MemoryStats &script_memory_stats, const std::optional<runtime_builtins_stats::request_stats_t> &builtin_stats,
                                          uint64_t script_queries, uint64_t long_script_queries,
                                          uint64_t script_user_time_ns, uint64_t script_system_time_ns,
                                          uint64_t script_init_time, uint64_t http_connection_process_time,
                                          uint64_t voluntary_context_switches, uint64_t involuntary_context_switches) {
  const char *worker_type = get_current_worker_type();
  const char *status = script_error_to_str(error);
  // format the return code on the stack;
  // the std::min tells GCC 8 that the length fits the buffer, otherwise it loses the
  // relation while inlining pack_string() and emits false positive -Warray-bounds
  std::array<char, 16> return_code_str;
  const size_t return_code_len = std::min(static_cast<size_t>(std::distance(return_code_str.begin(), std::to_chars(return_code_str.begin(), return_code_str.end(), get_http_return_code()).ptr)),
                                          return_code_str.size());

  client.metric("kphp_request_time").tag("script").tag(worker_type).tag(status).write_value(script_time_ns);
  client.metric("kphp_request_time").tag("net").tag(worker_type).tag(status).write_value(net_time_ns);
  client.metric("kphp_request_script_time_max_running_interval").tag(worker_type).tag(status).write_value(script_max_running_interval_ns);
  client.metric("kphp_request_cpu_time").tag("user").tag(worker_type).tag(status).write_value(script_user_time_ns);
  client.metric("kphp_request_cpu_time").tag("system").tag(worker_type).tag(status).write_value(script_system_time_ns);
  client.metric("kphp_request_init_time").tag(worker_type).tag(status).write_value(script_init_time);
  if (process_type == ProcessType::http_worker) {
    client.metric("kphp_http_connection_process_time").tag(get_return_code_tag_name(), std::string_view{return_code_str.data(), return_code_len}).tag(status).write_value(http_connection_process_time);
  }

  client.metric("kphp_by_host_request_time", true).tag("script").tag(worker_type).write_value(script_time_ns);
  client.metric("kphp_by_host_request_time", true).tag("net").tag(worker_type).write_value(net_time_ns);
  client.metric("kphp_by_host_request_cpu_time", true).tag("user").tag(worker_type).tag(status).write_value(script_user_time_ns);
  client.metric("kphp_by_host_request_cpu_time", true).tag("system").tag(worker_type).tag(status).write_value(script_system_time_ns);
  client.metric("kphp_by_host_request_init_time", true).tag(worker_type).tag(status).write_value(script_init_time);
  if (process_type == ProcessType::http_worker) {
    client.metric("kphp_by_host_http_connection_process_time", true).tag(get_return_code_tag_name(), std::string_view{return_code_str.data(), return_code_len}).tag(status).write_value(http_connection_process_time);
  }

  if (error != script_error_t::no_error) {
    client.metric("kphp_request_errors").tag(status).tag(worker_type).write_count(1);
    client.metric("kphp_by_host_request_errors", true).tag(status).tag(worker_type).write_count(1);
  }

  if (builtin_stats.has_value()) {
    for (const auto& [builtin_name, call_number] : (*builtin_stats).builtin_stats) {
      client.metric("kphp_request_builtin_stats").tag(builtin_name).write_value(call_number);
    }
    for (const auto& [virtual_builtin_name, call_number] : (*builtin_stats).virtual_builtin_stats) {
      client.metric("kphp_request_builtin_stats").tag(virtual_builtin_name.c_str()).write_value(call_number);
    }
  }

  client.metric("kphp_memory_script_usage").tag("used").tag(worker_type).write_value(script_memory_stats.memory_used);
  client.metric("kphp_memory_script_usage").tag("real_used").tag(worker_type).write_value(script_memory_stats.real_memory_used);

  client.metric("kphp_by_host_memory_script_usage", true).tag("used").tag(worker_type).write_value(script_memory_stats.memory_used);
  client.metric("kphp_by_host_memory_script_usage", true).tag("real_used").tag(worker_type).write_value(script_memory_stats.real_memory_used);

  client.metric("kphp_memory_script_allocated_total").tag(worker_type).write_value(script_memory_stats.total_memory_allocated);
  client.metric("kphp_memory_script_allocations_count").tag(worker_type).write_value(script_memory_stats.total_allocations);

  client.metric("kphp_requests_outgoing_queries").tag(worker_type).write_value(script_queries);
  client.metric("kphp_requests_outgoing_long_queries").tag(worker_type).write_value(long_script_queries);

  client.metric("kphp_request_scheduler_context_switches").tag("voluntary").tag(status).write_value(voluntary_context_switches);
  client.metric("kphp_request_scheduler_context_switches").tag("involuntary").tag(status).write_value(involuntary_context_switches);

  client.metric("kphp_by_host_request_scheduler_context_switches", true).tag("voluntary").tag(status).write_value(voluntary_context_switches);
  client.metric("kphp_by_host_request_scheduler_context_switches", true).tag("involuntary").tag(status).write_value(involuntary_context_switches);
}

void StatsHouseManager::add_job_stats(uint64_t job_wait_ns, uint64_t request_memory_used, uint64_t request_real_memory_used, uint64_t response_memory_used,
                                     uint64_t response_real_memory_used) {
  client.metric("kphp_job_queue_time").write_value(job_wait_ns);

  client.metric("kphp_job_request_memory_usage").tag("used").write_value(request_memory_used);
  client.metric("kphp_job_request_memory_usage").tag("real_used").write_value(request_real_memory_used);

  client.metric("kphp_job_response_memory_usage").tag("used").write_value(response_memory_used);
  client.metric("kphp_job_response_memory_usage").tag("real_used").write_value(response_real_memory_used);
}

void StatsHouseManager::add_job_common_memory_stats(uint64_t job_common_request_memory_used, uint64_t job_common_request_real_memory_used) {
  dl::CriticalSectionGuard guard; // It's called from script context, so we need to ensure SIGALRM won't interrupt us here
  client.metric("kphp_job_common_request_memory").tag("used").write_value(job_common_request_memory_used);
  client.metric("kphp_job_common_request_memory").tag("real_used").write_value(job_common_request_real_memory_used);
}

void StatsHouseManager::add_worker_memory_stats(const mem_info_t &mem_stats) {
  const char *worker_type = get_current_worker_type();
  client.metric("kphp_workers_memory").tag(worker_type).tag("vm_peak").write_value(mem_stats.vm_peak);
  client.metric("kphp_workers_memory").tag(worker_type).tag("vm").write_value(mem_stats.vm);
  client.metric("kphp_workers_memory").tag(worker_type).tag("rss").write_value(mem_stats.rss);
  client.metric("kphp_workers_memory").tag(worker_type).tag("rss_peak").write_value(mem_stats.rss_peak);

  client.metric("kphp_by_host_workers_memory", true).tag(worker_type).tag("vm_peak").write_value(mem_stats.vm_peak);
  client.metric("kphp_by_host_workers_memory", true).tag(worker_type).tag("vm").write_value(mem_stats.vm);
  client.metric("kphp_by_host_workers_memory", true).tag(worker_type).tag("rss").write_value(mem_stats.rss);
  client.metric("kphp_by_host_workers_memory", true).tag(worker_type).tag("rss_peak").write_value(mem_stats.rss_peak);
}

void StatsHouseManager::add_common_master_stats(const workers_stats_t &workers_stats,
                                                const memory_resource::MemoryStats &instance_cache_memory_stats,
                                                double cpu_s_usage, double cpu_u_usage,
                                                long long int instance_cache_memory_swaps_ok, long long int instance_cache_memory_swaps_fail) {
  if (engine_tag) {
    client.metric("kphp_version").tag(std::to_string(engine_tag_number)).write_count(1);
    client.metric("kphp_by_host_version", true).tag(std::to_string(engine_tag_number)).write_count(1);
  }

  client.metric("kphp_uptime").write_value(get_uptime());

  const auto general_worker_group = vk::singleton<ServerStats>::get().collect_workers_stat(WorkerType::general_worker);
  client.metric("kphp_workers_general_processes").tag("working").write_value(general_worker_group.running_workers);
  client.metric("kphp_workers_general_processes").tag("working_but_waiting").write_value(general_worker_group.waiting_workers);
  client.metric("kphp_workers_general_processes").tag("ready_for_accept").write_value(general_worker_group.ready_for_accept_workers);

  client.metric("kphp_by_host_workers_general_processes", true).tag("working").write_value(general_worker_group.running_workers);
  client.metric("kphp_by_host_workers_general_processes", true).tag("working_but_waiting").write_value(general_worker_group.waiting_workers);
  client.metric("kphp_by_host_workers_general_processes", true).tag("ready_for_accept").write_value(general_worker_group.ready_for_accept_workers);

  const auto job_worker_group = vk::singleton<ServerStats>::get().collect_workers_stat(WorkerType::job_worker);
  client.metric("kphp_workers_job_processes").tag("working").write_value(job_worker_group.running_workers);
  client.metric("kphp_workers_job_processes").tag("working_but_waiting").write_value(job_worker_group.waiting_workers);
  client.metric("kphp_workers_job_processes").tag("ready_for_accept").write_value(job_worker_group.total_workers - job_worker_group.running_workers);

  client.metric("kphp_by_host_workers_job_processes", true).tag("working").write_value(job_worker_group.running_workers);
  client.metric("kphp_by_host_workers_job_processes", true).tag("working_but_waiting").write_value(job_worker_group.waiting_workers);
  client.metric("kphp_by_host_workers_job_processes", true).tag("ready_for_accept").write_value(job_worker_group.total_workers -
                                                                                                job_worker_group.running_workers);

  client.metric("kphp_server_workers").tag("started").write_value(workers_stats.tot_workers_started);
  client.metric("kphp_server_workers").tag("dead").write_value(workers_stats.tot_workers_dead);
  client.metric("kphp_server_workers").tag("strange_dead").write_value(workers_stats.tot_workers_strange_dead);
  client.metric("kphp_server_workers").tag("killed").write_value(workers_stats.workers_killed);
  client.metric("kphp_server_workers").tag("hung").write_value(workers_stats.workers_hung);
  client.metric("kphp_server_workers").tag("terminated").write_value(workers_stats.workers_terminated);
  client.metric("kphp_server_workers").tag("failed").write_value(workers_stats.workers_failed);

  client.metric("kphp_cpu_usage").tag("sys").write_value(cpu_s_usage);
  client.metric("kphp_cpu_usage").tag("user").write_value(cpu_u_usage);

  client.metric("kphp_by_host_cpu_usage", true).tag("sys").write_value(cpu_s_usage);
  client.metric("kphp_by_host_cpu_usage", true).tag("user").write_value(cpu_u_usage);

  auto total_workers_json_count = vk::singleton<ServerStats>::get().collect_json_count_stat();
  uint64_t master_json_logs_count = vk::singleton<JsonLogger>::get().get_json_logs_count();
  client.metric("kphp_server_total_json_logs_count").write_value(std::get<0>(total_workers_json_count) + master_json_logs_count);
  client.metric("kphp_server_total_json_traces_count").write_value(std::get<1>(total_workers_json_count));

  client.metric("kphp_instance_cache_memory").tag("limit").write_value(instance_cache_memory_stats.memory_limit);
  client.metric("kphp_instance_cache_memory").tag("used").write_value(instance_cache_memory_stats.memory_used);
  client.metric("kphp_instance_cache_memory").tag("real_used").write_value(instance_cache_memory_stats.real_memory_used);

  client.metric("kphp_instance_cache_memory_defragmentation_calls").write_value(instance_cache_memory_stats.defragmentation_calls);

  client.metric("kphp_instance_cache_memory_pieces").tag("huge").write_value(instance_cache_memory_stats.huge_memory_pieces);
  client.metric("kphp_instance_cache_memory_pieces").tag("small").write_value(instance_cache_memory_stats.small_memory_pieces);

  client.metric("kphp_instance_cache_memory_buffer_swaps").tag("ok").write_value(instance_cache_memory_swaps_ok);
  client.metric("kphp_instance_cache_memory_buffer_swaps").tag("fail").write_value(instance_cache_memory_swaps_fail);

  const auto &instance_cache_element_stats = instance_cache_get_stats();
  client.metric("kphp_instance_cache_elements").tag("stored").write_value(unpack(instance_cache_element_stats.elements_stored));
  client.metric("kphp_instance_cache_elements").tag("stored_with_delay").write_value(unpack(instance_cache_element_stats.elements_stored_with_delay));
  client.metric("kphp_instance_cache_elements").tag("storing_skipped_due_recent_update").write_value(unpack(instance_cache_element_stats.elements_storing_skipped_due_recent_update));
  client.metric("kphp_instance_cache_elements").tag("storing_delayed_due_mutex").write_value(unpack(instance_cache_element_stats.elements_storing_delayed_due_mutex));
  client.metric("kphp_instance_cache_elements").tag("fetched").write_value(unpack(instance_cache_element_stats.elements_fetched));
  client.metric("kphp_instance_cache_elements").tag("missed").write_value(unpack(instance_cache_element_stats.elements_missed));
  client.metric("kphp_instance_cache_elements").tag("missed_earlier").write_value(unpack(instance_cache_element_stats.elements_missed_earlier));
  client.metric("kphp_instance_cache_elements").tag("expired").write_value(unpack(instance_cache_element_stats.elements_expired));
  client.metric("kphp_instance_cache_elements").tag("created").write_value(unpack(instance_cache_element_stats.elements_created));
  client.metric("kphp_instance_cache_elements").tag("destroyed").write_value(unpack(instance_cache_element_stats.elements_destroyed));
  client.metric("kphp_instance_cache_elements").tag("cached").write_value(unpack(instance_cache_element_stats.elements_cached));
  client.metric("kphp_instance_cache_elements").tag("logically_expired_and_ignored").write_value(unpack(instance_cache_element_stats.elements_logically_expired_and_ignored));
  client.metric("kphp_instance_cache_elements").tag("logically_expired_but_fetched").write_value(unpack(instance_cache_element_stats.elements_logically_expired_but_fetched));

  using namespace job_workers;
  if (vk::singleton<job_workers::SharedMemoryManager>::get().is_initialized()) {
    const JobStats &job_stats = vk::singleton<SharedMemoryManager>::get().get_stats();
    client.metric("kphp_workers_jobs_queue_size").write_value(unpack(job_stats.job_queue_size));
    this->add_job_workers_shared_memory_stats(job_stats);
  }
}

void StatsHouseManager::add_init_master_stats(uint64_t total_init_ns, uint64_t confdata_init_ns) {
  client.metric("kphp_by_host_master_total_init_time", true).write_value(total_init_ns);
  client.metric("kphp_by_host_master_confdata_init_time", true).write_value(confdata_init_ns);
}

void StatsHouseManager::add_extended_instance_cache_stats(std::string_view type, std::string_view status, const string &key, uint64_t size) {
  dl::CriticalSectionGuard guard;
  string normalize_key = instance_cache_key_normalization_function(key);
  client.metric("kphp_instance_cache_data_size", true).tag(type).tag(status).tag(normalize_key.c_str()).write_value(size);
}

void StatsHouseManager::add_job_workers_shared_memory_stats(const job_workers::JobStats &job_stats) {
  using namespace job_workers;

  size_t total_used = this->add_job_workers_shared_messages_stats(job_stats.messages, JOB_SHARED_MESSAGE_BYTES);

  constexpr std::array<const char *, JOB_EXTRA_MEMORY_BUFFER_BUCKETS> extra_memory_prefixes{
    "256kb", "512kb", "1mb", "2mb", "4mb", "8mb", "16mb", "32mb", "64mb",
  };
  for (size_t i = 0; i != JOB_EXTRA_MEMORY_BUFFER_BUCKETS; ++i) {
    const size_t buffer_size = get_extra_shared_memory_buffer_size(i);
    total_used += this->add_job_workers_shared_memory_buffers_stats(job_stats.extra_memory[i], extra_memory_prefixes[i], buffer_size);
  }

  client.metric("kphp_job_workers_shared_memory").tag("limit").write_value(job_stats.memory_limit);
  client.metric("kphp_job_workers_shared_memory").tag("used").write_value(total_used);
}

size_t StatsHouseManager::add_job_workers_shared_messages_stats(const job_workers::JobStats::MemoryBufferStats &memory_buffers_stats,
                                                               size_t buffer_size) {
  using namespace job_workers;

  const size_t acquired_buffers = unpack(memory_buffers_stats.acquired);
  const size_t released_buffers = unpack(memory_buffers_stats.released);
  const size_t memory_used = get_memory_used(acquired_buffers, released_buffers, buffer_size);

  client.metric("kphp_job_workers_shared_messages").tag("reserved").write_value(memory_buffers_stats.count);
  client.metric("kphp_job_workers_shared_messages").tag("acquire_fails").write_value(unpack(memory_buffers_stats.acquire_fails));
  client.metric("kphp_job_workers_shared_messages").tag("acquired").write_value(acquired_buffers);
  client.metric("kphp_job_workers_shared_messages").tag("released").write_value(released_buffers);

  return memory_used;
}

size_t StatsHouseManager::add_job_workers_shared_memory_buffers_stats(const job_workers::JobStats::MemoryBufferStats &memory_buffers_stats, const char *size_tag,
                                                                     size_t buffer_size) {
  using namespace job_workers;

  const size_t acquired_buffers = unpack(memory_buffers_stats.acquired);
  const size_t released_buffers = unpack(memory_buffers_stats.released);
  const size_t memory_used = get_memory_used(acquired_buffers, released_buffers, buffer_size);

  client.metric("kphp_job_workers_shared_extra_buffers").tag(size_tag).tag("reserved").write_value(memory_buffers_stats.count);
  client.metric("kphp_job_workers_shared_extra_buffers").tag(size_tag).tag("acquire_fails").write_value(unpack(memory_buffers_stats.acquire_fails));
  client.metric("kphp_job_workers_shared_extra_buffers").tag(size_tag).tag("acquired").write_value(acquired_buffers);
  client.metric("kphp_job_workers_shared_extra_buffers").tag(size_tag).tag("released").write_value(released_buffers);

  return memory_used;
}

void StatsHouseManager::add_confdata_master_stats(const ConfdataStats &confdata_stats) {
  const auto &memory_stats = confdata_stats.get_memory_stats();
  client.metric("kphp_confdata_memory").tag("limit").write_value(memory_stats.memory_limit);
  client.metric("kphp_confdata_memory").tag("used").write_value(memory_stats.memory_used);
  client.metric("kphp_confdata_memory").tag("real_used").write_value(memory_stats.real_memory_used);

  client.metric("kphp_confdata_tree_nodes").tag("no_dots").write_value(confdata_stats.simple_key_elements);
  client.metric("kphp_confdata_tree_nodes").tag("one_dot").write_value(confdata_stats.one_dot_wildcards);
  client.metric("kphp_confdata_tree_nodes").tag("two_dots").write_value(confdata_stats.two_dots_wildcards);
  client.metric("kphp_confdata_tree_nodes").tag("predefined_wildcard").write_value(confdata_stats.predefined_wildcards);
  client.metric("kphp_confdata_tree_nodes").tag("total").write_value(confdata_stats.total_rb_tree_size);

  if (confdata_stats.time_since_last_update > std::chrono::nanoseconds::zero()) {
    client.metric("kphp_confdata_time_since_last_update").write_value(confdata_stats.time_since_last_update.count());
  }

  const auto &events = confdata_stats.event_counters;
  client.metric("kphp_confdata_events").tag("set").write_value(events.set_events.total + events.set_forever_events.total);
  client.metric("kphp_confdata_events").tag("set_blacklisted").write_value(events.set_events.blacklisted + events.set_forever_events.blacklisted);
  client.metric("kphp_confdata_events").tag("delete").write_value(events.delete_events.total);
  client.metric("kphp_confdata_events").tag("delete_blacklisted").write_value(events.delete_events.blacklisted);
  client.metric("kphp_confdata_events").tag("throttled_out").write_value(events.throttled_out_total_events);

  client.metric("kphp_confdata_update_fails").tag("ignored").write_value(confdata_stats.ignored_updates);
  client.metric("kphp_confdata_update_fails").tag("timed_out").write_value(confdata_stats.timed_out_updates);

  for (const auto &[section_name, size] : confdata_stats.heaviest_sections_by_count.sorted_desc) {
    if (section_name != nullptr && size > 0) { // section_name looks like "highload."
      client.metric("kphp_confdata_sections_by_count").tag(section_name->c_str()).write_value(size);
    }
  }
}

void StatsHouseManager::add_confdata_binlog_reader_stats(const binlog_reader_stats& confdata_stats) noexcept {
  client.metric("kphp_confdata_next_binlog_wait_time").tag("binlog_name", confdata_stats.next_binlog_expectator_name).write_value(confdata_stats.next_binlog_wait_time.count());
}

void StatsHouseManager::add_slow_net_event_stats(const slow_net_event_stats::stats_t& stats) noexcept {
  std::visit(overloaded{[this](const slow_net_event_stats::slow_rpc_response_stats& rpc_query_stat) noexcept -> void {
                          // FIXME: it's enough to have it equal 10, but due to bug in GCC we are forced to use a length > 253
                          constexpr auto MAX_INT_STRING_LENGTH = 254;
                          std::array<char, MAX_INT_STRING_LENGTH> buf{};
                          const auto chars{std::to_chars(buf.data(), buf.data() + buf.size(), rpc_query_stat.actor_or_port)};
                          client.metric("kphp_slow_rpc_response")
                              .tag(rpc_query_stat.tl_function_name != nullptr ? rpc_query_stat.tl_function_name : "unknown")
                              .tag({buf.data(), static_cast<size_t>(chars.ptr - buf.data())})
                              .tag(rpc_query_stat.is_error ? "error" : "success")
                              .write_value(rpc_query_stat.response_time);
                        },
                        [this](const slow_net_event_stats::slow_job_worker_response_stats& jw_response_stat) noexcept {
                          client.metric("kphp_slow_job_worker_response")
                              .tag(jw_response_stat.class_name != nullptr ? jw_response_stat.class_name : "unknown")
                              .write_value(jw_response_stat.response_time);
                        },
                        [this](const slow_net_event_stats::slow_curl_response_stats& curl_response_stat) noexcept {
                          std::string_view curl_kind = "unknown";
                          switch (curl_response_stat.kind) {
                          case slow_net_event_stats::slow_curl_response_stats::curl_kind::sync:
                            curl_kind = "sync";
                            break;
                          case slow_net_event_stats::slow_curl_response_stats::curl_kind::async:
                            curl_kind = "async";
                            break;
                          }

                          static constexpr size_t CURL_URL_MAX_LEN = 128;
                          std::string_view slow_url = "unknown";
                          if (curl_response_stat.opt_url.has_value()) {
                            slow_url = curl_response_stat.opt_url.value();
                            if (const size_t pos = slow_url.find_first_of('?'); pos != std::string_view::npos) {
                              slow_url.remove_suffix(slow_url.size() - pos);
                            }

                            slow_url = slow_url.substr(0, std::min(slow_url.size(), CURL_URL_MAX_LEN));
                          }

                          client.metric("kphp_slow_curl_response").tag(curl_kind).tag(slow_url).write_value(curl_response_stat.response_time);
                        }},
             stats);
}

void StatsHouseManager::add_regex_time_stats(const RegexTimeStats& stats) noexcept {
  if (stats.total == 0) {
    return;
  }
  static constexpr std::string_view metric_name{"kphp_builtin_time"};
  client.metric(metric_name).tag("is_K2", "no").tag("group", "regexp").tag("method", "total").write_value(stats.total);
  for (size_t i = 0; i < REGEX_BUILTIN_NAMES.size(); ++i) {
    if (stats.methods[i] == 0) {
      continue;
    }
    client.metric(metric_name).tag("is_K2", "no").tag("group", "regexp").tag("method", REGEX_BUILTIN_NAMES[i]).write_value(stats.methods[i]);
  }
}

void StatsHouseManager::add_crypto_time_stats(const CryptoTimeStats& stats) noexcept {
  if (stats.total == 0) {
    return;
  }
  static constexpr std::string_view metric_name{"kphp_builtin_time"};
  client.metric(metric_name).tag("is_K2", "no").tag("group", "crypto").tag("method", "total").write_value(stats.total);
  for (size_t i = 0; i < CRYPTO_BUILTIN_NAMES.size(); ++i) {
    if (stats.methods[i] == 0) {
      continue;
    }
    client.metric(metric_name).tag("is_K2", "no").tag("group", "crypto").tag("method", CRYPTO_BUILTIN_NAMES[i]).write_value(stats.methods[i]);
  }
}

void StatsHouseManager::add_curl_time_stats(const CurlTimeStats& stats) noexcept {
  if (stats.total == 0) {
    return;
  }
  static constexpr std::string_view metric_name{"kphp_builtin_time"};
  client.metric(metric_name).tag("is_K2", "no").tag("group", "curl").tag("method", "total").write_value(stats.total);
  for (size_t i = 0; i < CURL_BUILTIN_NAMES.size(); ++i) {
    if (stats.methods[i] == 0) {
      continue;
    }
    client.metric(metric_name).tag("is_K2", "no").tag("group", "curl").tag("method", CURL_BUILTIN_NAMES[i]).write_value(stats.methods[i]);
  }
}
