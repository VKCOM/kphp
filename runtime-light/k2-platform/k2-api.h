// Compiler for PHP (aka KPHP)
// Copyright (c) 2024 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <pwd.h>
#include <span>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <tuple>
#include <type_traits>
#include <utility>

#define K2_API_HEADER_H
#include "runtime-light/k2-platform/k2-header.h"
#undef K2_API_HEADER_H

namespace k2 {

namespace details {

inline constexpr size_t DEFAULT_MEMORY_ALIGN = 16;

#define TLS_INITIAL_EXEC __attribute__((tls_model("initial-exec")))

TLS_INITIAL_EXEC inline thread_local const ImageState* image_state_ptr{};         // NOLINT
TLS_INITIAL_EXEC inline thread_local const ComponentState* component_state_ptr{}; // NOLINT
TLS_INITIAL_EXEC inline thread_local InstanceState* instance_state_ptr{};         // NOLINT

#undef TLS_INITIAL_EXEC

} // namespace details

inline constexpr int32_t errno_ok = 0;
inline constexpr int32_t errno_e2big = E2BIG;
inline constexpr int32_t errno_ebadfd = EBADF;
inline constexpr int32_t errno_ebusy = EBUSY;
inline constexpr int32_t errno_enodev = ENODEV;
inline constexpr int32_t errno_einval = EINVAL;
inline constexpr int32_t errno_enodata = ENODATA;
inline constexpr int32_t errno_efault = EFAULT;
inline constexpr int32_t errno_enomem = ENOMEM;
inline constexpr int32_t errno_etimedout = ETIMEDOUT;
inline constexpr int32_t errno_eshutdown = ESHUTDOWN;
inline constexpr int32_t errno_ecanceled = ECANCELED;
inline constexpr int32_t errno_erange = ERANGE;
inline constexpr int32_t errno_enoent = ENOENT;
inline constexpr int32_t errno_eopnotsupp = EOPNOTSUPP;
inline constexpr int32_t errno_ealready = EALREADY;
inline constexpr int32_t errno_einprogress = EINPROGRESS;
inline constexpr int32_t errno_eagain = EAGAIN;

using descriptor = uint64_t;
inline constexpr k2::descriptor INVALID_PLATFORM_DESCRIPTOR = 0;

enum class stream_kind : uint8_t { component, udp, tcp };

using IOStatus = IOStatus;

using StreamStatus = StreamStatus;

using UpdateStatus = UpdateStatus;

using TimePoint = TimePoint;

using SystemTime = SystemTime;

using PollStatus = PollStatus;

using ImageInfo = ImageInfo;

using SharedMemoryInfo = SharedMemoryInfo;

using RpcKind = RpcKind;

using ControlFlags = ControlFlags;

using HashAlgorithm = HashAlgorithm;

using DigestAlgorithm = DigestAlgorithm;

using CipherMode = CipherMode;

using RsaPadding = RsaPadding;

inline const ImageInfo* describe() noexcept {
  return k2_describe();
}

inline const ControlFlags* control_flags() noexcept {
  return k2_control_flags();
}

inline const ImageState* image_state() noexcept {
  return details::image_state_ptr;
}

inline const ComponentState* component_state() noexcept {
  return details::component_state_ptr;
}

inline InstanceState* instance_state() noexcept {
  return details::instance_state_ptr;
}

inline void* alloc_align(size_t size, size_t align) noexcept {
  return k2_alloc(size, align);
}

inline void* alloc(size_t size) noexcept {
  return k2::alloc_align(size, details::DEFAULT_MEMORY_ALIGN);
}

inline void* realloc(void* ptr, size_t new_size) noexcept {
  return k2_realloc(ptr, new_size);
}

inline void* realloc_checked(void* ptr, size_t old_size, size_t align, size_t new_size) noexcept {
  return k2_realloc_checked(ptr, old_size, align, new_size);
}

inline void free(void* ptr) noexcept {
  k2_free(ptr);
}

inline void free_checked(void* ptr, size_t size, size_t align) noexcept {
  k2_free_checked(ptr, size, align);
}

inline std::expected<void*, int32_t> shared_memory_alloc(size_t size, size_t align = k2::details::DEFAULT_MEMORY_ALIGN) noexcept {
  void* pointer{nullptr};
  if (auto error_code{k2_shared_memory_alloc(size, align, std::addressof(pointer))}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {pointer};
}

inline std::expected<void, int32_t> shared_memory_publish(std::string_view name, const void* memory, uint64_t ttl_ms, bool as_mut,
                                                          bool ignore_if_exist) noexcept {
  if (auto error_code{k2_shared_memory_publish(name.data(), name.length(), memory, ttl_ms, as_mut, ignore_if_exist)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<std::span<const std::byte>, int32_t> shared_memory_get(std::string_view name) noexcept {
  const void* pointer{nullptr};
  size_t size{};
  if (auto error_code{k2_shared_memory_get(name.data(), name.length(), std::addressof(pointer), std::addressof(size))}; error_code != k2::errno_ok)
      [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {std::span{static_cast<const std::byte*>(pointer), size}};
}

inline std::expected<void, int32_t> shared_memory_republish(std::string_view name, uint64_t ttl) noexcept {
  if (auto error_code{k2_shared_memory_republish(name.data(), name.length(), ttl)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> shared_memory_seek_ttl_to(std::string_view name, uint8_t percentile, uint64_t remaining_lifetime_limit) noexcept {
  if (auto error_code{k2_shared_memory_seek_ttl_to(name.data(), name.length(), percentile, remaining_lifetime_limit)}; error_code != k2::errno_ok)
      [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> shared_memory_release(const void* ptr) noexcept {
  if (auto error_code{k2_shared_memory_release(ptr)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<const k2::SharedMemoryInfo, int32_t> shared_memory_info(std::string_view name) noexcept {
  k2::SharedMemoryInfo info{};
  if (auto error_code{k2_shared_memory_info(name.data(), name.length(), std::addressof(info))}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return info;
}

[[noreturn]] inline void exit(int32_t exit_code) noexcept {
  k2_exit(exit_code);
}

inline uint32_t getpid() noexcept {
  return k2_getpid();
}

inline uid_t getuid() noexcept {
  return k2_getuid();
}

inline int32_t getpwuid_r(uid_t uid, struct passwd* pwd, std::span<std::byte> buffer, struct passwd** result) noexcept {
  return k2_getpwuid_r(uid, pwd, reinterpret_cast<char*>(buffer.data()), buffer.size(), result);
}

inline int64_t sysconf(int32_t name) noexcept {
  return k2_sysconf(name);
}

inline int32_t uname(struct utsname* addr) noexcept {
  return k2_uname(addr);
}

inline int32_t open(k2::descriptor* descriptor, size_t name_len, const char* name) noexcept {
  return k2_open(descriptor, name_len, name);
}

inline int32_t fopen(k2::descriptor* descriptor, std::string_view path, std::string_view mode) noexcept {
  return k2_fopen(descriptor, path.data(), path.size(), mode.data(), mode.size());
}

inline auto opendir(std::string_view path) noexcept -> std::expected<k2::descriptor, int32_t> {
  k2::descriptor descriptor{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_opendir(std::addressof(descriptor), path.data(), path.size())}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return descriptor;
}

inline std::expected<void, int32_t> mkdir(std::string_view path, mode_t mode, bool recursive) noexcept {
  if (auto error_code{k2_mkdir(path.data(), path.size(), mode, recursive)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline auto readdir(k2::descriptor descriptor) noexcept {
  static constexpr auto deleter_creator{
      [](size_t size, size_t align) noexcept { return [size, align](void* ptr) noexcept { k2::free_checked(ptr, size, align); }; }};

  using deleter_type = std::invoke_result_t<decltype(deleter_creator), size_t, size_t>;
  using unique_ptr_type = std::unique_ptr<char, deleter_type>;
  struct dirent {
    std::pair<unique_ptr_type, size_t> filename;
    std::pair<unique_ptr_type, size_t> path;
  };
  using return_type = std::optional<std::expected<dirent, int32_t>>;

  DirEntry entry{};
  DirEntry* result{};
  if (auto error_code{k2_readdir(descriptor, std::addressof(entry), std::addressof(result))}; error_code != k2::errno_ok) [[unlikely]] {
    return return_type{std::unexpected{error_code}};
  }

  return result == std::addressof(entry)
             ? return_type{dirent{
                   .filename = {unique_ptr_type{entry.filename, std::invoke(deleter_creator, entry.filename_len, entry.filename_align)}, entry.filename_len},
                   .path = {{entry.path, std::invoke(deleter_creator, entry.path_len, entry.path_align)}, entry.path_len}}}
             : return_type{std::nullopt};
}

inline std::expected<void, int32_t> access(std::string_view path, int32_t mode) noexcept {
  if (auto error_code{k2_access(path.data(), path.size(), mode)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> unlink(std::string_view path) noexcept {
  if (auto error_code{k2_unlink(path.data(), path.size())}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  } else {
    return {};
  }
}

inline int32_t component_access(std::string_view component_name) noexcept {
  return k2_component_access(component_name.size(), component_name.data());
}

inline std::expected<void, int32_t> openssl_rand_bytes(std::span<std::byte> bytes, int32_t* openssl_err = nullptr) noexcept {
  if (bytes.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (auto error_code{k2_openssl_rand_bytes(bytes.data(), static_cast<int32_t>(bytes.size()), openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_rand_add(std::span<const std::byte> bytes, double randomness) noexcept {
  if (bytes.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (auto error_code{k2_openssl_rand_add(bytes.data(), static_cast<int32_t>(bytes.size()), randomness)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<k2::descriptor, int32_t> openssl_pem_read_bio_x509(std::span<const std::byte> pem) noexcept {
  if (pem.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  k2::descriptor x509_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_pem_read_bio_x509(pem.data(), static_cast<int32_t>(pem.size()), std::addressof(x509_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {x509_d};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_get_subject_name(k2::descriptor x509_d) noexcept {
  k2::descriptor name_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_get_subject_name(x509_d, std::addressof(name_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {name_d};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_get_issuer_name(k2::descriptor x509_d) noexcept {
  k2::descriptor name_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_get_issuer_name(x509_d, std::addressof(name_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {name_d};
}

inline std::expected<std::pair<k2::descriptor, std::string_view>, int32_t> openssl_x509_name_oneline(k2::descriptor name_d) noexcept {
  const char* str{nullptr};
  k2::descriptor str_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_name_oneline(name_d, std::addressof(str), std::addressof(str_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {std::pair{str_d, std::string_view{str}}};
}

inline std::expected<int32_t, int32_t> openssl_x509_name_entry_count(k2::descriptor name_d) noexcept {
  int32_t count{0};
  if (auto error_code{k2_openssl_x509_name_entry_count(name_d, std::addressof(count))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {count};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_name_get_entry(k2::descriptor name_d, int32_t loc) noexcept {
  k2::descriptor entry_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_name_get_entry(name_d, loc, std::addressof(entry_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {entry_d};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_name_entry_get_object(k2::descriptor entry_d) noexcept {
  k2::descriptor obj_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_name_entry_get_object(entry_d, std::addressof(obj_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {obj_d};
}

inline std::expected<int32_t, int32_t> openssl_obj_obj2nid(k2::descriptor obj_d) noexcept {
  int32_t nid{0};
  if (auto error_code{k2_openssl_obj_obj2nid(obj_d, std::addressof(nid))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {nid};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_name_entry_get_data(k2::descriptor entry_d) noexcept {
  k2::descriptor str_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_name_entry_get_data(entry_d, std::addressof(str_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {str_d};
}

inline std::expected<std::span<const std::byte>, int32_t> openssl_asn1_string_get0_data(k2::descriptor str_d) noexcept {
  const void* data{nullptr};
  if (auto error_code{k2_openssl_asn1_string_get0_data(str_d, std::addressof(data))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  int32_t len{0};
  if (auto error_code{k2_openssl_asn1_string_length(str_d, std::addressof(len))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {std::span{static_cast<const std::byte*>(data), static_cast<size_t>(len)}};
}

inline std::expected<std::string_view, int32_t> openssl_obj_nid2sn(int32_t nid) noexcept {
  const char* str{nullptr};
  if (auto error_code{k2_openssl_obj_nid2sn(nid, std::addressof(str))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {str};
}

inline std::expected<std::string_view, int32_t> openssl_obj_nid2ln(int32_t nid) noexcept {
  const char* str{nullptr};
  if (auto error_code{k2_openssl_obj_nid2ln(nid, std::addressof(str))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {str};
}

inline std::expected<uint64_t, int32_t> openssl_x509_subject_name_hash(k2::descriptor x509_d) noexcept {
  uint64_t hash{0};
  if (auto error_code{k2_openssl_x509_subject_name_hash(x509_d, std::addressof(hash))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {hash};
}

inline std::expected<int64_t, int32_t> openssl_x509_get_version(k2::descriptor x509_d) noexcept {
  int64_t version{0};
  if (auto error_code{k2_openssl_x509_get_version(x509_d, std::addressof(version))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {version};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_getm_not_before(k2::descriptor x509_d) noexcept {
  k2::descriptor time_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_getm_not_before(x509_d, std::addressof(time_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {time_d};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_getm_not_after(k2::descriptor x509_d) noexcept {
  k2::descriptor time_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_getm_not_after(x509_d, std::addressof(time_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {time_d};
}

inline std::expected<k2::descriptor, int32_t> openssl_asn1_time_new() noexcept {
  k2::descriptor time_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_asn1_time_new(std::addressof(time_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {time_d};
}

inline std::expected<void, int32_t> openssl_asn1_time_set(k2::descriptor time_d, int64_t t) noexcept {
  if (auto error_code{k2_openssl_asn1_time_set(time_d, t)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

struct asn1_time_diff {
  int32_t days{0};
  int32_t seconds{0};
};

inline std::expected<asn1_time_diff, int32_t> openssl_asn1_time_diff(k2::descriptor from_d, k2::descriptor to_d, int32_t* openssl_err = nullptr) noexcept {
  asn1_time_diff diff{};
  if (auto error_code{k2_openssl_asn1_time_diff(from_d, to_d, std::addressof(diff.days), std::addressof(diff.seconds), openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {diff};
}

inline std::expected<asn1_time_diff, int32_t> openssl_asn1_time_diff_from_now(k2::descriptor to_d, int32_t* openssl_err = nullptr) noexcept {
  asn1_time_diff diff{};
  if (auto error_code{k2_openssl_asn1_time_diff_from_now(to_d, std::addressof(diff.days), std::addressof(diff.seconds), openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {diff};
}

inline std::expected<asn1_time_diff, int32_t> openssl_asn1_time_diff_to_now(k2::descriptor from_d, int32_t* openssl_err = nullptr) noexcept {
  asn1_time_diff diff{};
  if (auto error_code{k2_openssl_asn1_time_diff_to_now(from_d, std::addressof(diff.days), std::addressof(diff.seconds), openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {diff};
}

inline std::expected<int32_t, int32_t> openssl_x509_purpose_get_count() noexcept {
  int32_t count{0};
  if (auto error_code{k2_openssl_x509_purpose_get_count(std::addressof(count))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {count};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_purpose_get0(int32_t idx) noexcept {
  k2::descriptor purpose_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_purpose_get0(idx, std::addressof(purpose_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {purpose_d};
}

inline std::expected<int32_t, int32_t> openssl_x509_purpose_get_id(k2::descriptor purpose_d) noexcept {
  int32_t id{0};
  if (auto error_code{k2_openssl_x509_purpose_get_id(purpose_d, std::addressof(id))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {id};
}

inline std::expected<std::string_view, int32_t> openssl_x509_purpose_get0_name(k2::descriptor purpose_d) noexcept {
  const char* str{nullptr};
  if (auto error_code{k2_openssl_x509_purpose_get0_name(purpose_d, std::addressof(str))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {str};
}

inline std::expected<std::string_view, int32_t> openssl_x509_purpose_get0_sname(k2::descriptor purpose_d) noexcept {
  const char* str{nullptr};
  if (auto error_code{k2_openssl_x509_purpose_get0_sname(purpose_d, std::addressof(str))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {str};
}

inline std::expected<int32_t, int32_t> openssl_x509_check_purpose(k2::descriptor x509_d, int32_t id, int32_t ca) noexcept {
  int32_t result{0};
  if (auto error_code{k2_openssl_x509_check_purpose(x509_d, id, ca, std::addressof(result))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {result};
}

inline std::expected<k2::descriptor, int32_t> openssl_x509_get_pubkey(k2::descriptor x509_d) noexcept {
  k2::descriptor pkey_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_x509_get_pubkey(x509_d, std::addressof(pkey_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {pkey_d};
}

inline std::expected<k2::descriptor, int32_t> openssl_pem_read_bio_pubkey(std::span<const std::byte> pem) noexcept {
  if (pem.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  k2::descriptor pkey_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_pem_read_bio_pubkey(pem.data(), static_cast<int32_t>(pem.size()), std::addressof(pkey_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {pkey_d};
}

inline std::expected<k2::descriptor, int32_t> openssl_pem_read_bio_private_key(std::span<const std::byte> pem, std::span<const std::byte> pass) noexcept {
  if (pem.size() > std::numeric_limits<int32_t>::max() || pass.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  k2::descriptor pkey_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_pem_read_bio_private_key(pem.data(), static_cast<int32_t>(pem.size()), pass.data(), static_cast<int32_t>(pass.size()),
                                                          std::addressof(pkey_d))};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {pkey_d};
}

inline std::expected<int32_t, int32_t> openssl_evp_pkey_id(k2::descriptor pkey_d) noexcept {
  int32_t id{0};
  if (auto error_code{k2_openssl_evp_pkey_id(pkey_d, std::addressof(id))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {id};
}

inline std::expected<bool, int32_t> openssl_evp_pkey_is_rsa(k2::descriptor pkey_d) noexcept {
  int32_t is_rsa{0};
  if (auto error_code{k2_openssl_evp_pkey_is_rsa(pkey_d, std::addressof(is_rsa))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return is_rsa != 0;
}

inline std::expected<int32_t, int32_t> openssl_evp_pkey_size(k2::descriptor pkey_d) noexcept {
  int32_t size{0};
  if (auto error_code{k2_openssl_evp_pkey_size(pkey_d, std::addressof(size))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {size};
}

inline std::expected<k2::descriptor, int32_t> openssl_evp_pkey_get1_rsa(k2::descriptor pkey_d) noexcept {
  k2::descriptor rsa_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_evp_pkey_get1_rsa(pkey_d, std::addressof(rsa_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {rsa_d};
}

inline std::expected<int32_t, int32_t> openssl_rsa_public_encrypt(std::span<const std::byte> from, std::span<std::byte> to, k2::descriptor rsa_d,
                                                                  RsaPadding padding, int32_t* openssl_err = nullptr) noexcept {
  if (from.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (to.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  int32_t written{0};
  if (auto error_code{k2_openssl_rsa_public_encrypt(from.data(), static_cast<int32_t>(from.size()), to.data(), static_cast<int32_t>(to.size()), rsa_d, padding,
                                                    std::addressof(written), openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {written};
}

inline std::expected<int32_t, int32_t> openssl_rsa_private_decrypt(std::span<const std::byte> from, std::span<std::byte> to, k2::descriptor rsa_d,
                                                                   RsaPadding padding, int32_t* openssl_err = nullptr) noexcept {
  if (from.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (to.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  int32_t written{0};
  if (auto error_code{k2_openssl_rsa_private_decrypt(from.data(), static_cast<int32_t>(from.size()), to.data(), static_cast<int32_t>(to.size()), rsa_d, padding,
                                                     std::addressof(written), openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {written};
}

inline std::expected<k2::descriptor, int32_t> openssl_evp_md_ctx_new() noexcept {
  k2::descriptor md_ctx_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_evp_md_ctx_new(std::addressof(md_ctx_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {md_ctx_d};
}

inline std::expected<void, int32_t> openssl_evp_sign_init(k2::descriptor md_ctx_d, DigestAlgorithm algorithm, int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_evp_sign_init(md_ctx_d, algorithm, openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_sign_update(k2::descriptor md_ctx_d, std::span<const std::byte> data, int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_evp_sign_update(md_ctx_d, data.data(), data.size(), openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_verify_init(k2::descriptor md_ctx_d, DigestAlgorithm algorithm, int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_evp_verify_init(md_ctx_d, algorithm, openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_verify_update(k2::descriptor md_ctx_d, std::span<const std::byte> data,
                                                              int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_evp_verify_update(md_ctx_d, data.data(), data.size(), openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<uint32_t, int32_t> openssl_evp_sign_final(k2::descriptor md_ctx_d, std::span<std::byte> sig, k2::descriptor pkey_d,
                                                               int32_t* openssl_err = nullptr) noexcept {
  uint32_t sig_len{0};
  if (auto error_code{k2_openssl_evp_sign_final(md_ctx_d, sig.data(), sig.size(), std::addressof(sig_len), pkey_d, openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {sig_len};
}

inline std::expected<bool, int32_t> openssl_evp_verify_final(k2::descriptor md_ctx_d, std::span<const std::byte> sig, k2::descriptor pkey_d,
                                                             int32_t* openssl_err = nullptr) noexcept {
  if (sig.size() > std::numeric_limits<uint32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  int32_t verified{0};
  if (auto error_code{k2_openssl_evp_verify_final(md_ctx_d, sig.data(), static_cast<uint32_t>(sig.size()), pkey_d, std::addressof(verified), openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {verified != 0};
}

inline std::expected<k2::descriptor, int32_t> openssl_evp_get_cipherbyname(std::string_view name) noexcept {
  if (name.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  k2::descriptor cipher_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_evp_get_cipherbyname(name.data(), static_cast<int32_t>(name.size()), std::addressof(cipher_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {cipher_d};
}

inline std::expected<int32_t, int32_t> openssl_evp_cipher_key_length(k2::descriptor cipher_d) noexcept {
  int32_t key_len{0};
  if (auto error_code{k2_openssl_evp_cipher_key_length(cipher_d, std::addressof(key_len))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {key_len};
}

inline std::expected<int32_t, int32_t> openssl_evp_cipher_iv_length(k2::descriptor cipher_d) noexcept {
  int32_t iv_len{0};
  if (auto error_code{k2_openssl_evp_cipher_iv_length(cipher_d, std::addressof(iv_len))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {iv_len};
}

inline std::expected<int32_t, int32_t> openssl_evp_cipher_block_size(k2::descriptor cipher_d) noexcept {
  int32_t block_size{0};
  if (auto error_code{k2_openssl_evp_cipher_block_size(cipher_d, std::addressof(block_size))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {block_size};
}

inline std::expected<uint32_t, int32_t> openssl_evp_cipher_mode(k2::descriptor cipher_d) noexcept {
  uint32_t mode{0};
  if (auto error_code{k2_openssl_evp_cipher_mode(cipher_d, std::addressof(mode))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {mode};
}

inline std::expected<k2::descriptor, int32_t> openssl_evp_cipher_ctx_new() noexcept {
  k2::descriptor cipher_ctx_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_evp_cipher_ctx_new(std::addressof(cipher_ctx_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {cipher_ctx_d};
}

inline std::expected<void, int32_t> openssl_evp_cipher_init_ex(k2::descriptor cipher_ctx_d, k2::descriptor cipher_d, std::span<const std::byte> key,
                                                               std::span<const std::byte> iv, int32_t enc, int32_t* openssl_err = nullptr) noexcept {
  if (key.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (iv.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (auto error_code{k2_openssl_evp_cipher_init_ex(cipher_ctx_d, cipher_d, key.data(), static_cast<int32_t>(key.size()), iv.data(),
                                                    static_cast<int32_t>(iv.size()), enc, openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_cipher_ctx_set_iv_len(k2::descriptor cipher_ctx_d, int32_t iv_len, int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_evp_cipher_ctx_set_iv_len(cipher_ctx_d, iv_len, openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_cipher_ctx_get_tag(k2::descriptor cipher_ctx_d, std::span<std::byte> tag,
                                                                   int32_t* openssl_err = nullptr) noexcept {
  if (tag.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (auto error_code{k2_openssl_evp_cipher_ctx_get_tag(cipher_ctx_d, tag.data(), static_cast<int32_t>(tag.size()), openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_cipher_ctx_set_tag(k2::descriptor cipher_ctx_d, std::span<const std::byte> tag,
                                                                   int32_t* openssl_err = nullptr) noexcept {
  if (tag.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (auto error_code{k2_openssl_evp_cipher_ctx_set_tag(cipher_ctx_d, tag.data(), static_cast<int32_t>(tag.size()), openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_cipher_ctx_set_tag_len(k2::descriptor cipher_ctx_d, int32_t tag_len, int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_evp_cipher_ctx_set_tag_len(cipher_ctx_d, tag_len, openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_cipher_ctx_set_ccm_data_len(k2::descriptor cipher_ctx_d, int32_t data_len,
                                                                            int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_evp_cipher_ctx_set_ccm_data_len(cipher_ctx_d, data_len, openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_cipher_ctx_set_key_length(k2::descriptor cipher_ctx_d, int32_t key_len,
                                                                          int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_evp_cipher_ctx_set_key_length(cipher_ctx_d, key_len, openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_evp_cipher_ctx_set_padding(k2::descriptor cipher_ctx_d, int32_t pad) noexcept {
  if (auto error_code{k2_openssl_evp_cipher_ctx_set_padding(cipher_ctx_d, pad)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<int32_t, int32_t> openssl_evp_cipher_update(k2::descriptor cipher_ctx_d, std::span<std::byte> out, std::span<const std::byte> in,
                                                                 int32_t* openssl_err = nullptr) noexcept {
  if (out.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (in.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  int32_t out_len{0};
  if (auto error_code{k2_openssl_evp_cipher_update(cipher_ctx_d, out.empty() ? nullptr : out.data(), static_cast<int32_t>(out.size()), std::addressof(out_len),
                                                   in.data(), static_cast<int32_t>(in.size()), openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {out_len};
}

inline std::expected<int32_t, int32_t> openssl_evp_cipher_final_ex(k2::descriptor cipher_ctx_d, std::span<std::byte> out,
                                                                   int32_t* openssl_err = nullptr) noexcept {
  if (out.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  int32_t out_len{0};
  if (auto error_code{k2_openssl_evp_cipher_final_ex(cipher_ctx_d, out.data(), static_cast<int32_t>(out.size()), std::addressof(out_len), openssl_err)};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {out_len};
}

inline std::expected<void, int32_t> openssl_sha1(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_sha1(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_sha224(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_sha224(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_sha256(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_sha256(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_sha384(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_sha384(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_sha512(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_sha512(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_md5(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_md5(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_ripemd160(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_ripemd160(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_md4(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_md4(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_md2(std::span<const std::byte> data, std::span<std::byte> md) noexcept {
  if (auto error_code{k2_openssl_md2(data.data(), data.size(), md.data(), md.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<k2::descriptor, int32_t> openssl_hmac_ctx_new() noexcept {
  k2::descriptor hmac_ctx_d{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_openssl_hmac_ctx_new(std::addressof(hmac_ctx_d))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {hmac_ctx_d};
}

inline std::expected<void, int32_t> openssl_hmac_init_ex(k2::descriptor hmac_ctx_d, std::span<const std::byte> key, HashAlgorithm algorithm,
                                                         int32_t* openssl_err = nullptr) noexcept {
  if (key.size() > std::numeric_limits<int32_t>::max()) [[unlikely]] {
    return std::unexpected{EINVAL};
  }

  if (auto error_code{k2_openssl_hmac_init_ex(hmac_ctx_d, key.data(), static_cast<int32_t>(key.size()), algorithm, openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<void, int32_t> openssl_hmac_update(k2::descriptor hmac_ctx_d, std::span<const std::byte> data, int32_t* openssl_err = nullptr) noexcept {
  if (auto error_code{k2_openssl_hmac_update(hmac_ctx_d, data.data(), data.size(), openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {};
}

inline std::expected<uint32_t, int32_t> openssl_hmac_final(k2::descriptor hmac_ctx_d, std::span<std::byte> md, int32_t* openssl_err = nullptr) noexcept {
  uint32_t md_len{0};
  if (auto error_code{k2_openssl_hmac_final(hmac_ctx_d, md.data(), md.size(), std::addressof(md_len), openssl_err)}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }

  return {md_len};
}

inline std::expected<k2::descriptor, int32_t> rpc_send_request(std::string_view actor_name, std::span<const std::byte> request_buffer,
                                                               k2::RpcKind rpc_kind) noexcept {
  k2::descriptor descriptor{};
  if (auto error_code{
          k2_rpc_send_request(actor_name.data(), actor_name.size(), request_buffer.data(), request_buffer.size(), rpc_kind, std::addressof(descriptor))};
      error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }
  return {descriptor};
}

inline std::expected<size_t, int32_t> rpc_get_response_size(k2::descriptor descriptor) noexcept {
  size_t size{};
  if (auto error_code{k2_rpc_get_response_size(descriptor, std::addressof(size))}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }
  return {size};
}

inline std::expected<void, int32_t> rpc_fetch_response(k2::descriptor descriptor, std::span<std::byte> buffer) noexcept {
  if (auto error_code{k2_rpc_fetch_response(descriptor, buffer.data(), buffer.size())}; error_code != k2::errno_ok) {
    return std::unexpected{error_code};
  }
  return {};
}

inline void stream_status(k2::descriptor descriptor, StreamStatus* status) noexcept {
  k2_stream_status(descriptor, status);
}

inline size_t write(k2::descriptor descriptor, std::span<const std::byte> buffer) noexcept {
  return k2_write(descriptor, buffer.size(), static_cast<const void*>(buffer.data()));
}

inline size_t stderr_write(std::span<const std::byte> buffer) noexcept {
  return k2_stderr_write(buffer.size(), static_cast<const void*>(buffer.data()));
}

inline size_t read(k2::descriptor descriptor, std::span<std::byte> buffer) noexcept {
  return k2_read(descriptor, buffer.size(), static_cast<void*>(buffer.data()));
}

inline size_t pread(k2::descriptor descriptor, std::span<std::byte> buffer, uint64_t offset) noexcept {
  return k2_pread(descriptor, buffer.size(), static_cast<void*>(buffer.data()), offset);
}

inline size_t readline(k2::descriptor descriptor, std::span<std::byte> buffer) noexcept {
  return k2_readline(descriptor, buffer.size(), static_cast<void*>(buffer.data()));
}

inline void* mmap(k2::descriptor* md, void* addr, size_t length, int32_t prot, int32_t flags, k2::descriptor fd, uint64_t offset) noexcept {
  return k2_mmap(md, addr, length, prot, flags, fd, offset);
}

inline std::expected<void, int32_t> madvise(void* addr, size_t length, int32_t advise) noexcept {
  if (auto error_code{k2_madvise(addr, length, advise)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

using MetricLabelName = MetricLabelName;
using MetricLabelValue = MetricLabelValue;
using MetricLabel = MetricLabel;

inline std::expected<k2::descriptor, int32_t> metrics_register_counter(std::string_view name, std::span<const MetricLabelName> label_names) noexcept {
  k2::descriptor md{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_metrics_register_counter(&md, name.data(), name.size(), label_names.data(), label_names.size())}; error_code != k2::errno_ok)
      [[unlikely]] {
    return std::unexpected{error_code};
  }
  return md;
}

inline std::expected<k2::descriptor, int32_t> metrics_register_gauge(std::string_view name, std::span<const MetricLabelName> label_names) noexcept {
  k2::descriptor md{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_metrics_register_gauge(&md, name.data(), name.size(), label_names.data(), label_names.size())}; error_code != k2::errno_ok)
      [[unlikely]] {
    return std::unexpected{error_code};
  }
  return md;
}

inline std::expected<k2::descriptor, int32_t> metrics_register_histogram(std::string_view name, std::span<const double> buckets,
                                                                         std::span<const MetricLabelName> label_names) noexcept {
  k2::descriptor md{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_metrics_register_histogram(&md, name.data(), name.size(), buckets.data(), buckets.size(), label_names.data(), label_names.size())};
      error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return md;
}

inline std::expected<k2::descriptor, int32_t> metrics_bind(k2::descriptor md, std::span<const MetricLabel> labels) noexcept {
  k2::descriptor sd{k2::INVALID_PLATFORM_DESCRIPTOR};
  if (auto error_code{k2_metrics_bind(&sd, md, labels.data(), labels.size())}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return sd;
}

inline std::expected<void, int32_t> metrics_counter_add(k2::descriptor sd, double value, uint64_t timestamp_ns) noexcept {
  if (auto error_code{k2_metrics_counter_add(sd, value, timestamp_ns)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> metrics_gauge_set(k2::descriptor sd, double value, uint64_t timestamp_ns) noexcept {
  if (auto error_code{k2_metrics_gauge_set(sd, value, timestamp_ns)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> metrics_histogram_observe(k2::descriptor sd, double value, uint64_t timestamp_ns) noexcept {
  if (auto error_code{k2_metrics_histogram_observe(sd, value, timestamp_ns)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> metrics_counter_add_with_labels(k2::descriptor md, double value, std::span<const MetricLabel> labels,
                                                                    uint64_t timestamp_ns) noexcept {
  if (auto error_code{k2_metrics_counter_add_with_labels(md, value, labels.data(), labels.size(), timestamp_ns)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> metrics_gauge_set_with_labels(k2::descriptor md, double value, std::span<const MetricLabel> labels,
                                                                  uint64_t timestamp_ns) noexcept {
  if (auto error_code{k2_metrics_gauge_set_with_labels(md, value, labels.data(), labels.size(), timestamp_ns)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> metrics_histogram_observe_with_labels(k2::descriptor md, double value, std::span<const MetricLabel> labels,
                                                                          uint64_t timestamp_ns) noexcept {
  if (auto error_code{k2_metrics_histogram_observe_with_labels(md, value, labels.data(), labels.size(), timestamp_ns)}; error_code != k2::errno_ok)
      [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline void please_shutdown(k2::descriptor descriptor) noexcept {
  k2_please_shutdown(descriptor);
}

inline void shutdown_write(k2::descriptor descriptor) noexcept {
  k2_shutdown_write(descriptor);
}

inline void instant(TimePoint* time_point) noexcept {
  k2_instant(time_point);
}

inline int32_t new_timer(k2::descriptor* descriptor, uint64_t duration_ns) noexcept {
  return k2_new_timer(descriptor, duration_ns);
}

inline int32_t timer_deadline(k2::descriptor descriptor, TimePoint* deadline) noexcept {
  return k2_timer_deadline(descriptor, deadline);
}

inline void free_descriptor(k2::descriptor descriptor) noexcept {
  k2_free_descriptor(descriptor);
}

inline k2::UpdateStatus take_update(k2::descriptor* descriptor) noexcept {
  return k2_take_update(descriptor);
}

using LogTaggedEntry = ::LogKeyValuePair;

inline void log(size_t level, std::string_view msg, std::span<LogTaggedEntry> tags) noexcept {
  const auto tags_count{tags.size()};
  const auto* tags_data{tags.data()};
  k2_log(level, msg.size(), msg.data(), tags_count, tags_data);
}

inline size_t log_level_enabled() noexcept {
  return k2_log_level_enabled();
}

inline void os_rnd(size_t len, void* bytes) noexcept {
  k2_os_rnd(len, bytes);
}

inline void system_time(SystemTime* system_time) noexcept {
  k2_system_time(system_time);
}

inline uint32_t args_count() noexcept {
  return k2_args_count();
}

inline auto arg_fetch(uint32_t arg_num) noexcept {
  const auto key_len{k2_args_key_len(arg_num)};
  const auto value_len{k2_args_value_len(arg_num)};

  // +1 since we get non-null-terminated strings from platform and we want to null-terminate them on our side
  auto* key_buffer{static_cast<char*>(k2::alloc(key_len + 1))};
  auto* value_buffer{static_cast<char*>(k2::alloc(value_len + 1))};
  k2_args_fetch(arg_num, key_buffer, value_buffer);
  // null-terminate
  key_buffer[key_len] = '\0';
  value_buffer[value_len] = '\0';

  return std::make_pair(std::unique_ptr<char, decltype(std::addressof(k2::free))>{key_buffer, k2::free},
                        std::unique_ptr<char, decltype(std::addressof(k2::free))>{value_buffer, k2::free});
}

inline uint32_t env_count() noexcept {
  return k2_env_count();
}

inline auto env_fetch(uint32_t arg_num) noexcept {
  const auto key_len{k2_env_key_len(arg_num)};
  const auto value_len{k2_env_value_len(arg_num)};

  // +1 since we get non-null-terminated strings from platform and we want to null-terminate them on our side
  auto* key_buffer{static_cast<char*>(k2::alloc(key_len + 1))};
  auto* value_buffer{static_cast<char*>(k2::alloc(value_len + 1))};
  k2_env_fetch(arg_num, key_buffer, value_buffer);
  // null-terminate
  key_buffer[key_len] = '\0';
  value_buffer[value_len] = '\0';

  return std::make_pair(std::unique_ptr<char, decltype(std::addressof(k2::free))>{key_buffer, k2::free},
                        std::unique_ptr<char, decltype(std::addressof(k2::free))>{value_buffer, k2::free});
}

inline int32_t set_timezone(std::string_view timezone) noexcept {
  return k2_set_timezone(timezone.data());
}

inline struct tm* localtime_r(const time_t* timer, struct tm* result) noexcept {
  return k2_localtime_r(timer, result);
}

inline int32_t uselocale(int32_t category, std::string_view locale) noexcept {
  return k2_uselocale(category, locale.data());
}

inline std::optional<std::string_view> current_locale_name(int32_t category) noexcept {
  auto* name{k2_current_locale_name(category)};
  if (name == nullptr) [[unlikely]] {
    return std::nullopt;
  }
  return std::string_view{name};
}

inline int32_t udp_connect(k2::descriptor* descriptor, const char* host, size_t host_len) noexcept {
  return k2_udp_connect(descriptor, host, host_len);
}

inline int32_t tcp_connect(k2::descriptor* descriptor, const char* host, size_t host_len) noexcept {
  return k2_tcp_connect(descriptor, host, host_len);
}

inline int32_t iconv_open(void** iconv_cd, const char* tocode, const char* fromcode) noexcept {
  return k2_iconv_open(iconv_cd, tocode, fromcode);
}

inline void iconv_close(void* iconv_cd) noexcept {
  k2_iconv_close(iconv_cd);
}

inline int32_t iconv(size_t* result, void* iconv_cd, char** inbuf, size_t* inbytesleft, char** outbuf, size_t* outbytesleft) noexcept {
  return k2_iconv(result, iconv_cd, inbuf, inbytesleft, outbuf, outbytesleft);
}

struct SymbolInfo {
  std::unique_ptr<char, decltype(std::addressof(k2::free))> name;
  std::unique_ptr<char, decltype(std::addressof(k2::free))> filename;
  uint32_t lineno;
};

inline std::expected<k2::SymbolInfo, int32_t> resolve_symbol(void* addr) noexcept {
  size_t name_len{};
  if (auto error_code{k2_symbol_name_len(addr, std::addressof(name_len))}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  size_t filename_len{};
  if (auto error_code{k2_symbol_filename_len(addr, std::addressof(filename_len))}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }

  // +1 since we get non-null-terminated strings from platform and we want to null-terminate them on our side
  auto* name{static_cast<char*>(k2::alloc(name_len + 1))};
  if (name == nullptr) [[unlikely]] {
    return std::unexpected{k2::errno_enomem};
  }

  auto* filename{static_cast<char*>(k2::alloc(filename_len + 1))};
  if (filename == nullptr) [[unlikely]] {
    return std::unexpected{k2::errno_enomem};
  }

  ::SymbolInfo symbol_info{.name = name, .filename = filename, .lineno = 0};
  if (auto error_code{k2_resolve_symbol(addr, std::addressof(symbol_info))}; error_code != k2::errno_ok) [[unlikely]] {
    k2::free(filename);
    k2::free(name);
    return std::unexpected{error_code};
  }

  // null-terminate
  name[name_len] = '\0';
  filename[filename_len] = '\0';

  return k2::SymbolInfo{.name = std::unique_ptr<char, decltype(std::addressof(k2::free))>{name, k2::free},
                        .filename = std::unique_ptr<char, decltype(std::addressof(k2::free))>{filename, k2::free},
                        .lineno = symbol_info.lineno};
}

inline int32_t code_segment_offset(uint64_t* offset) noexcept {
  return k2_code_segment_offset(offset);
}

inline size_t backtrace(std::span<void*> buffer) noexcept {
  return k2_backtrace(buffer.data(), buffer.size());
}

inline auto canonicalize(std::string_view path) noexcept {
  char* resolved_path{};
  size_t resolved_path_len{};
  size_t resolved_path_align{};
  static constexpr auto deleter_creator{[](size_t resolved_path_len, size_t resolved_path_align) noexcept {
    return [resolved_path_len, resolved_path_align](void* ptr) noexcept { k2::free_checked(ptr, resolved_path_len, resolved_path_align); };
  }};

  using deleter_type = std::invoke_result_t<decltype(deleter_creator), size_t, size_t>;
  using unique_ptr_type = std::unique_ptr<char, deleter_type>;
  using return_type = std::expected<std::pair<unique_ptr_type, size_t>, int32_t>;

  if (auto error_code{
          k2_canonicalize(path.data(), path.size(), std::addressof(resolved_path), std::addressof(resolved_path_len), std::addressof(resolved_path_align))};
      error_code != k2::errno_ok) [[unlikely]] {
    return return_type{std::unexpected{error_code}};
  }
  return return_type{{unique_ptr_type{resolved_path, std::invoke(deleter_creator, resolved_path_len, resolved_path_align)}, resolved_path_len}};
}

inline std::expected<void, int32_t> fstat(k2::descriptor fd, struct stat* stat) noexcept {
  if (auto error_code{k2_fstat(fd, stat)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> stat(std::string_view path, struct stat* stat) noexcept {
  if (auto error_code{k2_stat(path.data(), path.size(), stat)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

inline std::expected<void, int32_t> lstat(std::string_view path, struct stat* stat) noexcept {
  if (auto error_code{k2_lstat(path.data(), path.size(), stat)}; error_code != k2::errno_ok) [[unlikely]] {
    return std::unexpected{error_code};
  }
  return {};
}

using CommandArg = CommandArg;

enum class CommandStdoutPolicy : uint8_t { NoCapture, Capture };

inline auto command(std::string_view cmd, std::span<const k2::CommandArg> args, k2::CommandStdoutPolicy policy) noexcept {
  char* output{};
  size_t output_len{};
  size_t output_align{};
  int32_t exit_code{};
  static constexpr auto deleter_creator{[](size_t output_len, size_t output_align) noexcept {
    return [output_len, output_align](void* ptr) noexcept { k2::free_checked(ptr, output_len, output_align); };
  }};

  using deleter_type = std::invoke_result_t<decltype(deleter_creator), size_t, size_t>;
  using unique_ptr_type = std::unique_ptr<std::byte, deleter_type>;
  using return_type = std::expected<std::tuple<int32_t, unique_ptr_type, size_t>, int32_t>;

  if (auto error_code{k2_command(cmd.data(), cmd.size(), args.data(), args.size(), std::addressof(exit_code),
                                 policy == k2::CommandStdoutPolicy::Capture ? std::addressof(output) : nullptr,
                                 policy == k2::CommandStdoutPolicy::Capture ? std::addressof(output_len) : nullptr,
                                 policy == k2::CommandStdoutPolicy::Capture ? std::addressof(output_align) : nullptr)};
      error_code != k2::errno_ok) [[unlikely]] {
    return return_type{std::unexpected{error_code}};
  }

  auto output_deleter{std::invoke(deleter_creator, output_len, output_align)};
  return return_type{{exit_code,
                      policy == k2::CommandStdoutPolicy::Capture ? unique_ptr_type{reinterpret_cast<std::byte*>(output), std::move(output_deleter)}
                                                                 : unique_ptr_type{nullptr, std::move(output_deleter)},
                      output_len}};
}

} // namespace k2

template<>
struct std::formatter<k2::SymbolInfo> {
  template<typename ParseContext>
  constexpr auto parse(ParseContext& ctx) const noexcept {
    return ctx.begin();
  }

  template<typename FmtContext>
  auto format(const k2::SymbolInfo& info, FmtContext& ctx) const noexcept {
    return std::format_to(ctx.out(), "{}\n\tat {}:{}", info.name.get(), info.filename.get(), info.lineno);
  }
};

inline constexpr bool operator<(const k2::TimePoint& lhs, const k2::TimePoint& rhs) noexcept {
  return lhs.time_point_ns < rhs.time_point_ns;
}
