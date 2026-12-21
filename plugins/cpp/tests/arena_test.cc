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

struct SelfReferentialArray {
  std::optional<bebop::Array<SelfReferentialArray>> nested;
  std::optional<bebop::Array<std::array<SelfReferentialArray, 2>>> pairs;
  std::optional<bebop::Map<int, SelfReferentialArray>> hashed;
  std::optional<
      bebop::Map<std::string_view, SelfReferentialArray, bebop::MapOrder::kSorted>>
      sorted;
};

static_assert(std::is_trivially_copyable_v<bebop::Array<int>>);
static_assert(std::is_convertible_v<bebop::Array<int>, std::span<const int>>);
static_assert(std::is_constructible_v<bebop::Array<int>, std::vector<int>&>);
static_assert(!std::is_constructible_v<bebop::Array<int>, std::vector<int>>);
static_assert(std::is_constructible_v<bebop::Array<int>, std::array<int, 2>&>);
static_assert(!std::is_constructible_v<bebop::Array<int>, std::array<int, 2>>);
static_assert(std::is_constructible_v<bebop::Array<int>, std::span<int>>);
static_assert(std::is_constructible_v<bebop::Array<int>, std::span<const int>>);
static_assert(std::is_constructible_v<bebop::Array<int>, const int*, std::size_t>);
static_assert(std::ranges::borrowed_range<bebop::Array<int>>);
static_assert(std::ranges::view<bebop::Array<int>>);

static_assert(bebop::Codec<game::Metadata>::kMinSize == 21);
static_assert(bebop::internal::ViewTraits<game::Metadata>::kMinSize == 21);
static_assert(bebop::Codec<game::Inventory>::kMinSize == 25);
static_assert(bebop::internal::ViewTraits<game::Inventory>::kMinSize == 25);
static_assert(bebop::Codec<game::Empty>::kMinSize == 0);
static_assert(bebop::Codec<game::Empty>::kFixed);
static_assert(bebop::internal::ViewTraits<game::Empty>::kFixed);
static_assert(bebop::internal::ViewTraits<game::Empty>::kTrivial);
static_assert(bebop::Codec<game::EntityState>::kMinSize == 22);
static_assert(bebop::Codec<game::EntityState>::kFixed);
static_assert(bebop::internal::ViewTraits<game::EntityState>::kFixed);
static_assert(bebop::internal::ViewTraits<game::EntityState>::kTrivial);
static_assert(bebop::internal::ViewTraits<bebop::Timestamp>::kTrivial);
static_assert(bebop::internal::ViewTraits<bebop::Duration>::kTrivial);
static_assert(bebop::internal::ViewTraits<std::array<float, 3>>::kTrivial);
static_assert(std::is_standard_layout_v<bebop::internal::PreparedBlock>);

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

  bebop::Writer short_writer(std::span<std::byte>(memory).first<7>());
  bebop::internal::Traversal short_context;
  auto failed = Codec::Encode(short_writer, array, short_context);
  Check(!failed &&
        failed.error() == bebop::Error{bebop::ErrorCode::kBufferTooSmall, 6});
  Check(std::ranges::equal(
      short_writer.written(), std::span(expected).first<6>()));

  ArenaFixture decoded_storage;
  bebop::Reader reader(expected);
  bebop::internal::Traversal decode_context({}, &decoded_storage.arena);
  bebop::Array<game::HalfValues> decoded;
  Check(Codec::Decode(reader, decoded, decode_context).has_value());
  Check(decoded.size() == 2 && decoded[0] == values[0] &&
        decoded[1] == values[1]);

  const std::array entities{
      game::EntityState{
          .id = 11,
          .position = {1.0f, 2.0f, 3.0f},
          .enabled = true,
          .activity = game::Activity::kMoving,
      },
      game::EntityState{
          .id = 29,
          .position = {-4.0f, 5.5f, 6.25f},
          .enabled = false,
          .activity = game::Activity::kIdle,
      },
  };
  std::array<std::byte, 4 + 2 * 22> entity_bytes;
  bebop::Writer entity_writer(entity_bytes);
  bebop::internal::Traversal entity_context;
  Check(bebop::Codec<bebop::Array<game::EntityState>>::Encode(
            entity_writer, bebop::Array<game::EntityState>(entities),
            entity_context)
            .has_value());
  Check(entity_writer.position() == entity_bytes.size());
  bebop::Reader entity_reader(entity_writer.written());
  bebop::internal::Traversal entity_decode({}, &decoded_storage.arena);
  bebop::Array<game::EntityState> decoded_entities;
  Check(bebop::Codec<bebop::Array<game::EntityState>>::Decode(
            entity_reader, decoded_entities, entity_decode)
            .has_value());
  Check(decoded_entities.size() == 2 && decoded_entities[0] == entities[0] &&
        decoded_entities[1] == entities[1]);
}

