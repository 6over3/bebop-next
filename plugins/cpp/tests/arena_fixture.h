#ifndef BEBOP_CPP_TESTS_ARENA_FIXTURE_H_
#define BEBOP_CPP_TESTS_ARENA_FIXTURE_H_

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "bebop.hpp"

class ArenaFixture {
 private:
  std::vector<std::byte> storage_;

 public:
  explicit ArenaFixture(std::size_t capacity = 64 * 1024)
      : storage_(capacity), arena(storage_) {
  }

  template <typename T>
  std::span<T> Allocate(std::size_t count) {
    auto result = arena.Allocate<T>(count);
    if (!result) {
      std::abort();
    }
    return *result;
  }

  template <typename T>
  bebop::Array<T> MakeArray(std::initializer_list<T> items) {
    auto destination = Allocate<T>(items.size());
    std::ranges::copy(items, destination.begin());
    return bebop::Array<T>(destination);
  }

  template <typename T>
  T* Make(T value = {}) {
    auto result = Allocate<T>(1);
    result.front() = std::move(value);
    return result.data();
  }

  template <typename Map>
  Map MakeMap(std::initializer_list<typename Map::value_type> items) {
    auto result = Map::Build(std::span(items.begin(), items.size()), arena);
    if (!result) {
      std::abort();
    }
    return *result;
  }

  template <typename Map>
  void SetMap(std::optional<Map>& field,
      std::initializer_list<typename Map::value_type> items) {
    field = MakeMap<Map>(items);
  }

  bebop::Arena arena;
};

template <typename Map, typename Key>
const typename Map::mapped_type& Lookup(const Map& map, const Key& key) {
  auto entry = map.find(key);
  if (entry == map.end()) {
    std::abort();
  }
  return entry->second;
}

#endif  // BEBOP_CPP_TESTS_ARENA_FIXTURE_H_
