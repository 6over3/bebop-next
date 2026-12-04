#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "arena_fixture.h"
#include "cpp.bb.hpp"

namespace {

static_assert(std::is_constructible_v<bebop::Array<int>, std::vector<int>&>);
static_assert(!std::is_constructible_v<bebop::Array<int>, std::vector<int>>);

template <typename Range>
concept DecodesSnapshot = requires(Range&& packet, bebop::Arena& arena) {
  bebop::Decode<game::WorldSnapshot>(std::forward<Range>(packet), arena);
};

template <typename Range>
concept ParsesSnapshot = requires(Range&& packet) {
  game::WorldSnapshotView::Parse(std::forward<Range>(packet));
};

static_assert(DecodesSnapshot<std::vector<std::byte>&>);
static_assert(ParsesSnapshot<std::vector<std::byte>&>);
static_assert(DecodesSnapshot<std::span<const std::byte>>);
static_assert(ParsesSnapshot<std::span<const std::byte>>);
static_assert(!DecodesSnapshot<std::vector<std::byte>>);
static_assert(!ParsesSnapshot<std::vector<std::byte>>);
static_assert(!std::is_constructible_v<bebop::IndexInput, std::vector<std::byte>>);
static_assert(!std::is_copy_constructible_v<bebop::IndexBuffer>);
static_assert(!std::is_copy_assignable_v<bebop::IndexBuffer>);

void Check(bool condition,
    std::source_location location = std::source_location::current()) {
  if (!condition) {
    std::fprintf(
        stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
  }
}

void CheckAlignment() {
  struct alignas(64) Wide {
    std::uint32_t value;
  };
  std::array<std::byte, 256> memory;
  bebop::Arena arena(std::span<std::byte>(memory).subspan(1));
  const auto wide = arena.Allocate<Wide>(2);
  Check(wide.has_value());
  Check(reinterpret_cast<std::uintptr_t>(wide->data()) % alignof(Wide) == 0);
  const auto used = arena.used();
  Check(!arena.Allocate<Wide>(4));
  Check(arena.used() == used);
  arena.Reset();
  const auto reused = arena.Allocate<Wide>(2);
  Check(reused && reused->data() == wide->data());
}

void CheckDecodeRollback() {
  static_assert(std::is_trivially_destructible_v<game::WorldSnapshot>);
  ArenaFixture source;
  const auto& entities = source.MakeArray<game::EntityState>({{.id = 7}});
  using Map = decltype(game::WorldSnapshot{}.names)::value_type;
  const auto names = source.MakeMap<Map>({{"z", "last"}, {"a", "first"}});
  game::WorldSnapshot snapshot{.entities = entities, .names = names};
  auto encoded = bebop::Encode(snapshot);
  Check(encoded.has_value());

  std::array<std::byte, 60> limited;
  bebop::Arena arena(limited);
  auto keep = arena.Allocate<std::uint32_t>(1);
  Check(keep.has_value());
  keep->front() = 117;
  const auto used = arena.used();
  auto failed = bebop::Decode<game::WorldSnapshot>(*encoded, arena);
  Check(!failed && failed.error().code == bebop::ErrorCode::kBufferTooSmall);
  Check(arena.used() == used && keep->front() == 117);

  ArenaFixture decoded_storage;
  auto decoded =
      bebop::Decode<game::WorldSnapshot>(*encoded, decoded_storage.arena);
  Check(decoded && *decoded == snapshot);
  Check(decoded->names->begin()->first == "z");
  Check(Lookup(*decoded->names, "a") == "first");
  Check(decoded->names->find("missing") == decoded->names->end());
  auto view = game::WorldSnapshotView::Parse(*encoded);
  Check(view && view->names()->Find("a")->data() ==
                    Lookup(*decoded->names, "a").data());
  const auto peak = decoded_storage.arena.used();
  encoded->push_back(std::byte{0});
  auto trailing =
      bebop::Decode<game::WorldSnapshot>(*encoded, decoded_storage.arena);
  Check(!trailing && trailing.error().code == bebop::ErrorCode::kTrailingData);
  Check(decoded_storage.arena.used() == peak);
}

void CheckScalarArrayEncode() {
  const std::array values{
      game::HalfValues{.exact = bebop::Float16FromBits(0x3555),
          .approximate = bebop::BFloat16FromBits(0x3f81)},
      game::HalfValues{.exact = bebop::Float16FromBits(0x4400),
          .approximate = bebop::BFloat16FromBits(0x4000)}};
  using Codec = bebop::Codec<bebop::Array<game::HalfValues>>;
  const bebop::Array<game::HalfValues> array(values);
  std::array<std::byte, 12> memory;
  bebop::Writer writer(memory);
  bebop::internal::Traversal context;
  Check(Codec::Encode(writer, array, context).has_value());
  const std::array expected{std::byte{2},
      std::byte{0},
      std::byte{0},
      std::byte{0},
      std::byte{0x55},
      std::byte{0x35},
      std::byte{0x81},
      std::byte{0x3f},
      std::byte{0},
      std::byte{0x44},
      std::byte{0},
      std::byte{0x40}};
  Check(std::ranges::equal(writer.written(), expected));

  bebop::Writer short_writer(std::span(memory).first<7>());
  bebop::internal::Traversal short_context;
  auto failed = Codec::Encode(short_writer, array, short_context);
  Check(!failed &&
        failed.error() == bebop::Error{bebop::ErrorCode::kBufferTooSmall, 6});
  Check(std::ranges::equal(
      short_writer.written(), std::span(expected).first<6>()));
}

}  // namespace

int main() {
  CheckAlignment();
  CheckDecodeRollback();
  CheckScalarArrayEncode();
}
