// Compiler for PHP (aka KPHP)
// Copyright (c) 2025 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "common/algorithms/hashes.h"
#include "runtime-common/core/allocator/pool-allocator.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-light/k2-platform/k2-api.h"
#include "runtime-light/stdlib/diagnostics/logs.h"
#include "runtime-light/stdlib/instance-cache/instance-cache-state.h"
#include "runtime-light/stdlib/visitors/instance-deep-copy-visitor.h"
#include "runtime-light/stdlib/visitors/instance-deep-estimate-size-visitor.h"

namespace instance_cache_details {

// converts php ttl seconds to platform milliseconds
// non-positive and unrepresentable values select the infinite ttl sentinel
inline uint64_t normalize_ttl_ms(int64_t ttl_sec) noexcept {
  static constexpr uint64_t INFINITY_TTL_MS{std::numeric_limits<uint64_t>::max()};
  return (ttl_sec <= 0 || ttl_sec > (INFINITY_TTL_MS / 1000)) ? INFINITY_TTL_MS : static_cast<uint64_t>(ttl_sec) * 1000;
}

} // namespace instance_cache_details

// shared memory layout: class_name_hash(u64) | class_instance shell | inner data
template<typename InstanceType>
bool f$instance_cache_store(const string& key, class_instance<InstanceType> instance, int64_t ttl_sec = 0) noexcept {
  static constexpr double FRESHNESS_ELEMENT_RATIO{0.2};
  static constexpr auto freshness_ratio{[](uint64_t now, uint64_t expires_at) noexcept {
    static constexpr double IMMORTAL_RATIO{0.5};
    return expires_at == 0 ? IMMORTAL_RATIO : static_cast<double>(now) / static_cast<double>(expires_at);
  }};

  if (key.empty()) [[unlikely]] {
    kphp::log::warning("instance_cache_store. empty key is not supported");
    return false;
  }
  if (instance.is_null()) [[unlikely]] {
    kphp::log::warning("instance_cache_store. can't store a null instance: key -> {}", key.c_str());
    return false;
  }
  if (ttl_sec < 0) [[unlikely]] {
    kphp::log::warning("instance_cache_store. ttl less than 0, key will be stored forever: ttl -> {}, key -> {}", ttl_sec, key.c_str());
    ttl_sec = 0;
  }

  std::string_view name{std::string_view{key.c_str(), key.size()}};

  if (auto shared_memory_info_result{k2::shared_memory_info(name)}; shared_memory_info_result.has_value()) {
    const k2::SharedMemoryInfo info{*shared_memory_info_result};
    if (!info.is_own && freshness_ratio(info.now, info.expires_at) < FRESHNESS_ELEMENT_RATIO) {
      return false;
    }
  }

  kphp::visitors::instance_deep_estimate_size_visitor estimate_size_visitor{};
  if (!estimate_size_visitor.process_instance(instance)) [[unlikely]] {
    kphp::log::warning("instance_cache_store. failed to estimate instance size: key -> {}", key.c_str());
    return false;
  }
  const size_t estimated_size{estimate_size_visitor.get_estimated_size()};
  constexpr size_t instance_size{sizeof(class_instance<InstanceType>)};
  constexpr size_t hash_size{sizeof(uint64_t)};

  auto alloc_result{k2::shared_memory_alloc(hash_size + instance_size + estimated_size)};
  if (!alloc_result.has_value()) [[unlikely]] {
    kphp::log::warning("instance_cache_store. failed to allocate shared memory: error -> {}, key -> {}", alloc_result.error(), key.c_str());
    return false;
  }
  std::byte* mem{static_cast<std::byte*>(alloc_result.value())};

  const uint64_t class_name_hash{InstanceType::get_class_name_hash()};
  std::memcpy(mem, std::addressof(class_name_hash), hash_size);
  // deep-copies the object graph into the inner area and rewrites the instance's fields to point at the copies,
  // so the whole graph ends up inside the shared-memory block.
  // All copies are pinned with ExtraRefCnt::for_instance_cache and are never freed individually -- the platform owns the block.
  kphp::memory::pool_allocator allocator{kphp::memory::pool_allocator::external_memory{}, std::next(mem, hash_size + instance_size), estimated_size,
                                         /*oom_handling_mem_size=*/0};
  if (!kphp::visitors::copy_instance_into_pool(instance, allocator, ExtraRefCnt::for_instance_cache)) [[unlikely]] {
    kphp::log::assertion(k2::shared_memory_release(mem).has_value());
    kphp::log::warning("instance_cache_store. failed to deep-copy instance into shared memory: estimated size -> {}, key -> {}", estimated_size, key.c_str());
    return false;
  }
  std::construct_at(reinterpret_cast<class_instance<InstanceType>*>(std::next(mem, hash_size)), std::move(instance));

  // the platform expects ttl in milliseconds, while the PHP API accepts seconds
  if (auto publish_result{
          k2::shared_memory_publish(std::string_view{key.c_str(), key.size()}, mem, instance_cache_details::normalize_ttl_ms(ttl_sec), false, true)};
      publish_result.has_value()) {
    InstanceCacheInstanceState::get().request_cache.insert_or_assign(key, std::span{mem, hash_size + instance_size + estimated_size});
    return true;
  } else {
    // publish is expected to always succeed here (ignore_if_exist=true, valid key/memory), so this should never actually happen.
    kphp::log::assertion(k2::shared_memory_release(mem).has_value());
    kphp::log::warning("instance_cache_store. failed to publish shared memory: error -> {}, key -> {}", publish_result.error(), key.c_str());
    return false;
  }
}

