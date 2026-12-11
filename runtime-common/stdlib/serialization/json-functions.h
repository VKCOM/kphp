// Compiler for PHP (aka KPHP)
// Copyright (c) 2020 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "common/functional/always-true.h"
#include "common/mixin/not_copyable.h"
#include "runtime-common/core/runtime-core.h"

constexpr int64_t JSON_UNESCAPED_UNICODE = 1;
constexpr int64_t JSON_FORCE_OBJECT = 16;
constexpr int64_t JSON_UNESCAPED_SLASHES = 64;
constexpr int64_t JSON_PRETTY_PRINT = 128; // TODO: add actual support to untyped
constexpr int64_t JSON_PARTIAL_OUTPUT_ON_ERROR = 512;
constexpr int64_t JSON_PRESERVE_ZERO_FRACTION = 1024;

constexpr int64_t JSON_AVAILABLE_OPTIONS = JSON_UNESCAPED_UNICODE | JSON_FORCE_OBJECT | JSON_UNESCAPED_SLASHES | JSON_PARTIAL_OUTPUT_ON_ERROR;
constexpr int64_t JSON_AVAILABLE_FLAGS_TYPED = JSON_PRETTY_PRINT | JSON_PRESERVE_ZERO_FRACTION;

struct JsonPath {
  constexpr static int MAX_DEPTH = 8;

  std::array<const char*, MAX_DEPTH> arr;
  unsigned depth = 0;

  void enter(const char* key) noexcept {
    if (depth < arr.size()) {
      arr[depth] = key;
    }
    depth++;
  }

  void leave() noexcept {
    depth--;
  }

  string to_string() const;
};

namespace impl_ {
// note: this class in runtime is used for non-typed json implementation: for json_encode() and json_decode()
// for classes, e.g. `JsonEncoder::encode(new A)`, see json-writer.h and from/to visitors
// todo somewhen, unify this JsonEncoder and JsonWriter, and support JSON_PRETTY_PRINT then
class JsonEncoder : vk::not_copyable {
public:
  JsonEncoder(int64_t options, bool simple_encode, const char* json_obj_magic_key = nullptr) noexcept;

  // todo:k2 change static_SB everywhere to string_buffer arg
  bool encode(bool b, string_buffer& sb) noexcept;
  bool encode(int64_t i, string_buffer& sb) noexcept;
  bool encode(const string& s, string_buffer& sb) noexcept;
  bool encode(double d, string_buffer& sb) noexcept;
  bool encode(const mixed& v, string_buffer& sb) noexcept;

  template<class T>
  bool encode(const array<T>& arr, string_buffer& sb) noexcept;

  template<class T>
  bool encode(const Optional<T>& opt, string_buffer& sb) noexcept;

private:
  bool encode_null(string_buffer& sb) const noexcept;

