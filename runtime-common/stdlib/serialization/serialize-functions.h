// Compiler for PHP (aka KPHP)
// Copyright (c) 2020 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <utility>

#include "common/functional/always-true.h"
#include "common/mixin/not_copyable.h"
#include "runtime-common/core/runtime-core.h"

namespace impl_ {

class PhpSerializer : vk::not_copyable {
public:
  static void serialize(bool b) noexcept;
  static void serialize(int64_t i) noexcept;
  static void serialize(double d) noexcept;
  static void serialize(const string& s) noexcept;
  static void serialize(const mixed& v) noexcept;

  template<class T>
  static void serialize(const array<T>& arr) noexcept;

  template<class T>
  static void serialize(const Optional<T>& opt) noexcept;

private:
  static void serialize_null() noexcept;
};

template<class T>
void PhpSerializer::serialize(const array<T>& arr) noexcept {
  auto& static_SB{RuntimeContext::get().static_SB};
  static_SB.append("a:", 2);
  static_SB << arr.count();
  static_SB.append(":{", 2);
  for (auto p : arr) {
    auto key = p.get_key();
    if (array<T>::is_int_key(key)) {
      serialize(key.to_int());
    } else {
      serialize(key.to_string());
    }
    serialize(p.get_value());
  }
  static_SB << '}';
}

template<class T>
void PhpSerializer::serialize(const Optional<T>& opt) noexcept {
  switch (opt.value_state()) {
  case OptionalState::has_value:
    return serialize(opt.val());
  case OptionalState::false_value:
    return serialize(false);
  case OptionalState::null_value:
    return serialize_null();
  }
}

// Inserting a key that doesn't fit a vector converts the array into a map, then keeps growing.
// Do the conversion up front for the declared length instead,
// so that inserting at most `declared_len` keys never reallocates.
template<typename predicate, typename key_type>
bool convert_to_map_if_required(array<mixed>& res, const key_type& key, int64_t declared_len, predicate& check_is_enough_memory_for) noexcept {
  if (!res.is_vector() || res.is_vector_compatible_key(key)) {
    return true;
  }

  if constexpr (!vk::is_always_true_v<predicate>) {
    if (unlikely(!check_is_enough_memory_for(array<mixed>::estimate_size(declared_len, false)))) {
      return false;
    }
  }

  array<mixed> map{array_size{declared_len, false}};
  for (int64_t i{0}; i < res.count(); ++i) {
    map.set_value(i, std::move(res[i]));
  }

  res = std::move(map);

  return true;
}

// TODO: recursion depth handling
template<typename predicate>
int do_unserialize(const char* s, int s_len, mixed& out_var_value, predicate& check_is_enough_memory_for) noexcept {
  if (!out_var_value.is_null()) {
    out_var_value = mixed{};
  }

  switch (s[0]) {
  case 'N':
    if (s[1] == ';') {
      return 2;
    }

    break;
  case 'b':
    if (s[1] == ':' && (static_cast<unsigned int>(s[2] - '0') < 2u) && s[3] == ';') {
      out_var_value = static_cast<bool>(s[2] - '0');
      return 4;
    }

    break;
  case 'd':
    if (s[1] == ':') {
      s += 2;
      char* end_ptr = nullptr;
      double floatval = strtod(s, &end_ptr);
      if (*end_ptr == ';' && end_ptr > s) {
        out_var_value = floatval;
        return static_cast<int>(end_ptr - s + 3);
      }
    }

    break;
  case 'i':
    if (s[1] == ':') {
      s += 2;
      int j = 0;
      while (s[j]) {
        if (s[j] == ';') {
          int64_t intval = 0;
          if (php_try_to_int(s, j, &intval)) {
            s += j + 1;
            out_var_value = intval;
            return j + 3;
          }

          int k = 0;
          if (s[k] == '-' || s[k] == '+') {
            k++;
          }

          while ('0' <= s[k] && s[k] <= '9') {
            k++;
          }

          if (k == j) {
            if constexpr (!vk::is_always_true_v<predicate>) {
              if (unlikely(static_cast<size_t>(j) >= string::max_size() || !check_is_enough_memory_for(string::estimate_memory_usage(j)))) {
                return 0;
              }
            }

            out_var_value = mixed(s, j);

            return j + 3;
          }

          return 0;
        }

        j++;
      }
    }

    break;
  case 's':
    if (s[1] == ':') {
      s += 2;
      uint32_t j = 0;
      uint32_t len = 0;
      while ('0' <= s[j] && s[j] <= '9') {
        if (len > string::max_size() / 10) {
          return 0;
        }

        len = len * 10 + s[j++] - '0';
      }

      if (j > 0 && s[j] == ':' && s[j + 1] == '"' && len < string::max_size() && j + 2 + len < s_len) {
        s += j + 2;

        if (s[len] == '"' && s[len + 1] == ';') {
          if constexpr (!vk::is_always_true_v<predicate>) {
            if (unlikely(!check_is_enough_memory_for(string::estimate_memory_usage(len)))) {
              return 0;
            }
          }

          out_var_value = mixed(s, len);

          return len + 6 + j;
        }
      }
    }

    break;
  case 'a':
    if (s[1] == ':') {
      const char* s_begin = s;
      s += 2;
      int j = 0;
      int len = 0;
      while ('0' <= s[j] && s[j] <= '9') {
        if (len > array<mixed>::max_size()) {
          return 0;
        }

        len = len * 10 + s[j++] - '0';
      }

      if (j > 0 && len >= 0 && len <= array<mixed>::max_size() && s[j] == ':' && s[j + 1] == '{') {
        s += j + 2;
        s_len -= j + 4;

        array_size size(len, false);
        if (s[0] == 'i') { // try to cheat
          size = array_size(len, s[1] == ':' && s[2] == '0' && s[3] == ';');
        }

        if constexpr (!vk::is_always_true_v<predicate>) {
          if (unlikely(!check_is_enough_memory_for(array<mixed>::estimate_size(size.size, size.is_vector)))) {
            return 0;
          }
        }

        array<mixed> res(size);
        const int declared_len{len};
        while (len-- > 0) {
          if (s[0] == 'i' && s[1] == ':') {
            s += 2;
            int k = 0;
            while (s[k]) {
              if (s[k] == ';') {
                int64_t intval = 0;
                if (php_try_to_int(s, k, &intval)) {
                  s += k + 1;
                  s_len -= k + 3;

                  if (!convert_to_map_if_required(res, intval, declared_len, check_is_enough_memory_for)) {
                    return 0;
                  }

                  int length = do_unserialize(s, s_len, res[intval], check_is_enough_memory_for);
                  if (!length) {
                    return 0;
                  }

                  s += length;
                  s_len -= length;

                  break;
                }

                int q = 0;
                if (s[q] == '-' || s[q] == '+') {
                  q++;
                }

                while ('0' <= s[q] && s[q] <= '9') {
                  q++;
                }

                if (q == k) {
                  if constexpr (!vk::is_always_true_v<predicate>) {
                    if (unlikely(static_cast<size_t>(k) >= string::max_size() || !check_is_enough_memory_for(string::estimate_memory_usage(k)))) {
                      return 0;
                    }
                  }

                  string key(s, k);
                  s += k + 1;
                  s_len -= k + 3;
                  if (!convert_to_map_if_required(res, key, declared_len, check_is_enough_memory_for)) {
                    return 0;
                  }

                  int length = do_unserialize(s, s_len, res[key], check_is_enough_memory_for);
                  if (!length) {
                    return 0;
                  }

                  s += length;
                  s_len -= length;

                  break;
                }

                return 0;
              }

              k++;
            }
          } else if (s[0] == 's' && s[1] == ':') {
            s += 2;
            uint32_t k = 0;
            uint32_t str_len = 0;
            while ('0' <= s[k] && s[k] <= '9') {
              if (str_len > string::max_size() / 10) {
                return 0;
              }

              str_len = str_len * 10 + s[k++] - '0';
            }

            if (k > 0 && s[k] == ':' && s[k + 1] == '"' && str_len < string::max_size() && k + 2 + str_len < s_len) {
              s += k + 2;

              if (s[str_len] == '"' && s[str_len + 1] == ';') {
                if constexpr (!vk::is_always_true_v<predicate>) {
                  if (unlikely(!check_is_enough_memory_for(string::estimate_memory_usage(str_len)))) {
                    return 0;
                  }
                }

                string key(s, str_len);
                s += str_len + 2;
                s_len -= str_len + 6 + k;
                if (!convert_to_map_if_required(res, key, declared_len, check_is_enough_memory_for)) {
                  return 0;
                }

                int length = do_unserialize(s, s_len, res[key], check_is_enough_memory_for);
                if (!length) {
                  return 0;
                }

                s += length;
                s_len -= length;
              }
            } else {
              return 0;
            }
          } else {
            return 0;
          }
        }

        if (s[0] == '}') {
          out_var_value = std::move(res);
          return static_cast<int>(s - s_begin + 1);
        }
      }
    }

    break;
  }

  return 0;
}

} // namespace impl_

template<class T>
string f$serialize(const T& v) noexcept {
  auto& static_SB{RuntimeContext::get().static_SB};
  static_SB.clean();
  impl_::PhpSerializer::serialize(v);
  return static_SB.str();
}

mixed f$unserialize(const string& v) noexcept;

mixed unserialize_raw(const char* v, int32_t v_len) noexcept;

template<typename predicate>
mixed unserialize_raw(const char* v, int32_t v_len, predicate&& check_is_enough_memory_for) noexcept {
  mixed result;

  if (impl_::do_unserialize(v, v_len, result, check_is_enough_memory_for) == v_len) {
    return result;
  }

  return false;
}
