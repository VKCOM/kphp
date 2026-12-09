// Compiler for PHP (aka KPHP)
// Copyright (c) 2020 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#include "runtime-common/stdlib/serialization/serialize-functions.h"

#include "runtime-common/core/runtime-core.h"

void impl_::PhpSerializer::serialize(bool b) noexcept {
  auto& static_SB{RuntimeContext::get().static_SB};
  static_SB.reserve(4);
  static_SB.append_char('b');
  static_SB.append_char(':');
  static_SB.append_char(static_cast<char>(b + '0'));
  static_SB.append_char(';');
}

void impl_::PhpSerializer::serialize(int64_t i) noexcept {
  auto& static_SB{RuntimeContext::get().static_SB};
  static_SB.reserve(24);
  static_SB.append_char('i');
  static_SB.append_char(':');
  static_SB << i;
  static_SB.append_char(';');
}

void impl_::PhpSerializer::serialize(double d) noexcept {
  auto& static_SB{RuntimeContext::get().static_SB};
  static_SB.append("d:", 2);
  static_SB << d << ';';
}

void impl_::PhpSerializer::serialize(const string& s) noexcept {
  auto& static_SB{RuntimeContext::get().static_SB};
  string::size_type len = s.size();
  static_SB.reserve(25 + len);
  static_SB.append_char('s');
  static_SB.append_char(':');
  static_SB << len;
  static_SB.append_char(':');
  static_SB.append_char('"');
  static_SB.append_unsafe(s.c_str(), len);
  static_SB.append_char('"');
  static_SB.append_char(';');
}

void impl_::PhpSerializer::serialize_null() noexcept {
  auto& static_SB{RuntimeContext::get().static_SB};
  static_SB.reserve(2);
  static_SB.append_char('N');
  static_SB.append_char(';');
}

void impl_::PhpSerializer::serialize(const mixed& v) noexcept {
  switch (v.get_type()) {
  case mixed::type::NUL:
    return serialize_null();
  case mixed::type::BOOLEAN:
    return serialize(v.as_bool());
  case mixed::type::INTEGER:
    return serialize(v.as_int());
  case mixed::type::FLOAT:
    return serialize(v.as_double());
  case mixed::type::STRING:
    return serialize(v.as_string());
  case mixed::type::ARRAY:
    return serialize(v.as_array());
  case mixed::type::OBJECT:
    php_warning("Cannot serialize object of type %s", v.get_type_or_class_name());
    return;
  default:
    __builtin_unreachable();
  }
}

mixed unserialize_raw(const char* v, int32_t v_len) noexcept {
  return unserialize_raw(v, v_len, [](size_t /*bytes*/) noexcept { return true; });
}

mixed f$unserialize(const string& v) noexcept {
  return unserialize_raw(v.c_str(), v.size());
}
