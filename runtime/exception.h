// Compiler for PHP (aka KPHP)
// Copyright (c) 2020 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>

#include "common/algorithms/hashes.h"
#include "runtime-common/core/class-instance/refcountable-php-classes.h"
#include "runtime-common/core/runtime-core.h"
#include "runtime-common/stdlib/visitors/array-visitors.h"
#include "runtime-common/stdlib/visitors/dummy-visitor-methods.h"
#include "runtime-common/stdlib/visitors/memory-visitors.h"
#include "runtime/instance-copy-processor.h"

array<array<string>> f$debug_backtrace();

struct C$Throwable : public refcountable_polymorphic_php_classes_virt<> {
  virtual const char* get_class() const noexcept {
    return "Throwable";
  }

  virtual int32_t get_hash() const noexcept {
    std::string_view name_view{get_class()};
    return static_cast<int32_t>(vk::murmur_hash<uint32_t>(name_view.data(), name_view.size()));
  }

  // keep Throwable concrete for the class_instance null-access fallback
  virtual C$Throwable* virtual_builtin_clone() const noexcept {
    return new C$Throwable{*this};
  }

  virtual size_t virtual_builtin_sizeof() const noexcept {
    return sizeof(*this);
  }

  template<class Visitor, bool process_raw_trace = true>
  void generic_accept(Visitor&& visitor) noexcept {
    visitor("message", $message);
    visitor("code", $code);
    visitor("file", $file);
    visitor("line", $line);
    visitor("__trace", trace);
    if constexpr (process_raw_trace) {
      visitor("__raw_trace", raw_trace);
    }
  }

  virtual void accept(CommonMemoryEstimateVisitor& visitor) noexcept {
    generic_accept(visitor);
  }

  virtual void accept(InstanceDeepCopyVisitor& visitor) noexcept {
    generic_accept(visitor);
  }

  virtual void accept(InstanceDeepDestroyVisitor& visitor) noexcept {
    generic_accept(visitor);
  }

  virtual void accept(InstanceReferencesCountingVisitor& visitor) noexcept {
    generic_accept(visitor);
  }

  virtual void accept(ToArrayVisitor& visitor) noexcept {
    generic_accept<decltype(visitor), false>(visitor); // don't process raw_trace because `mixed` can't store `void *` (to_array_debug returns array<mixed>)
  }

  C$Throwable() __attribute__((always_inline)) = default;
  ~C$Throwable() __attribute__((always_inline)) = default;

  string $message;
  int64_t $code = 0;
  string $file;
  int64_t $line = 0;
  array<void*> raw_trace;
  array<array<string>> trace;
};

struct C$Exception : public C$Throwable {
  virtual ~C$Exception() = default;

  C$Exception* virtual_builtin_clone() const noexcept override {
    return new C$Exception{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "Exception";
  }
};

struct C$Error : public C$Throwable {
  virtual ~C$Error() = default;