void CheckVariableStructTruncation() {
  const std::array<std::byte, 4> truncated{
      std::byte{0x00}, std::byte{0x24}, std::byte{0xf4}, std::byte{0x00}};
  std::array<std::byte, 64> small_memory;
  bebop::Arena arena(small_memory);
  bebop::Reader reader(truncated);
  bebop::internal::Traversal context({}, &arena);
  bebop::Array<game::Metadata> values;
  auto decoded = bebop::Codec<bebop::Array<game::Metadata>>::Decode(
      reader, values, context);
  Check(!decoded && decoded.error().code == bebop::ErrorCode::kTruncated);
  Check(arena.used() == 0);

  auto view = bebop::ParseView<bebop::Array<game::Metadata>>(truncated);
  Check(!view && view.error().code == bebop::ErrorCode::kTruncated);
}

void CheckMapLookupExhaustionNoExcept() {
  ArenaFixture fixture;
  game::WorldSnapshot snapshot;
  snapshot.tick = 17;
  fixture.SetMap(snapshot.names,
      {{"alpha", "one"}, {"beta", "two"}, {"gamma", "three"}});
  using Grid = decltype(snapshot.grids)::value_type::value_type;
  const auto grid = fixture.MakeMap<Grid>(
      {{1, {.id = 1}}, {2, {.id = 2}}, {3, {.id = 3}}});
  fixture.SetMap(snapshot.tables, {{"main", grid}});
  snapshot.grids = fixture.MakeArray<Grid>({grid});

  std::array<std::byte, 2048> payload;
  std::array<std::byte, 2048> index;
  auto written =
      bebop::EncodeTo(snapshot, payload, bebop::IndexOutput(index));
  Check(written.has_value());
  const auto bytes = std::span(payload).first(written->payload);
  const auto metadata = std::span(index).first(written->index);

  for (std::size_t cap : {std::size_t{0}, std::size_t{16}, std::size_t{48},
           std::size_t{96}, std::size_t{160}}) {
    std::array<std::byte, 256> small;
    bebop::MapLookupStorage lookup(std::span<std::byte>(small).first(cap));
    auto payload_only =
        game::WorldSnapshotView::Parse(bytes, bebop::IndexInput(lookup));
    Check(!payload_only &&
          payload_only.error().code == bebop::ErrorCode::kScratchTooSmall);

    auto with_index = bebop::IndexInput(metadata);
    with_index.map_lookup = &lookup;
    auto portable = game::WorldSnapshotView::Parse(bytes, with_index);
    Check(!portable &&
          portable.error().code == bebop::ErrorCode::kScratchTooSmall);
  }

  std::array<std::byte, 8192> full;
  bebop::MapLookupStorage lookup(full);
  auto payload_ok =
      game::WorldSnapshotView::Parse(bytes, bebop::IndexInput(lookup));
  Check(payload_ok && payload_ok->names()->Find("beta") == "two" &&
        payload_ok->tables()->Find("main")->Find(2)->id() == 2);
  lookup.Reset();
  auto portable_input = bebop::IndexInput(metadata);
  portable_input.map_lookup = &lookup;
  auto portable_ok = game::WorldSnapshotView::Parse(bytes, portable_input);
  Check(portable_ok && portable_ok->names()->Find("gamma") == "three" &&
        portable_ok->grids()->At(0)->Find(3)->id() == 3);
}

}  // namespace

int main() {
  CheckAlignment();
  CheckDecodeRollback();
  CheckScalarArrayEncode();
  CheckVariableStructTruncation();
  CheckMapLookupExhaustionNoExcept();
}
