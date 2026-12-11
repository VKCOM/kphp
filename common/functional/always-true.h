// Compiler for PHP (aka KPHP)
// Copyright (c) 2026 LLC «V Kontakte»
// Distributed under the GPL v3 License, see LICENSE.notice.txt

#pragma once

#include <type_traits>

namespace vk {

// A callback that returns true for any arguments.
// Being a distinct type, it lets generic code skip the calls to a callback at compile time with `if constexpr (!is_always_true_v<callback>)`.
struct always_true {
  template<class... Args>
  constexpr bool operator()(Args&&... /*args*/) const noexcept {
    return true;
  }
};

template<class callback>
inline constexpr bool is_always_true_v = std::is_same_v<std::remove_cv_t<std::remove_reference_t<callback>>, always_true>;

} // namespace vk
