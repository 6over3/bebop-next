#include <array>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <ranges>
#include <source_location>
#include <string>
#include <vector>

#include "bebop.hpp"

namespace {

std::size_t allocations = 0;

void Check(bool condition,
    std::source_location location = std::source_location::current()) {
  if (!condition) {
    std::fprintf(
        stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
  }
}

template <typename Body>
void WithoutAllocations(Body&& body) {
  const auto before = allocations;
  body();
  Check(allocations == before);
}

void CheckScalars() {
  for (std::size_t offset = 0; offset < 16; ++offset) {
    std::array<std::byte, 96> storage{};
    bebop::Writer writer{std::span(storage).subspan(offset)};
    Check(writer.Write(std::uint32_t{3}).has_value());
    Check(writer.Write(std::uint32_t{1}).has_value());
    Check(writer.Write(std::uint32_t{0xffffffff}).has_value());
    Check(writer.Write(std::uint32_t{42}).has_value());
    const auto bytes = writer.written();
    WithoutAllocations([&] {
      auto view = bebop::ParseView<std::vector<std::uint32_t>>(bytes);
      Check(view.has_value());
      Check(view->size() == 3 && !view->empty());
      Check(view->encoded().data() == bytes.data());
      Check(view->At(0) == 1u && view->At(1) == 0xffffffffu &&
            view->At(2) == 42u);
      Check(!view->At(3));
      std::uint64_t sum = 0;
      for (auto value : *view) {
        sum += value;
      }
      Check(sum == 0x10000002aULL);
    });
    for (std::size_t length = 0; length < bytes.size(); ++length) {
      Check(!bebop::ParseView<std::vector<std::uint32_t>>(bytes.first(length)));
    }
  }
  static_assert(std::ranges::input_range<bebop::ArrayView<std::uint32_t>>);
}

template <typename T>
void EncodeValue(bebop::Writer& writer, const T& value) {
  bebop::internal::Traversal context;
  Check(bebop::Codec<T>::Encode(writer, value, context).has_value());
}

void CheckStrings() {
  const std::vector<std::string> values{
      "first", std::string("a\0b\xff", 4), ""};
  std::array<std::byte, 128> storage;
  bebop::Writer writer(storage);
  EncodeValue(writer, values);
  WithoutAllocations([&] {
    auto view = bebop::ParseView<std::vector<std::string>>(writer.written());
    Check(view.has_value());
    Check(view->At(1) == std::string_view("a\0b\xff", 4));
    Check(view->At(1)->data() ==
          reinterpret_cast<const char*>(writer.written().data() + 22));
    std::size_t characters = 0;
    for (std::string_view value : *view) {
      characters += value.size();
    }
    Check(characters == 9);
    auto fixed = bebop::ParseView<std::array<std::string, 3>>(
        writer.written().subspan(4));
    Check(fixed && fixed->At(0) == "first" && fixed->At(2) == "");
    Check(!fixed->At(3));
  });
  storage[writer.position() - 1] = std::byte{1};
  auto invalid = bebop::ParseView<std::vector<std::string>>(writer.written());
  Check(!invalid && invalid.error().code == bebop::ErrorCode::kInvalidString);
  storage[writer.position() - 1] = std::byte{0};
  storage[8] = std::byte{255};
  Check(!bebop::ParseView<std::vector<std::string>>(writer.written()));
}

void CheckFixedAndNested() {
  std::array<std::byte, 128> bytes;
  bebop::Writer fixed_writer(bytes);
  EncodeValue(fixed_writer, std::array<std::uint16_t, 2>{7, 11});
  WithoutAllocations([&] {
    auto fixed =
        bebop::ParseView<std::array<std::uint16_t, 2>>(fixed_writer.written());
    Check(fixed && fixed->encoded().size() == 4 && fixed->At(1) == 11);
  });

  using Nested = std::vector<std::vector<std::string>>;
  bebop::Writer writer(bytes);
  EncodeValue(writer, Nested{{"a", "longer"}, {"last"}});
  WithoutAllocations([&] {
    auto nested = bebop::ParseView<Nested>(writer.written());
    Check(nested && nested->size() == 2);
    Check(nested->At(0)->At(1) == "longer");
    Check(nested->At(1)->At(0) == "last");
  });
  auto depth = bebop::ParseView<Nested>(writer.written(), {.max_depth = 1});
  Check(!depth && depth.error().code == bebop::ErrorCode::kDepthLimit);
  auto elements =
      bebop::ParseView<Nested>(writer.written(), {.max_elements = 2});
  Check(!elements && elements.error().code == bebop::ErrorCode::kElementLimit);
  auto size = bebop::ParseView<Nested>(writer.written(), {.max_bytes = 1});
  Check(!size && size.error().code == bebop::ErrorCode::kOverflow);
}

void CheckSpecialValues() {
  std::array<std::byte, 128> storage;
  bebop::Writer writer(storage);
  const bebop::Timestamp expected{1234, 5678, -32400000};
  Check(writer.Write(std::uint32_t{1}).has_value());
  Check(writer.WriteTimestamp(expected).has_value());
  WithoutAllocations([&] {
    auto values =
        bebop::ParseView<std::vector<bebop::Timestamp>>(writer.written());
    Check(values && values->At(0) == expected);
  });
  bebop::Writer integers(storage);
  const auto integer =
      bebop::MakeUInt128(0xfedcba9876543210ULL, 0x0123456789abcdefULL);
  Check(integers.Write(std::uint32_t{1}).has_value());
  Check(integers.Write(integer).has_value());
  WithoutAllocations([&] {
    auto values =
        bebop::ParseView<std::vector<bebop::UInt128>>(integers.written());
    Check(values && values->At(0) == integer);
  });
  const std::array<std::byte, 7> boolean_bytes{std::byte{3},
      std::byte{0},
      std::byte{0},
      std::byte{0},
      std::byte{2},
      std::byte{255},
      std::byte{0}};
  WithoutAllocations([&] {
    auto values = bebop::ParseView<std::vector<bool>>(boolean_bytes);
    Check(values && values->At(0) == true && values->At(1) == true &&
          values->At(2) == false);
  });
}

void CheckMaps() {
  using Map = std::unordered_map<std::string, std::vector<std::string>>;
  const Map values{{"z", {"one", "two"}}, {"a", {"three"}}, {"m", {""}}};
  std::array<std::byte, 256> bytes;
  bebop::Writer writer(bytes);
  EncodeValue(writer, values);
  WithoutAllocations([&] {
    auto view = bebop::ParseView<Map>(writer.written());
    Check(view && view->Find("z")->At(1) == "two");
    Check(view->Find("a")->At(0) == "three" && !view->Find("x"));
    Check(view->At(0)->first == "a" && view->At(2)->first == "z");
    Check(view->At(1)->second.At(0) == "");
  });
  static_assert(std::ranges::input_range<
      bebop::MapView<std::string, std::vector<std::string>>>);

  using Fixed = std::map<std::int32_t, std::uint32_t>;
  bebop::Writer fixed(bytes);
  EncodeValue(fixed, Fixed{{-1, 10}, {3, 20}});
  auto view = bebop::ParseView<Fixed>(fixed.written());
  Check(view && view->At(0)->first == -1 && view->Find(3) == 20);
  Check(fixed.Patch(8, std::int32_t{-1}).has_value());
  auto duplicate = bebop::ParseView<Fixed>(fixed.written());
  Check(!duplicate &&
        duplicate.error().code == bebop::ErrorCode::kDuplicateMapKey);
  Check(fixed.Patch(8, std::int32_t{-8}).has_value());
  Check(!bebop::ParseView<Fixed>(fixed.written()));

  for (const auto& entries : {
           Fixed{}, Fixed{{-2, 30}}, Fixed{{-2, 30}, {-1, 50}, {0, 70}},
           Fixed{{INT32_MIN, 10}, {-2, 30}, {0, 50}, {7, 70}, {INT32_MAX, 90}}}) {
    bebop::Writer writer(bytes);
    EncodeValue(writer, entries);
    WithoutAllocations([&] {
      auto view = bebop::ParseView<Fixed>(writer.written());
      Check(view.has_value());
      for (const auto& [key, value] : entries) {
        Check(view->Find(key) == value);
      }
      Check(!view->Find(-3) && !view->Find(2));
    });
  }

  bebop::Writer prefixes(bytes);
  EncodeValue(prefixes,
      Map{{"prefix", {"one"}}, {std::string("prefix\0", 7), {"two"}}});
  auto prefix_view = bebop::ParseView<Map>(prefixes.written());
  Check(prefix_view && prefix_view->Find("prefix")->At(0) == "one");
  Check(prefix_view->Find(std::string_view("prefix\0", 7))->At(0) == "two");
  Check(!prefix_view->Find("pref") && !prefix_view->Find("prefix-z"));
  const auto last_key = prefix_view->At(1)->first;
  const auto* terminator =
      reinterpret_cast<const std::byte*>(last_key.data() + last_key.size());
  bytes[static_cast<std::size_t>(terminator - bytes.data())] = std::byte{1};
  auto invalid_string = bebop::ParseView<Map>(prefixes.written());
  Check(!invalid_string &&
        invalid_string.error().code == bebop::ErrorCode::kInvalidString);
}

void CheckWideMapKeys() {
  using Map = std::map<bebop::Int128, std::uint16_t>;
  const auto negative =
      bebop::MakeInt128(0, std::numeric_limits<std::uint64_t>::max());
  const auto positive = bebop::MakeInt128(0, 1);
  std::array<std::byte, 64> bytes;
  bebop::Writer writer(bytes);
  EncodeValue(writer, Map{{positive, 3}, {negative, 7}});
  auto view = bebop::ParseView<Map>(writer.written());
  Check(view && view->At(0)->first == negative && view->Find(positive) == 3);
}

void CheckEmptyAndTrailing() {
  const std::array<std::byte, 5> bytes{};
  auto empty =
      bebop::ParseView<std::vector<std::string>>(std::span(bytes).first(4));
  Check(empty && empty->empty());
  Check(!bebop::ParseView<std::vector<std::string>>(bytes));
  constexpr std::array<std::byte, 4> huge{
      std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
  WithoutAllocations([&] {
    auto rejected = bebop::ParseView<std::vector<std::uint32_t>>(huge);
    Check(
        !rejected && rejected.error().code == bebop::ErrorCode::kElementLimit);
  });
}

}  // namespace

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

void* operator new(std::size_t size) {
  ++allocations;
  if (size == 0) {
    size = 1;
  }
  void* pointer = std::malloc(size);
  if (pointer == nullptr) {
    std::abort();
  }
  return pointer;
}

void* operator new[](std::size_t size) {
  return ::operator new(size);
}

void operator delete(void* pointer) noexcept {
  std::free(pointer);
}

void operator delete[](void* pointer) noexcept {
  std::free(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
  ::operator delete(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
  ::operator delete[](pointer);
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

int main() {
  CheckScalars();
  CheckStrings();
  CheckFixedAndNested();
  CheckSpecialValues();
  CheckEmptyAndTrailing();
  CheckMaps();
  CheckWideMapKeys();
}