template<typename ClassInstanceType>
ClassInstanceType f$instance_cache_fetch(const string& class_name, const string& key, bool /* even_if_expired */ = false) noexcept {
  static_assert(is_class_instance_v<ClassInstanceType>, "class_instance<> type expected");
  constexpr size_t hash_size{sizeof(uint64_t)};
  constexpr size_t instance_size{sizeof(ClassInstanceType)};

  if (key.empty()) [[unlikely]] {
    kphp::log::warning("instance_cache_fetch. empty key is not supported");
    return {};
  }
  // materialize and validates a shared memory block: returns a null instance if the block is malformed or belongs to another class
  const auto materialize{[&class_name, &key](std::span<const std::byte> mem) noexcept -> ClassInstanceType {
    if (mem.size() < hash_size + instance_size) [[unlikely]] {
      kphp::log::warning("instance_cache_fetch. shared memory is too small: size -> {}, expected at least -> {}, key -> {}", mem.size(),
                         hash_size + instance_size, key.c_str());
      return {};
    }

    uint64_t stored_class_name_hash{};
    std::memcpy(std::addressof(stored_class_name_hash), mem.data(), sizeof(stored_class_name_hash));

    if (stored_class_name_hash != vk::murmur_hash<uint64_t>(class_name.c_str(), class_name.size())) [[unlikely]] {
      kphp::log::warning("instance_cache_fetch. trying to fetch incompatible instance class: class -> {}, key -> {}", class_name.c_str(), key.c_str());
      return {};
    }

    return *reinterpret_cast<const ClassInstanceType*>(std::next(mem.data(), hash_size));
  }};

  auto& request_cache{InstanceCacheInstanceState::get().request_cache};
  if (auto it{request_cache.find(key)}; it != request_cache.end()) {
    return materialize(it->second);
  }

  auto get_result{k2::shared_memory_get(std::string_view{key.c_str(), key.size()})};
  if (!get_result.has_value()) {
    return {};
  }
  request_cache.insert_or_assign(key, get_result.value());
  return materialize(get_result.value());
}

inline bool f$instance_cache_update_ttl(const string& key, int64_t ttl_sec = 0) noexcept {
  if (key.empty()) [[unlikely]] {
    kphp::log::warning("instance_cache_update_ttl. empty key is not supported");
    return false;
  }
  if (ttl_sec < 0) [[unlikely]] {
    kphp::log::warning("instance_cache_update_ttl. ttl less than 0, key will be stored forever: ttl -> {}, key -> {}", ttl_sec, key.c_str());
    ttl_sec = 0;
  }

  // the platform expects ttl in milliseconds, while the PHP API accepts seconds
  return k2::shared_memory_republish(std::string_view{key.c_str(), key.size()}, instance_cache_details::normalize_ttl_ms(ttl_sec)).has_value();
}

inline bool f$instance_cache_delete(const string& key) noexcept {
  constexpr uint8_t EARLY_EXPIRATION_ELEMENT_PERCENTILE{80};
  constexpr uint64_t EXPIRED_ELEMENT_REMAINING_LIFETIME_LIMIT_MS{1000};

  if (key.empty()) [[unlikely]] {
    kphp::log::warning("instance_cache_delete. empty key is not supported");
    return false;
  }
  InstanceCacheInstanceState::get().request_cache.erase(key);
  return k2::shared_memory_seek_ttl_to(std::string_view{key.c_str(), key.size()}, EARLY_EXPIRATION_ELEMENT_PERCENTILE,
                                       EXPIRED_ELEMENT_REMAINING_LIFETIME_LIMIT_MS)
      .has_value();
}