  JsonPath json_path_;
  const int64_t options_{0};
  const bool simple_encode_{false};
  const char* json_obj_magic_key_{nullptr};
};

template<class T>
bool JsonEncoder::encode(const array<T>& arr, string_buffer& sb) noexcept {
  bool is_vector = arr.is_vector();
  const bool force_object = static_cast<bool>(JSON_FORCE_OBJECT & options_);
  if (!force_object && !is_vector && arr.is_pseudo_vector()) {
    if (arr.get_next_key() == arr.count()) {
      is_vector = true;
    } else {
      php_warning("%s: Corner case in json conversion, [] could be easy transformed to {}", json_path_.to_string().c_str());
    }
  }
  is_vector &= !force_object;

  sb << "{["[is_vector];

  if (is_vector) {
    int i = 0;
    json_path_.enter(nullptr); // similar key for all entries
    for (auto p : arr) {
      if (i != 0) {
        sb << ',';
      }
      if (!encode(p.get_value(), sb)) {
        if (!(options_ & JSON_PARTIAL_OUTPUT_ON_ERROR)) {
          return false;
        }
      }
      i++;
    }
    json_path_.leave();
  } else {
    bool is_first = true;
    for (auto p : arr) {
      if (!is_first) {
        sb << ',';
      }
      is_first = false;
      const char* next_key = nullptr;
      const auto key = p.get_key();
      if (array<T>::is_int_key(key)) {
        auto int_key = key.to_int();
        next_key = nullptr;
        sb << '"' << int_key << '"';
      } else {
        const string& str_key = key.as_string();
        // skip service key intended only for distinguish empty json object with empty json array
        if (json_obj_magic_key_ && !strcmp(json_obj_magic_key_, str_key.c_str())) {
          continue;
        }
        next_key = str_key.c_str();
        if (!encode(str_key, sb)) {
          if (!(options_ & JSON_PARTIAL_OUTPUT_ON_ERROR)) {
            return false;
          }
        }
      }
      sb << ':';
      json_path_.enter(next_key);
      if (!encode(p.get_value(), sb)) {
        if (!(options_ & JSON_PARTIAL_OUTPUT_ON_ERROR)) {
          return false;
        }
      }
      json_path_.leave();
    }
  }

  sb << "}]"[is_vector];
  return true;
}

template<class T>
bool JsonEncoder::encode(const Optional<T>& opt, string_buffer& sb) noexcept {
  switch (opt.value_state()) {
  case OptionalState::has_value:
    return encode(opt.val(), sb);
  case OptionalState::false_value:
    return encode(false, sb);
  case OptionalState::null_value:
    return encode_null(sb);
  }
  __builtin_unreachable();
}

void json_skip_blanks(const char* s, size_t& i) noexcept;
// `i` points to the opening quote; returns {the index of the closing quote, the size of the unescaped string}
std::optional<std::pair<int, int>> json_scan_string(std::string_view s, size_t i) noexcept;
// `end` is the index of the closing quote, `value` must be created with the size of the unescaped string
bool json_unescape_string(std::string_view s, size_t& i, int end, string& value) noexcept;
// null, booleans and numbers
bool json_decode_scalar(std::string_view s, size_t& i, mixed& v) noexcept;

template<typename predicate>
bool json_is_enough_memory_for_insertion(std::optional<size_t> memory_needed, predicate& check_is_enough_memory_for) noexcept {
  return memory_needed.has_value() && (*memory_needed == 0 || check_is_enough_memory_for(*memory_needed));
}

// TODO: recursion depth handling
template<typename predicate>
bool do_json_decode(std::string_view s, size_t& i, mixed& v, std::string_view json_obj_magic_key, predicate& check_is_enough_memory_for) noexcept {
  if (!v.is_null()) {
    v.destroy();
  }

  json_skip_blanks(s.data(), i);
  switch (s[i]) {
  case '"': {
    const auto string_bounds{json_scan_string(s, i)};
    if (!string_bounds) {
      return false;
    }
    const auto [end, len]{*string_bounds};
    if constexpr (!vk::is_always_true_v<predicate>) {
      if (unlikely(!string::is_enough_memory_to_create(len, check_is_enough_memory_for))) {
        return false;
      }
    }

    string value(len, false);
    if (!json_unescape_string(s, i, end, value)) {
      return false;
    }

    new (&v) mixed(value);
    return true;
  }
  case '[': {
    array<mixed> res;
    i++;
    json_skip_blanks(s.data(), i);
    if (s[i] != ']') {
      do {
        mixed value;
        if (!do_json_decode(s, i, value, json_obj_magic_key, check_is_enough_memory_for)) {
          return false;
        }
        if constexpr (!vk::is_always_true_v<predicate>) {
          if (unlikely(!json_is_enough_memory_for_insertion(res.memory_needed_for_push_back(), check_is_enough_memory_for))) {
            return false;
          }
        }
        res.push_back(value);
        json_skip_blanks(s.data(), i);
      } while (s[i++] == ',');

      if (s[i - 1] != ']') {
        return false;
      }
    } else {
      i++;
    }

    new (&v) mixed(res);
    return true;
  }
  case '{': {
    array<mixed> res;
    i++;
    json_skip_blanks(s.data(), i);
    if (s[i] != '}') {
      do {
        mixed key;
        if (!do_json_decode(s, i, key, json_obj_magic_key, check_is_enough_memory_for) || !key.is_string()) {
          return false;
        }
        json_skip_blanks(s.data(), i);
        if (s[i++] != ':') {
          return false;
        }

        if constexpr (!vk::is_always_true_v<predicate>) {
          if (unlikely(!json_is_enough_memory_for_insertion(res.memory_needed_for_insert(key.as_string()), check_is_enough_memory_for))) {
            return false;
          }
        }
        if (!do_json_decode(s, i, res[key], json_obj_magic_key, check_is_enough_memory_for)) {
          return false;
        }
        json_skip_blanks(s.data(), i);
      } while (s[i++] == ',');

      if (s[i - 1] != '}') {
        return false;
      }
    } else {
      i++;
    }

    // it's impossible to distinguish whether empty php array was an json array or json object;
    // to overcome it we add dummy key to php array that make array::is_vector() returning false, so we have difference
    if (!json_obj_magic_key.empty() && res.empty()) {
      if constexpr (!vk::is_always_true_v<predicate>) {
        if (unlikely(!string::is_enough_memory_to_create(json_obj_magic_key.size(), check_is_enough_memory_for))) {
          return false;
        }
      }

      const string magic_key{json_obj_magic_key.data(), static_cast<string::size_type>(json_obj_magic_key.size())};
      if constexpr (!vk::is_always_true_v<predicate>) {
        if (unlikely(!json_is_enough_memory_for_insertion(res.memory_needed_for_insert(magic_key), check_is_enough_memory_for))) {
          return false;
        }
      }
      res[magic_key] = true;
    }

    new (&v) mixed(res);
    return true;
  }
  default:
    return json_decode_scalar(s, i, v);
  }
}

} // namespace impl_

template<class T>
Optional<string> f$json_encode(const T& v, int64_t options = 0, bool simple_encode = false) noexcept {
  const bool has_unsupported_option = static_cast<bool>(options & ~JSON_AVAILABLE_OPTIONS);
  if (unlikely(has_unsupported_option)) {
    php_warning("Wrong parameter options = %" PRIi64 " in function json_encode", options);
    return false;
  }
  string_buffer sb;
  if (unlikely(!impl_::JsonEncoder(options, simple_encode).encode(v, sb))) {
    return false;
  }
  return sb.c_str();
}

template<class T>
inline Optional<string> f$vk_json_encode(const T& v) noexcept {
  return f$json_encode(v, 0, true);
}

template<typename predicate>
std::optional<mixed> json_decode(std::string_view v, std::string_view json_obj_magic_key, predicate&& check_is_enough_memory_for) noexcept {
  mixed result{};
  size_t i{};
  if (impl_::do_json_decode(v, i, result, json_obj_magic_key, check_is_enough_memory_for)) {
    impl_::json_skip_blanks(v.data(), i);
    if (i == v.size()) {
      return result;
    }
  }

  return {};
}

std::optional<mixed> json_decode(std::string_view v, std::string_view json_obj_magic_key = {}) noexcept;

mixed f$json_decode(const string& v, bool assoc = false) noexcept;