  C$Error* virtual_builtin_clone() const noexcept override {
    return new C$Error{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "Error";
  }
};

using Throwable = class_instance<C$Throwable>;
using Exception = class_instance<C$Exception>;
using Error = class_instance<C$Error>;

extern Throwable CurException;

#define THROW_EXCEPTION(e)                                                                                                                                     \
  {                                                                                                                                                            \
    Throwable x_tmp___ = e;                                                                                                                                    \
    php_assert(CurException.is_null());                                                                                                                        \
    CurException = std::move(x_tmp___);                                                                                                                        \
  }

#define CHECK_EXCEPTION(action)                                                                                                                                \
  if (!CurException.is_null()) {                                                                                                                               \
    action;                                                                                                                                                    \
  }

#ifdef __clang__
#define TRY_CALL_RET_(x) x
#else
#define TRY_CALL_RET_(x) std::move(x)
#endif

#define TRY_CALL_(CallT, call, action)                                                                                                                         \
  ({                                                                                                                                                           \
    CallT x_tmp___ = (call);                                                                                                                                   \
    CHECK_EXCEPTION(action);                                                                                                                                   \
    TRY_CALL_RET_(x_tmp___);                                                                                                                                   \
  })

#define TRY_CALL_VOID_(call, action)                                                                                                                           \
  ({                                                                                                                                                           \
    (call);                                                                                                                                                    \
    CHECK_EXCEPTION(action);                                                                                                                                   \
    void();                                                                                                                                                    \
  })

#define TRY_CALL(CallT, ResT, call) TRY_CALL_(CallT, call, return (ResT()))
#define TRY_CALL_VOID(ResT, call) TRY_CALL_VOID_(call, return (ResT()))

#define TRY_CALL_EXIT(CallT, message, call) TRY_CALL_(CallT, call, php_critical_error(message))
#define TRY_CALL_VOID_EXIT(message, call) TRY_CALL_VOID_(call, php_critical_error(message))

string exception_trace_as_string(const Throwable& e);
void exception_initialize(const Throwable& e, const string& message, int64_t code);

Exception f$Exception$$__construct(const Exception& v$this, const string& message = string(), int64_t code = 0);
Error f$Error$$__construct(const Error& v$this, const string& message = string(), int64_t code = 0);

template<typename T>
T f$_exception_set_location(const T& e, const string& file, int64_t line) {
  e->$file = file;
  e->$line = line;
  return e;
}

Exception new_Exception(const string& file, int64_t line, const string& message = string(), int64_t code = 0);

Exception f$err(const string& file, int64_t line, const string& code, const string& desc = string());

template<typename T>
inline class_instance<T> make_throwable(const string& file, int64_t line, int64_t code, const string& desc) noexcept {
  static_assert(std::is_base_of_v<C$Throwable, T>, "Template argument must be a subtype of C$Throwable");

  auto ci = make_instance<T>();

  auto* ins_ptr = ci.get();
  ins_ptr->$file = file;
  ins_ptr->$line = line;
  ins_ptr->$code = code;
  ins_ptr->$message = desc;

  return ci;
}

string f$Exception$$getMessage(const Exception& e);
string f$Error$$getMessage(const Error& e);

int64_t f$Exception$$getCode(const Exception& e);
int64_t f$Error$$getCode(const Error& e);

string f$Exception$$getFile(const Exception& e);
string f$Error$$getFile(const Error& e);

int64_t f$Exception$$getLine(const Exception& e);
int64_t f$Error$$getLine(const Error& e);

array<array<string>> f$Exception$$getTrace(const Exception& e);
array<array<string>> f$Error$$getTrace(const Error& e);

string f$Exception$$getTraceAsString(const Exception& e);
string f$Error$$getTraceAsString(const Error& e);

void free_exception_lib();

struct C$ArithmeticError : public C$Error {
  C$ArithmeticError* virtual_builtin_clone() const noexcept override {
    return new C$ArithmeticError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "ArithmeticError";
  }
};

struct C$DivisionByZeroError : public C$ArithmeticError {
  C$DivisionByZeroError* virtual_builtin_clone() const noexcept override {
    return new C$DivisionByZeroError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "DivisionByZeroError";
  }
};

struct C$AssertionError : public C$Error {
  C$AssertionError* virtual_builtin_clone() const noexcept override {
    return new C$AssertionError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "AssertionError";
  }
};

struct C$CompileError : public C$Error {
  C$CompileError* virtual_builtin_clone() const noexcept override {
    return new C$CompileError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "CompileError";
  }
};

struct C$ParseError : public C$CompileError {
  C$ParseError* virtual_builtin_clone() const noexcept override {
    return new C$ParseError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "ParseError";
  }
};

struct C$TypeError : public C$Error {
  C$TypeError* virtual_builtin_clone() const noexcept override {
    return new C$TypeError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "TypeError";
  }
};

struct C$ArgumentCountError : public C$TypeError {
  C$ArgumentCountError* virtual_builtin_clone() const noexcept override {
    return new C$ArgumentCountError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "ArgumentCountError";
  }
};

struct C$ValueError : public C$Error {
  C$ValueError* virtual_builtin_clone() const noexcept override {
    return new C$ValueError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "ValueError";
  }
};

struct C$UnhandledMatchError : public C$Error {
  C$UnhandledMatchError* virtual_builtin_clone() const noexcept override {
    return new C$UnhandledMatchError{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "UnhandledMatchError";
  }
};

struct C$LogicException : public C$Exception {
  C$LogicException* virtual_builtin_clone() const noexcept override {
    return new C$LogicException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "LogicException";
  }
};

struct C$BadFunctionCallException : public C$LogicException {
  C$BadFunctionCallException* virtual_builtin_clone() const noexcept override {
    return new C$BadFunctionCallException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "BadFunctionCallException";
  }
};

struct C$BadMethodCallException : public C$BadFunctionCallException {
  C$BadMethodCallException* virtual_builtin_clone() const noexcept override {
    return new C$BadMethodCallException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "BadMethodCallException";
  }
};

struct C$DomainException : public C$LogicException {
  C$DomainException* virtual_builtin_clone() const noexcept override {
    return new C$DomainException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "DomainException";
  }
};

struct C$InvalidArgumentException : public C$LogicException {
  C$InvalidArgumentException* virtual_builtin_clone() const noexcept override {
    return new C$InvalidArgumentException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "InvalidArgumentException";
  }
};

struct C$LengthException : public C$LogicException {
  C$LengthException* virtual_builtin_clone() const noexcept override {
    return new C$LengthException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "LengthException";
  }
};

struct C$OutOfRangeException : public C$LogicException {
  C$OutOfRangeException* virtual_builtin_clone() const noexcept override {
    return new C$OutOfRangeException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "OutOfRangeException";
  }
};

struct C$RuntimeException : public C$Exception {
  C$RuntimeException* virtual_builtin_clone() const noexcept override {
    return new C$RuntimeException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "RuntimeException";
  }
};

struct C$OutOfBoundsException : public C$RuntimeException {
  C$OutOfBoundsException* virtual_builtin_clone() const noexcept override {
    return new C$OutOfBoundsException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "OutOfBoundsException";
  }
};

struct C$OverflowException : public C$RuntimeException {
  C$OverflowException* virtual_builtin_clone() const noexcept override {
    return new C$OverflowException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "OverflowException";
  }
};

struct C$RangeException : public C$RuntimeException {
  C$RangeException* virtual_builtin_clone() const noexcept override {
    return new C$RangeException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "RangeException";
  }
};

struct C$UnderflowException : public C$RuntimeException {
  C$UnderflowException* virtual_builtin_clone() const noexcept override {
    return new C$UnderflowException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "UnderflowException";
  }
};

struct C$UnexpectedValueException : public C$RuntimeException {
  C$UnexpectedValueException* virtual_builtin_clone() const noexcept override {
    return new C$UnexpectedValueException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "UnexpectedValueException";
  }
};

struct C$Random$RandomException : public C$Exception {
  C$Random$RandomException* virtual_builtin_clone() const noexcept override {
    return new C$Random$RandomException{*this};
  }

  size_t virtual_builtin_sizeof() const noexcept override {
    return sizeof(*this);
  }

  const char* get_class() const noexcept override {
    return "Random\\RandomException";
  }
};
