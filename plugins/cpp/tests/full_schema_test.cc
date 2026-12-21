#include <array>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <type_traits>

#include "arena_fixture.h"
#include "codegen_all.bb.hpp"
#include "codegen_base.bb.hpp"

namespace {

void Check(bool condition,
    std::source_location location = std::source_location::current()) {
  if (!condition) {
    std::fprintf(
        stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
  }
}

template <typename T>
void CheckRoundTrip(const T& value) {
  ArenaFixture decoded_storage;
  auto encoded = bebop::Encode(value);
  Check(encoded.has_value());
  auto decoded = bebop::Decode<T>(*encoded, decoded_storage.arena);
  Check(decoded && *decoded == value);
  auto view = bebop::ParseView<T>(*encoded);
  Check(view.has_value());
}

void CheckFixedArrayReferences() {
  using namespace codegen::all;
  static_assert(std::is_aggregate_v<FixedScalarArraysRef>);
  static_assert(std::is_aggregate_v<KitchenSinkRef>);
  static_assert(!std::is_default_constructible_v<FixedScalarArraysRef>);
  static_assert(!std::is_default_constructible_v<KitchenSinkRef>);
  const FixedScalarArrays arrays;
  const FixedScalarArraysRef reference{
      .arr_bool = arrays.arr_bool(),
      .arr_byte = arrays.arr_byte(),
      .arr_int8 = arrays.arr_int8(),
      .arr_uint8 = arrays.arr_uint8(),
      .arr_int16 = arrays.arr_int16(),
      .arr_uint16 = arrays.arr_uint16(),
      .arr_int32 = arrays.arr_int32(),
      .arr_uint32 = arrays.arr_uint32(),
      .arr_int64 = arrays.arr_int64(),
      .arr_uint64 = arrays.arr_uint64(),
      .arr_int128 = arrays.arr_int128(),
      .arr_uint128 = arrays.arr_uint128(),
      .arr_float16 = arrays.arr_float16(),
      .arr_float32 = arrays.arr_float32(),
      .arr_float64 = arrays.arr_float64(),
      .arr_string = arrays.arr_string(),
      .arr_uuid = arrays.arr_uuid(),
      .arr_timestamp = arrays.arr_timestamp(),
      .arr_duration = arrays.arr_duration(),
  };
  auto encoded = bebop::Encode(arrays);
  auto borrowed = bebop::Encode(reference);
  Check(encoded && borrowed && *encoded == *borrowed);
}

template <typename T>
void CheckFixedLimits(
    const T& value, std::size_t exact_depth, std::size_t exact_elements) {
  auto encoded = bebop::Encode(value);
  Check(encoded.has_value());
  auto baseline_view = bebop::ParseView<T>(*encoded);
  Check(baseline_view.has_value());
  auto check = [&](bebop::DecodeOptions options,
                   std::optional<bebop::ErrorCode> expected) {
    auto verify = [&](const auto& result) {
      if (expected) {
        Check(!result && result.error().code == *expected);
      } else {
        Check(result.has_value());
      }
    };
    verify(bebop::EncodedSize(value, options));
    verify(bebop::Encode(value, std::allocator<std::byte>{}, options));
    std::array<std::byte, 512> out{};
    verify(bebop::EncodeTo(value, out, options));
    ArenaFixture arena;
    verify(bebop::Decode<T>(*encoded, arena.arena, options));
    verify(bebop::ParseView<T>(*encoded, options));
    std::array<std::size_t, 64> words{};
    bebop::IndexBuffer buffer(words);
    verify(baseline_view->Index(buffer, options));
  };
  check({.max_depth = exact_depth - 1}, bebop::ErrorCode::kDepthLimit);
  check({.max_depth = exact_depth}, std::nullopt);
  if (exact_elements > 0) {
    check({.max_elements = exact_elements - 1}, bebop::ErrorCode::kElementLimit);
  }
  check({.max_elements = exact_elements}, std::nullopt);
}

void CheckNestedFixedStructAndArrayLimits() {
  using namespace codegen::all;
  // FixedComplexArrays: Point[3] (depth +2, 3), Color[4] (+2, 4), Enum[5] (+1, 5)
  CheckFixedLimits(FixedComplexArrays{}, 3, 12);
  // NestedFixedArrays: int32[3][2], float64[4][3], byte[8][4][2]
  CheckFixedLimits(NestedFixedArrays{}, 4, 97);
  // OuterStruct::Level1 -> Level2 -> Level3
  CheckFixedLimits(OuterStruct::Level1{}, 3, 0);
}

}  // namespace

int main() {
  CheckRoundTrip(codegen::all::AllScalars{});
  CheckRoundTrip(codegen::all::KitchenSink{});
  CheckFixedArrayReferences();
  CheckNestedFixedStructAndArrayLimits();
}
