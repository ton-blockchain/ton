#pragma once

#include <cstdint>
#include <functional>

#include "td/utils/SipHash.h"
#include "td/utils/common.h"

#if TD_HAVE_ABSL
#include <absl/hash/hash.h>
#endif

#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace td {

template <class T>
struct TableHash;

namespace detail {
template <class T>
uint64 sip_hash_words(const T &words) {
  return sip_hash13(Slice(reinterpret_cast<const char *>(&words), sizeof(words)));
}

struct TableHashState {
  uint64 hash{};

  template <class T>
  static uint64 field_word(const T &value) {
    if constexpr ((std::is_integral_v<T> || std::is_enum_v<T>) && sizeof(T) <= sizeof(uint64)) {
      return static_cast<uint64>(value);
    } else {
      return TableHash<T>{}(value);
    }
  }

  template <class... Ts>
  static TableHashState combine(TableHashState state, const Ts &...fields) {
    const uint64 words[] = {state.hash, field_word(fields)...};
    return {sip_hash_words(words)};
  }
};
}  // namespace detail

// Hash keys used by the in-memory tables with the per-process SipHash key.
template <class T>
struct TableHash {
  std::size_t operator()(const T &key) const {
    if constexpr (std::is_integral_v<T> || std::is_enum_v<T>) {
      static_assert(std::has_unique_object_representations_v<T>);
      return static_cast<std::size_t>(detail::sip_hash_words(key));
    } else if constexpr (std::is_pointer_v<T>) {
      return static_cast<std::size_t>(detail::sip_hash_words(reinterpret_cast<std::uintptr_t>(key)));
    } else if constexpr (std::is_same_v<T, string> || std::is_same_v<T, std::string_view> || std::is_same_v<T, Slice> ||
                         std::is_same_v<T, CSlice>) {
      return static_cast<std::size_t>(sip_hash13(key.empty() ? Slice() : Slice(key.data(), key.size())));
    } else if constexpr (requires { table_hash_bytes(key); }) {
      return static_cast<std::size_t>(sip_hash13(table_hash_bytes(key)));
    } else {
      // Retain an unknown key's native customization and its equality semantics.
#if TD_HAVE_ABSL
      return static_cast<std::size_t>(detail::sip_hash_words(absl::Hash<T>{}(key)));
#else
      if constexpr (requires { std::hash<T>{}(key); }) {
        return static_cast<std::size_t>(detail::sip_hash_words(std::hash<T>{}(key)));
      } else {
        return static_cast<std::size_t>(AbslHashValue(detail::TableHashState{}, key).hash);
      }
#endif
    }
  }
};

namespace detail {
template <class Tuple>
struct TableTupleHash {
  std::size_t operator()(const Tuple &key) const {
    return std::apply(
        [](const auto &...fields) { return static_cast<std::size_t>(TableHashState::combine({}, fields...).hash); },
        key);
  }
};
}  // namespace detail

template <class A, class B>
struct TableHash<std::pair<A, B>> : detail::TableTupleHash<std::pair<A, B>> {};

template <class... Ts>
struct TableHash<std::tuple<Ts...>> : detail::TableTupleHash<std::tuple<Ts...>> {};

template <class EqT, class KeyT>
bool is_hash_table_key_empty(const KeyT &key) {
  return EqT()(key, KeyT());
}

inline uint32 randomize_hash(uint32 h) {
  h ^= h >> 16;
  h *= 0x85ebca6b;
  h ^= h >> 13;
  h *= 0xc2b2ae35;
  h ^= h >> 16;
  return h;
}

template <class Type>
struct Hash {
  uint32 operator()(const Type &value) const {
    return static_cast<uint32>(TableHash<Type>{}(value));
  }
};

template <class Type>
struct Hash<Type *> {
  uint32 operator()(Type *pointer) const {
    return Hash<uint64>()(reinterpret_cast<std::uintptr_t>(pointer));
  }
};

inline uint32 combine_hashes(uint32 first_hash, uint32 second_hash) {
  return first_hash * 2023654985u + second_hash;
}

}  // namespace td
