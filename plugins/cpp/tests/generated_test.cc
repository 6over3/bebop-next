#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <source_location>
#include <type_traits>

#include "arena_fixture.h"
#include "cpp.bb.h"
#include "cpp.bb.hpp"
#include "numeric.bb.hpp"

namespace {

void Check(bool condition,
    std::source_location location = std::source_location::current()) {
  if (!condition) {
    std::fprintf(
        stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
  }
}

static_assert(std::is_aggregate_v<game::EntityStateRef>);
static_assert(offsetof(game::EntityState, id) == 0);
static_assert(sizeof(game::EntityState) == 24);
static_assert(((game::Access::kRead | game::Access::kWrite) &
                  game::Access::kRead) == game::Access::kRead);
static_assert(std::is_aggregate_v<game::WorldSnapshotRef>);
static_assert(std::is_same_v<decltype(game::Metadata{}.label()),
    const std::string_view&>);
static_assert(numeric::kMinI64 == std::numeric_limits<std::int64_t>::min());
static_assert(numeric::kMaxU64 == std::numeric_limits<std::uint64_t>::max());
static_assert(numeric::kMaxU128 ==
              bebop::MakeUInt128(0xffffffffffffffffULL, 0xffffffffffffffffULL));
static_assert(numeric::kMinI128 == bebop::MakeInt128(0, 0x8000000000000000ULL));
static_assert(numeric::kNegI128 ==
              bebop::MakeInt128(0xffffffffffffffffULL, 0xfffffffffffffffeULL));
static_assert(std::to_underlying(numeric::BitExpressions::kAll) == 0xffffffffU);
static_assert(
    std::to_underlying(numeric::BitExpressions::kLegacy) == 0xfffffffeU);
static_assert(std::to_underlying(numeric::BitExpressions::kGroup) == 12);
static_assert(std::to_underlying(numeric::BitExpressions::kLeft) == 8);
static_assert(std::to_underlying(numeric::BitExpressions::kRight) == 8);
static_assert(std::to_underlying(numeric::SignedExpressions::kHalf) == -4);
static_assert(std::to_underlying(numeric::SignedExpressions::kAll) == -1);
static_assert(std::to_underlying(numeric::SignedExpressions::kGroup) == 3);
static_assert(std::to_underlying(numeric::SignedExpressions::kRecoveredMax) ==
              std::numeric_limits<std::int64_t>::max());
static_assert(std::to_underlying(numeric::SignedExpressions::kRecoveredMin) ==
              std::numeric_limits<std::int64_t>::min());
static_assert(std::to_underlying(numeric::WideExpressions::kRecovered) ==
              std::numeric_limits<std::uint64_t>::max());
static_assert(std::to_underlying(numeric::WideExpressions::kBorrow) == 1);
static_assert(std::bit_cast<std::uint32_t>(numeric::kF32Value) == 0x3dcccccd);
static_assert(bebop::Float16Bits(numeric::kF16Value) == 0x3e00);
static_assert(bebop::Float16Bits(numeric::kF16Nan) == 0x7e00);
static_assert(bebop::Float16Bits(numeric::kF16Infinity) == 0x7c00);
static_assert(bebop::Float16Bits(numeric::kF16Tie) == 0x3c00);
static_assert(bebop::Float16Bits(numeric::kF16AboveTie) == 0x3c01);
static_assert(bebop::Float16Bits(numeric::kF16Subnormal) == 0x0001);
static_assert(bebop::BFloat16Bits(numeric::kBf16Value) == 0x3fc0);
static_assert(bebop::BFloat16Bits(numeric::kBf16Nan) == 0x7fc0);
static_assert(bebop::BFloat16Bits(numeric::kBf16Infinity) == 0x7f80);
static_assert(bebop::BFloat16Bits(numeric::kBf16Tie) == 0x3f80);
static_assert(bebop::BFloat16Bits(numeric::kBf16AboveTie) == 0x3f81);

void CheckEnumExpressions() {
  ArenaFixture decoded_storage;
  numeric::ExpressionValues value;
  value.flags = numeric::BitExpressions::kAll;
  value.delta = numeric::SignedExpressions::kHalf;
  auto bytes = bebop::Encode(value);
  Check(bytes && bytes->size() == 12);
  const std::array<std::uint8_t, 12> expected{
      255, 255, 255, 255, 252, 255, 255, 255, 255, 255, 255, 255};
  Check(std::ranges::equal(*bytes, std::as_bytes(std::span(expected))));
  auto decoded =
      bebop::Decode<numeric::ExpressionValues>(*bytes, decoded_storage.arena);
  Check(decoded && *decoded == value);
  auto view = numeric::ExpressionValuesView::Parse(*bytes);
  Check(view && view->flags() == value.flags && view->delta() == value.delta);
  value.delta = numeric::SignedExpressions::kRecoveredMax;
  auto maximum = bebop::Encode(value);
  Check(maximum && maximum->size() == 12);
  const std::array<std::uint8_t, 12> expected_maximum{
      255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 127};
  Check(
      std::ranges::equal(*maximum, std::as_bytes(std::span(expected_maximum))));
  auto decoded_maximum =
      bebop::Decode<numeric::ExpressionValues>(*maximum, decoded_storage.arena);
  Check(decoded_maximum && *decoded_maximum == value);
}

void CheckHalfEquality() {
  ArenaFixture decoded_storage;
  const game::HalfValues value{
      .exact = static_cast<bebop::Float16>(1.5f),
      .approximate = static_cast<bebop::BFloat16>(2.5f),
  };
  auto bytes = bebop::Encode(value);
  Check(bytes && bytes->size() == 4);
  auto decoded = bebop::Decode<game::HalfValues>(*bytes, decoded_storage.arena);
  Check(decoded && *decoded == value);
  auto negative_zero = value;
  negative_zero.exact = bebop::Float16FromBits(0x8000);
  auto positive_zero = value;
  positive_zero.exact = bebop::Float16FromBits(0);
  Check(positive_zero == negative_zero);
  auto nan = value;
  nan.approximate = bebop::BFloat16FromBits(0x7fc0);
  Check(!(nan == value));
}

void CheckEntity() {
  ArenaFixture decoded_storage;
  const game::EntityState entity{
      .id = 42,
      .position = {1.0f, -2.0f, 3.5f},
      .enabled = true,
      .activity = game::Activity::kMoving,
  };
  auto encoded = bebop::Encode(entity);
  Check(encoded.has_value());
  Check(encoded->size() == 22);
  auto decoded =
      bebop::Decode<game::EntityState>(*encoded, decoded_storage.arena);
  Check(decoded.has_value() && *decoded == entity);
  const game::EntityStateRef borrowed{
      .enabled = entity.enabled,
      .id = entity.id,
      .position = entity.position,
      .activity = entity.activity,
  };
  std::array<std::byte, 22> storage{};
  auto written = bebop::EncodeTo(borrowed, storage);
  Check(written.has_value() && *written == storage.size());
  Check(std::ranges::equal(storage, *encoded));

  Bebop_Context* context = bebop_context_new(nullptr);
  Check(context != nullptr);
  Game_EntityState c_entity{};
  const Bebop_View view{
      reinterpret_cast<const std::uint8_t*>(encoded->data()), encoded->size()};
  Check(Game_EntityState_decode(context, view, &c_entity) == BEBOP_RESULT_OK);
  Check(c_entity.id == entity.id && c_entity.enabled == entity.enabled);
  Check(c_entity.position[1] == -2.0f);
  Bebop_Writer* writer = bebop_context_writer(context, 22);
  Check(writer != nullptr);
  Check(Game_EntityState_encode(writer, &c_entity) == BEBOP_RESULT_OK);
  const auto c_bytes = bebop_writer_view(writer);
  Check(c_bytes.length == encoded->size());
  Check(std::memcmp(c_bytes.data, encoded->data(), c_bytes.length) == 0);
  bebop_context_free(context);

  std::array<std::byte, 1> prefix{};
  const auto short_write = bebop::EncodeTo(entity, prefix);
  Check(!short_write && short_write.error() ==
                            bebop::Error{bebop::ErrorCode::kBufferTooSmall, 1});
  Check(prefix.front() == std::byte{1});
  const auto short_read =
      bebop::Decode<game::EntityState>(prefix, decoded_storage.arena);
  Check(!short_read &&
        short_read.error() == bebop::Error{bebop::ErrorCode::kTruncated, 1});
}

void CheckSnapshot() {
  ArenaFixture decoded_storage;
  game::WorldSnapshot snapshot;
  snapshot.tick = 9001;
  snapshot.class_id = 0x8877665544332211ULL;
  snapshot.entities = decoded_storage.MakeArray<game::EntityState>(
      {{.id = 7, .position = {1, 2, 3}, .enabled = true}});
  snapshot.metadata = game::Metadata({
      .label = std::string_view("scene\0name", 10),
      .created = {.seconds = 10, .nanoseconds = 20, .offset_milliseconds = 30},
  });
  using Grid = decltype(snapshot.grids)::value_type::value_type;
  const auto grid =
      decoded_storage.MakeMap<Grid>({{7, snapshot.entities->front()}});
  decoded_storage.SetMap(snapshot.tables, {{"living", grid}});
  snapshot.grids = decoded_storage.MakeArray<Grid>({grid});
  decoded_storage.SetMap(snapshot.names, {{"main", "village"}});
  snapshot.flags = decoded_storage.MakeArray<bool>({true, false, true});
  auto encoded = bebop::Encode(snapshot);
  Check(encoded.has_value());
  auto decoded =
      bebop::Decode<game::WorldSnapshot>(*encoded, decoded_storage.arena);
  Check(decoded.has_value() && *decoded == snapshot);
  for (std::size_t size = 0; size < encoded->size(); ++size) {
    Check(!bebop::Decode<game::WorldSnapshot>(
        std::span(*encoded).first(size), decoded_storage.arena));
  }
  game::WorldSnapshotRef borrowed{
      .tick = snapshot.tick,
      .entities = std::span<const game::EntityState>(*snapshot.entities),
      .class_id = snapshot.class_id,
      .metadata =
          game::MetadataRef{
              .label = snapshot.metadata->label(),
              .created = snapshot.metadata->created(),
          },
  };
  game::WorldSnapshot subset;
  subset.tick = snapshot.tick;
  subset.entities = snapshot.entities;
  subset.class_id = snapshot.class_id;
  subset.metadata = snapshot.metadata;
  auto borrowed_bytes = bebop::Encode(borrowed);
  auto subset_bytes = bebop::Encode(subset);
  Check(borrowed_bytes && subset_bytes && *borrowed_bytes == *subset_bytes);
  const auto opaque = std::string("\x80\xff\0\xc0", 4);
  auto strings = bebop::Encode(game::Metadata({.label = opaque}));
  Check(strings.has_value());
  auto string_result =
      bebop::Decode<game::Metadata>(*strings, decoded_storage.arena);
  Check(string_result.has_value() && string_result->label() == opaque);
  const auto string_view = game::MetadataView::Parse(*strings);
  Check(string_view &&
        string_result->label().data() == string_view->label().data());
}

void CheckNested() {
  ArenaFixture decoded_storage;
  const game::Outer outer{
      .inner = game::Outer::Inner({.value = 51}),
      .mode = game::Outer::Mode::kSecond,
  };
  auto encoded = bebop::Encode(outer);
  Check(encoded.has_value());
  Check(encoded->size() == 5);
  auto decoded = bebop::Decode<game::Outer>(*encoded, decoded_storage.arena);
  Check(decoded.has_value() && decoded->inner.value() == 51);
  Check(decoded->mode == game::Outer::Mode::kSecond);
}

void CheckUnions() {
  ArenaFixture decoded_storage;
  auto variant = game::Variant::FromEntity({.id = 7});
  static_assert(
      std::same_as<decltype(variant.value), game::Variant::VariantType>);
  auto variant_bytes = bebop::Encode(variant);
  Check(variant_bytes.has_value());
  auto variant_decoded =
      bebop::Decode<game::Variant>(*variant_bytes, decoded_storage.arena);
  Check(variant_decoded && *variant_decoded == variant);

  const game::EntityState entity{.id = 17, .position = {1, 2, 3}};
  const std::array raw{std::byte{0xff}, std::byte{0}, std::byte{0x81}};
  const std::array events{
      game::Event::FromMoved(entity),
      game::Event::FromCaption(game::Metadata({.label = "caption"})),
      game::Event::FromMovedAgain(entity),
      game::Event::FromBounce({.velocity = {3, 2, 1}}),
      game::Event::FromPrompt({.text = "hello"}),
      game::Event{
          .value = bebop::UnknownUnion{.discriminator = 222, .payload = raw}},
  };
  for (const auto& event : events) {
    auto encoded = bebop::Encode(event);
    Check(encoded.has_value());
    auto decoded = bebop::Decode<game::Event>(*encoded, decoded_storage.arena);
    Check(decoded.has_value() && *decoded == event);
    Check(decoded->kind() == event.kind());
    for (std::size_t size = 0; size < encoded->size(); ++size) {
      Check(!bebop::Decode<game::Event>(
          std::span(*encoded).first(size), decoded_storage.arena));
    }
  }
  auto moved = bebop::Encode(events[0]);
  Check(moved && moved->size() == 27);
  Check((*moved)[0] == std::byte{23} && (*moved)[4] == std::byte{1});
  const game::EntityStateRef entity_ref{
      .id = entity.id, .position = entity.position};
  auto borrowed = bebop::Encode(game::EventRef::FromMoved(entity_ref));
  Check(borrowed && *borrowed == *moved);
  game::Event invalid{.value = bebop::UnknownUnion{.discriminator = 1}};
  auto rejected = bebop::Encode(invalid);
  Check(!rejected && rejected.error().code == bebop::ErrorCode::kInvalidUnion);
  const std::array<std::byte, 5> zero_tag{std::byte{1}};
  Check(!bebop::Decode<game::Event>(zero_tag, decoded_storage.arena));
}

void CheckEmpty() {
  ArenaFixture decoded_storage;
  auto encoded = bebop::Encode(game::Empty{});
  Check(encoded && encoded->empty());
  Check(
      bebop::Decode<game::Empty>(*encoded, decoded_storage.arena).has_value());
  auto message = bebop::Encode(game::EmptyMessage{});
  Check(message && message->size() == 5);
  Check(bebop::Decode<game::EmptyMessage>(*message, decoded_storage.arena)
          .has_value());
}

void CheckBorrowedChunks() {
  ArenaFixture decoded_storage;
  const std::array<std::uint8_t, 3> first{0, 1, 255};
  const std::array<std::uint8_t, 2> second{11, 22};
  game::BlobBatch value;
  value.kind = 7;
  value.chunks = decoded_storage.MakeArray<bebop::Bytes>({first, second});
  value.marker = {8, 9};
  value.samples = decoded_storage.MakeArray<std::uint32_t>({17, 123});

  auto bytes = bebop::Encode(value);
  Check(bytes.has_value());
  auto decoded = bebop::Decode<game::BlobBatch>(*bytes, decoded_storage.arena);
  Check(decoded && *decoded == value);
  const auto* input = reinterpret_cast<const std::uint8_t*>(bytes->data());
  Check(decoded->chunks[0].data() == input + 9);
  Check(decoded->chunks[1].data() == input + 16);

  auto truncated = bebop::Decode<game::BlobBatch>(
      std::span(*bytes).first(10), decoded_storage.arena);
  Check(!truncated && truncated.error().code == bebop::ErrorCode::kTruncated);
}

}  // namespace

int main() {
  CheckHalfEquality();
  CheckEnumExpressions();
  CheckEntity();
  CheckSnapshot();
  CheckEmpty();
  CheckBorrowedChunks();
  CheckNested();
  CheckUnions();
}
