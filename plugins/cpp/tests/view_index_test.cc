#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <span>
#include <string_view>

#include "arena_fixture.h"
#include "view_index.bb.hpp"
#include "view_index_test.bb.h"
#include "view_index_test.bb.hpp"

namespace {

void Check(bool condition, std::string_view name) {
  if (!condition) {
    std::fprintf(stderr, "%.*s\n", static_cast<int>(name.size()), name.data());
    std::abort();
  }
}

auto Bytes(Bebop_View view) {
  return std::as_bytes(std::span(view.data, view.length));
}

static_assert(
    bebop::internal::IndexSequence<std::array<std::string_view, 0>>::kExtent ==
    0);
static_assert(bebop::internal::IndexFixed<std::array<std::string_view, 0>>());
static_assert(
    !bebop::internal::HasViewIndexBlock<std::array<std::string_view, 0>>());
static_assert(bebop::Codec<std::array<std::string_view, 0>>::kFixed);
static_assert(
    bebop::internal::ViewTraits<std::array<std::string_view, 0>>::kFixed);
static_assert(
    !bebop::internal::IndexTraits<std::array<std::string_view, 0>>::kEnabled);
static_assert(bebop::internal::IndexSequence<
                  std::span<const std::string_view, 0>>::kExtent == 0);
static_assert(
    bebop::internal::IndexFixed<std::span<const std::string_view, 0>>());
static_assert(!bebop::internal::HasViewIndexBlock<
              std::vector<std::array<std::string_view, 0>>>());

void CheckZeroWidthValues() {
  view_index_test::ZeroWidthValues source;
  ArenaFixture fixture;
  const std::array<view_index_test::MarkerPair, 3> values{};
  source.values = values;
  source.by_id = fixture.MakeMap<decltype(source.by_id)>({{13, {}}});
  std::array<std::byte, 128> payload;
  std::array<std::byte, 128> index;
  const auto written =
      bebop::EncodeTo(source, payload, bebop::IndexOutput(index));
  Check(written.has_value(), "encode zero-width values");
  const auto bytes = std::span(payload).first(written->payload);
  const auto metadata = std::span(index).first(written->index);
  auto reader = view_index_test::ZeroWidthValuesView::Parse(
      bytes, bebop::IndexInput(metadata));
  Check(reader && reader->values().At(2).has_value(),
      "array of zero-width values");
  Check(reader->by_id().Find(13).has_value(), "map of zero-width values");

  auto plain = view_index_test::ZeroWidthValuesView::Parse(bytes);
  Check(plain && plain->values().At(2).has_value(), "plain zero-width array");
  std::array<std::size_t, 64> local_words;
  bebop::IndexBuffer local_buffer(local_words);
  auto indexed = plain->Index(local_buffer);
  Check(indexed && indexed->values().At(2).has_value() &&
            indexed->by_id().Find(13).has_value(),
      "local indexed zero-width values");
  bebop::IndexBuffer zero_words({});
  auto zero_array_indexed = plain->values().Index(zero_words);
  Check(zero_array_indexed && zero_array_indexed->At(2).has_value() &&
            zero_words.used() == 0,
      "ArrayView<ZeroWidth>::Index uses zero words");
  bebop::MapLookupStorage lookup;
  auto prepared = view_index_test::ZeroWidthValuesView::Parse(
      bytes, bebop::IndexInput(lookup));
  Check(prepared && prepared->values().At(2).has_value() &&
            prepared->by_id().Find(13).has_value(),
      "payload-only prepared zero-width values");

  Bebop_Context* context = bebop_context_new(nullptr);
  Check(context != nullptr, "C context");
  View_index_test_ZeroWidthValues decoded{};
  Check(View_index_test_ZeroWidthValues_decode(context,
            bebop_view(bytes.data(), bytes.size()),
            &decoded) == BEBOP_RESULT_OK,
      "C decode of zero-width values");
  Bebop_Writer* c_payload = bebop_context_writer(context, 32);
  Bebop_Writer* c_index = bebop_context_writer(context, 32);
  Check(View_index_test_ZeroWidthValues_encode_to(
            c_payload, &decoded, c_index) == BEBOP_RESULT_OK,
      "C encode of zero-width values");
  Check(std::ranges::equal(bytes, Bytes(bebop_writer_view(c_payload))),
      "zero-width payload bytes");
  Check(std::ranges::equal(metadata, Bytes(bebop_writer_view(c_index))),
      "zero-width index bytes");
  bebop_context_free(context);
}

void CheckIntegerMap() {
  namespace sample = view_index_test;
  sample::Snapshot value;
  ArenaFixture fixture;
  using Map = decltype(value.counters);
  std::vector<Map::value_type> counters;
  for (std::int32_t i = 1; i <= 259; ++i) {
    counters.emplace_back(-i * 65'539, static_cast<std::uint32_t>(i));
    counters.emplace_back(i * 65'539, static_cast<std::uint32_t>(-i));
  }
  counters.emplace_back(0, 0);
  counters.emplace_back(std::numeric_limits<std::int32_t>::min(), UINT32_MAX);
  counters.emplace_back(std::numeric_limits<std::int32_t>::max(), 1);
  auto map = Map::Build(counters, fixture.arena);
  Check(map.has_value(), "build integer map");
  value.counters = *map;
  std::array<std::byte, 8192> payload;
  std::array<std::byte, 8192> index;
  std::array<std::byte, 32> limited_workspace;
  bebop::Arena too_small(limited_workspace);
  auto failed =
      bebop::EncodeTo(value, payload, bebop::IndexOutput(index, &too_small));
  Check(!failed && failed.error().code == bebop::ErrorCode::kScratchTooSmall,
      "indexed encode with insufficient workspace");
  Check(too_small.used() == 0, "rewind workspace after failure");

  const auto occupied = fixture.arena.used();
  const auto written = bebop::EncodeTo(
      value, payload, bebop::IndexOutput(index, &fixture.arena));
  Check(written.has_value(), "encode large integer map");
  Check(fixture.arena.used() == occupied, "rewind workspace after success");
  const auto bytes = std::span(payload).first(written->payload);
  const auto metadata = std::span(index).first(written->index);

  std::array<std::byte, 4600> one_pass_workspace;
  bebop::Arena one_pass_arena(one_pass_workspace);
  std::array<std::byte, 8192> fallback_payload;
  std::array<std::byte, 8192> fallback_index;
  const auto fallback_written = bebop::EncodeTo(value,
      fallback_payload,
      bebop::IndexOutput(fallback_index, &one_pass_arena));
  Check(fallback_written.has_value(),
      "in-place sort fallback when radix scratch does not fit");
  Check(one_pass_arena.used() == 0, "rewind workspace after in-place sort");
  Check(std::ranges::equal(
            bytes, std::span(fallback_payload).first(fallback_written->payload)),
      "in-place sort payload bytes match");
  Check(std::ranges::equal(metadata,
            std::span(fallback_index).first(fallback_written->index)),
      "in-place sort index bytes match");

  Bebop_Context* context = bebop_context_new(nullptr);
  Check(context != nullptr, "C integer map context");
  const auto c_bytes = bebop_view(bytes.data(), bytes.size());
  View_index_test_Snapshot c_value{};
  Check(View_index_test_Snapshot_decode(context, c_bytes, &c_value) ==
            BEBOP_RESULT_OK,
      "C decode large integer map");
  Bebop_Writer* c_payload = bebop_context_writer(context, 8192);
  Bebop_Writer* c_index = bebop_context_writer(context, 8192);
  Check(c_payload && c_index, "C integer map writers");
  Check(View_index_test_Snapshot_encode_to(c_payload, &c_value, c_index) ==
            BEBOP_RESULT_OK,
      "C encode large integer map");
  Check(std::ranges::equal(bytes, Bytes(bebop_writer_view(c_payload))),
      "large integer map payload bytes");
  Check(std::ranges::equal(metadata, Bytes(bebop_writer_view(c_index))),
      "large integer map sidecar bytes");

  for (bool with_index : {false, true}) {
    bebop::MapLookupStorage storage;
    bebop::IndexInput input(storage);
    Bebop_ViewIndexInput c_input{
        .bytes = {}, .trusted = false, .map_lookup = context};
    if (with_index) {
      input = bebop::IndexInput(metadata);
      input.map_lookup = &storage;
      c_input.bytes = bebop_view(metadata.data(), metadata.size());
    }
    const auto view = sample::SnapshotView::Parse(bytes, input);
    Check(view.has_value(), "prepare large integer map in C++");
    Bebop_ViewIndexReader reader;
    View_index_test_Snapshot_View c_view;
    Check(View_index_test_Snapshot_view_from_index(
              c_bytes, c_input, &reader, &c_view) == BEBOP_RESULT_OK,
        "prepare large integer map in C");
    const auto counters = view->counters();
    const auto c_counters = View_index_test_Snapshot_counters(c_view);
    std::size_t visited = 0;
    for (const auto& [key, count] : counters) {
      Check(
          Lookup(value.counters, key) == count, "iterate prepared integer map");
      Check(counters.Find(key) == count, "C++ look up prepared integer key");
      std::uint32_t found_count;
      bool found;
      Check(View_index_test_Snapshot_counters_find(
                c_counters, key, &found_count, &found) == BEBOP_RESULT_OK &&
                found && found_count == count,
          "C look up prepared integer key");
      ++visited;
    }
    Check(visited == value.counters.size(), "iterate every integer map entry");
    Check(!counters.Find(2), "missing prepared integer key");
  }

  std::ranges::copy(bytes.subspan(8, 4), bytes.begin() + 16);
  bebop::MapLookupStorage storage;
  auto duplicate =
      sample::SnapshotView::Parse(bytes, bebop::IndexInput(storage));
  Check(!duplicate &&
            duplicate.error().code == bebop::ErrorCode::kDuplicateMapKey,
      "duplicate fixed-width key rejected in C++");
  Bebop_ViewIndexReader reader;
  View_index_test_Snapshot_View c_view;
  Check(View_index_test_Snapshot_view_from_index(c_bytes,
            {.bytes = {}, .trusted = false, .map_lookup = context}, &reader,
            &c_view) == BEBOP_RESULT_MALFORMED,
      "duplicate fixed-width key rejected in C");
  bebop_context_free(context);
}

}  // namespace

namespace fixture {

struct ZeroWidthMessage {
  std::optional<bebop::Array<view_index_test::Marker>> empty_list{};
  std::optional<std::array<view_index_test::Marker, 3>> empty_fixed{};
  std::optional<bebop::Map<std::uint32_t, std::uint32_t>> scores{};
  std::optional<bebop::Array<std::string_view>> labels{};
};

class ZeroWidthMessageView {
 public:
  static bebop::Result<ZeroWidthMessageView> Parse(
      bebop::internal::BorrowedBytes encoded,
      bebop::DecodeOptions options = {}) noexcept;
  static bebop::Result<ZeroWidthMessageView> Parse(
      bebop::internal::BorrowedBytes encoded,
      bebop::IndexInput index) noexcept;

  std::span<const std::byte> encoded() const noexcept {
    return index_.encoded();
  }

  bebop::Result<ZeroWidthMessageView> Index(
      bebop::IndexBuffer& buffer,
      bebop::DecodeOptions options = {}) const noexcept;

  std::optional<bebop::ArrayView<view_index_test::Marker>>
  empty_list() const noexcept {
    auto bytes = index_.Field(1);
    if (!bytes) {
      return std::nullopt;
    }
    return bebop::internal::ViewTraits<
        bebop::Array<view_index_test::Marker>>::FromValidated(*bytes);
  }

  std::optional<bebop::ArrayView<view_index_test::Marker>>
  empty_fixed() const noexcept {
    auto bytes = index_.Field(2);
    if (!bytes) {
      return std::nullopt;
    }
    return bebop::internal::ViewTraits<
        std::array<view_index_test::Marker, 3>>::FromValidated(*bytes);
  }

  std::optional<bebop::MapView<std::uint32_t, std::uint32_t>>
  scores() const noexcept {
    auto bytes = index_.Field(3);
    if (!bytes) {
      return std::nullopt;
    }
    return bebop::internal::MakeView<bebop::Map<std::uint32_t, std::uint32_t>>(
        *bytes,
        view_index_.Child(0, 2, bebop::internal::ViewIndexBlockKind::kRecords));
  }

  std::optional<bebop::ArrayView<std::string_view>> labels() const noexcept {
    auto bytes = index_.Field(4);
    if (!bytes) {
      return std::nullopt;
    }
    return bebop::internal::MakeView<bebop::Array<std::string_view>>(*bytes,
        view_index_.Child(1, 3, bebop::internal::ViewIndexBlockKind::kRecords));
  }

 private:
  explicit ZeroWidthMessageView(bebop::MessageIndex index) : index_(index) {
  }

  bebop::MessageIndex index_;
  bebop::internal::ViewIndexRef view_index_;

  friend struct bebop::internal::ViewTraits<ZeroWidthMessage>;
  friend struct bebop::internal::IndexTraits<ZeroWidthMessage>;
};

}  // namespace fixture

namespace bebop {

template <>
struct Codec<fixture::ZeroWidthMessage> {
  static constexpr bool kRecord = true;
  static constexpr bool kFixed = false;
  static constexpr std::size_t kMinSize = 5;
  static constexpr auto kViewIndexId =
      MakeUInt128(UINT64_C(0x1122334455667788), UINT64_C(0x99aabbccddeeff00));
  static constexpr bool kViewIndexFixed = false;

  static Result<std::size_t> Size(
      const fixture::ZeroWidthMessage& value, internal::Traversal& context) {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    std::size_t size = 0;
    std::array<std::uint8_t, 4> tags{};
    std::size_t count = 0;
    auto r0 = internal::SizeMessageField(
        1, value.empty_list, size, tags.data(), count, context);
    if (!r0) return std::unexpected(r0.error());
    auto r1 = internal::SizeMessageField(
        2, value.empty_fixed, size, tags.data(), count, context);
    if (!r1) return std::unexpected(r1.error());
    auto r2 = internal::SizeMessageField(
        3, value.scores, size, tags.data(), count, context);
    if (!r2) return std::unexpected(r2.error());
    auto r3 = internal::SizeMessageField(
        4, value.labels, size, tags.data(), count, context);
    if (!r3) return std::unexpected(r3.error());
    return MessageSize(size, std::span(tags).first(count));
  }

  static Result<void> Encode(Writer& writer,
      const fixture::ZeroWidthMessage& value,
      internal::Traversal& context) {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    const std::size_t start = writer.position();
    auto prefix = writer.Write(std::uint32_t{0});
    if (!prefix) return prefix;
    std::array<std::uint8_t, 4> tags{};
    std::array<std::uint32_t, 4> offsets{};
    std::size_t count = 0;
    auto r0 = internal::EncodeMessageField(
        writer, start, 1, value.empty_list, tags.data(), offsets.data(), count, context);
    if (!r0) return r0;
    auto r1 = internal::EncodeMessageField(
        writer, start, 2, value.empty_fixed, tags.data(), offsets.data(), count, context);
    if (!r1) return r1;
    auto r2 = internal::EncodeMessageField(
        writer, start, 3, value.scores, tags.data(), offsets.data(), count, context);
    if (!r2) return r2;
    auto r3 = internal::EncodeMessageField(
        writer, start, 4, value.labels, tags.data(), offsets.data(), count, context);
    if (!r3) return r3;
    return FinishMessage(writer,
        start,
        std::span(tags).first(count),
        std::span(offsets).first(count));
  }
};

}  // namespace bebop

namespace bebop::internal {

template <>
struct ViewIndexEncoding<fixture::ZeroWidthMessage> {
  static constexpr bool kMessage = true;
  static constexpr auto kFields = std::tuple{
      ViewIndexField<1, &fixture::ZeroWidthMessage::empty_list>{},
      ViewIndexField<2, &fixture::ZeroWidthMessage::empty_fixed>{},
      ViewIndexField<3, &fixture::ZeroWidthMessage::scores>{},
      ViewIndexField<4, &fixture::ZeroWidthMessage::labels>{},
  };
};

template <>
struct ViewTraits<fixture::ZeroWidthMessage> {
  using Type = fixture::ZeroWidthMessageView;
  static constexpr bool kFixed = false;
  static constexpr std::size_t kFixedSize = 0;
  static constexpr std::size_t kMinSize = 5;
  static constexpr bool kTrivial = false;

  static Result<Type> Read(Reader& reader, Traversal& context) noexcept {
    auto scope = context.Enter();
    if (!scope) return std::unexpected(scope.error());
    const std::size_t start = reader.absolute_position();
    auto index = ReadMessageIndex(reader);
    if (!index) return std::unexpected(index.error());
    auto f0 = ValidateMessageField<Array<view_index_test::Marker>>(
        *index, start, 1, context);
    if (!f0) return std::unexpected(f0.error());
    auto f1 = ValidateMessageField<std::array<view_index_test::Marker, 3>>(
        *index, start, 2, context);
    if (!f1) return std::unexpected(f1.error());
    auto f2 = ValidateMessageField<Map<std::uint32_t, std::uint32_t>>(
        *index, start, 3, context);
    if (!f2) return std::unexpected(f2.error());
    auto f3 = ValidateMessageField<Array<std::string_view>>(
        *index, start, 4, context);
    if (!f3) return std::unexpected(f3.error());
    return Type(*index);
  }

  static Type FromValidated(std::span<const std::byte> encoded) noexcept {
    auto index = MessageIndex::Parse(encoded);
    if (!index) std::unreachable();
    return Type(*index);
  }

  static void SkipTrusted(Reader& reader) noexcept {
    const auto length = ViewTraits<std::uint32_t>::ReadTrusted(reader);
    AdvanceTrusted(reader, length);
  }
};

template <>
struct IndexTraits<fixture::ZeroWidthMessage> {
  static constexpr bool kEnabled = true;
  using Type = fixture::ZeroWidthMessageView;

  static Type Make(
      std::span<const std::byte> encoded, ViewIndexRef index) noexcept {
    auto view = ViewTraits<fixture::ZeroWidthMessage>::FromValidated(encoded);
    view.view_index_ = index;
    return view;
  }

  static Result<void> Push(
      IndexTraversal& machine, Reader& reader, IndexLink link) {
    return machine.stack.Push<RecordIndexFrame<fixture::ZeroWidthMessage>>(
        reader, link);
  }
};

template <>
struct IndexRecordFields<fixture::ZeroWidthMessage> {
  static constexpr bool kMessage = true;
  static constexpr bool kUnion = false;
  static constexpr auto kFields = std::tuple{
      IndexField<1, Array<view_index_test::Marker>, false>{},
      IndexField<2, std::array<view_index_test::Marker, 3>, false>{},
      IndexField<3, Map<std::uint32_t, std::uint32_t>, false>{},
      IndexField<4, Array<std::string_view>, false>{},
  };
};

}  // namespace bebop::internal

namespace fixture {

bebop::Result<ZeroWidthMessageView> ZeroWidthMessageView::Parse(
    bebop::internal::BorrowedBytes encoded,
    bebop::DecodeOptions options) noexcept {
  return bebop::ParseView<ZeroWidthMessage>(encoded, options);
}

bebop::Result<ZeroWidthMessageView> ZeroWidthMessageView::Parse(
    bebop::internal::BorrowedBytes encoded,
    bebop::IndexInput index) noexcept {
  return bebop::ParseView<ZeroWidthMessage>(encoded, index);
}

bebop::Result<ZeroWidthMessageView> ZeroWidthMessageView::Index(
    bebop::IndexBuffer& buffer, bebop::DecodeOptions options) const noexcept {
  return bebop::internal::IndexView<ZeroWidthMessage>(*this, buffer, options);
}

}  // namespace fixture

namespace {

void CheckZeroWidthMessageSlots() {
  using fixture::ZeroWidthMessage;
  using fixture::ZeroWidthMessageView;
  static_assert(bebop::internal::ViewTraits<view_index_test::Marker>::kFixed);
  static_assert(
      bebop::internal::ViewTraits<view_index_test::Marker>::kFixedSize == 0);
  static_assert(bebop::internal::ViewTraits<view_index_test::Marker>::kTrivial);
  static_assert(!bebop::internal::IndexTraits<
                bebop::Array<view_index_test::Marker>>::kEnabled);
  static_assert(!bebop::internal::IndexTraits<
                std::array<view_index_test::Marker, 3>>::kEnabled);

  ArenaFixture fixture;
  ZeroWidthMessage msg;
  const std::array<view_index_test::Marker, 4> markers{};
  msg.empty_list = bebop::Array<view_index_test::Marker>(markers);
  msg.empty_fixed = std::array<view_index_test::Marker, 3>{};
  msg.scores = fixture.MakeMap<bebop::Map<std::uint32_t, std::uint32_t>>(
      {{42, 99}, {7, 11}});
  msg.labels = fixture.MakeArray<std::string_view>({"alpha", "beta", "gamma"});

  std::array<std::byte, 512> payload;
  std::array<std::byte, 512> index;
  auto written = bebop::EncodeTo(msg, payload, bebop::IndexOutput(index));
  Check(written.has_value(), "encode ZeroWidthMessage");
  const auto bytes = std::span(payload).first(written->payload);
  const auto metadata = std::span(index).first(written->index);

  auto verify = [](const ZeroWidthMessageView& view, std::string_view mode) {
    Check(view.empty_list() && view.empty_list()->size() == 4 &&
              view.empty_list()->At(3).has_value() &&
              !view.empty_list()->At(4).has_value(),
        mode);
    Check(view.empty_fixed() && view.empty_fixed()->size() == 3 &&
              view.empty_fixed()->At(2).has_value() &&
              !view.empty_fixed()->At(3).has_value(),
        mode);
    Check(view.scores() && view.scores()->Find(42) == 99 &&
              view.scores()->Find(7) == 11 && !view.scores()->Find(1),
        mode);
    Check(view.labels() && view.labels()->size() == 3 &&
              view.labels()->At(0) == "alpha" &&
              view.labels()->At(1) == "beta" &&
              view.labels()->At(2) == "gamma",
        mode);
  };

  auto plain = ZeroWidthMessageView::Parse(bytes);
  Check(plain.has_value(), "parse plain ZeroWidthMessage");
  verify(*plain, "plain ZeroWidthMessage");

  std::array<std::size_t, 128> words;
  bebop::IndexBuffer local(words);
  auto indexed = plain->Index(local);
  Check(indexed.has_value(), "local index ZeroWidthMessage");
  verify(*indexed, "local indexed ZeroWidthMessage");

  bebop::MapLookupStorage lookup;
  auto prepared = ZeroWidthMessageView::Parse(bytes, bebop::IndexInput(lookup));
  Check(prepared.has_value(), "payload-only prepared ZeroWidthMessage");
  verify(*prepared, "payload-only prepared ZeroWidthMessage");

  auto portable =
      ZeroWidthMessageView::Parse(bytes, bebop::IndexInput(metadata));
  Check(portable.has_value(), "portable ZeroWidthMessage");
  verify(*portable, "portable ZeroWidthMessage");

  lookup.Reset();
  auto portable_prepared_input = bebop::IndexInput(metadata);
  portable_prepared_input.map_lookup = &lookup;
  auto portable_prepared =
      ZeroWidthMessageView::Parse(bytes, portable_prepared_input);
  Check(portable_prepared.has_value(), "portable prepared ZeroWidthMessage");
  verify(*portable_prepared, "portable prepared ZeroWidthMessage");
}

}  // namespace

int main() {
  ArenaFixture decoded_storage;
  namespace sample = view_index_test;

  sample::Scene scene;
  scene.tick = 123;
  scene.snapshot.emplace();
  auto& snapshot = *scene.snapshot;
  sample::Entity hero;
  hero.id = 7;
  hero.name = "hero";
  hero.tags = decoded_storage.MakeArray<std::string_view>({"red", "", "blue"});
  snapshot.entities = decoded_storage.MakeArray<sample::Entity>({hero});
  snapshot.counters = decoded_storage.MakeMap<decltype(snapshot.counters)>(
      {{-9, 47}, {0, 90}, {15, 53}});
  snapshot.names = decoded_storage.MakeMap<decltype(snapshot.names)>(
      {{"cat", 19}, {"\xee\x80\x80", 1}, {"\xf0\x90\x80\x80", 2}});
  snapshot.by_name =
      decoded_storage.MakeMap<decltype(snapshot.by_name)>({{"hero", hero}});
  sample::Envelope envelope;
  envelope.value = scene;

  std::array<std::byte, 2048> payload;
  std::array<std::byte, 2048> index;
  auto encoded = bebop::EncodeTo(envelope, payload, bebop::IndexOutput(index));
  Check(encoded.has_value(), "encode C++ index");
  const auto bytes = std::span(payload).first(encoded->payload);
  const auto metadata = std::span(index).first(encoded->index);
  auto decoded = bebop::Decode<sample::Envelope>(bytes, decoded_storage.arena);
  Check(decoded && std::get<sample::Scene>(decoded->value) == scene,
      "ordinary decode");

  auto schema =
      bebop::Decode<bebop::ViewIndex>(metadata, decoded_storage.arena);
  Check(schema && schema->payload_size() == bytes.size(),
      "read with the built-in schema");
  auto canonical = bebop::Encode(*schema);
  Check(canonical && std::ranges::equal(*canonical, metadata),
      "schema re-encode");

  {
    bebop::MapLookupStorage lookup;
    auto view = sample::EnvelopeView::Parse(bytes, bebop::IndexInput(lookup));
    Check(view.has_value(), "C++ prepare without sidecar");
    auto nested = std::get<sample::SceneView>(view->value()).snapshot();
    Check(nested->names().Find("cat") == 19, "C++ local string lookup");
    Check(nested->counters().Find(-9) == 47, "C++ local integer lookup");
    Check(nested->by_name().Find("hero")->tags().At(2) == "blue",
        "C++ local nested values");
  }

  for (auto validation : {bebop::ViewIndexValidation::kChecked,
           bebop::ViewIndexValidation::kTrusted}) {
    auto view = sample::EnvelopeView::Parse(
        bytes, bebop::IndexInput(metadata, validation));
    Check(view.has_value(), "open C++ index");
    auto visible = std::get<sample::SceneView>(view->value()).snapshot();
    Check(visible.has_value(), "nested message field");
    Check(visible->entities().At(0)->tags().At(2) == "blue",
        "nested array indexing");
    Check(visible->counters().Find(-9) == 47, "signed integer fence");
    Check(visible->counters().Find(15) == 53, "partial fence group");
    Check(!visible->counters().Find(-10), "missing integer key");
    Check(visible->names().Find("\xf0\x90\x80\x80") == 2, "UTF-8 map ordering");
    Check(visible->by_name().Find("hero")->tags().At(1) == "",
        "nested map value");
    bebop::MapLookupStorage lookup;
    auto input = bebop::IndexInput(metadata, validation);
    input.map_lookup = &lookup;
    auto prepared = sample::EnvelopeView::Parse(bytes, input);
    Check(prepared.has_value(), "open C++ hash lookups");
    auto nested = std::get<sample::SceneView>(prepared->value()).snapshot();
    Check(nested->counters().Find(-9) == 47, "prepared signed key");
    Check(!nested->counters().Find(-10), "prepared missing key");
    Check(nested->names().Find("cat") == 19, "prepared string key");
    Check(nested->by_name().Find("hero")->tags().At(2) == "blue",
        "prepared value view keeps its index");
  }

  {
    const auto trusted =
        bebop::IndexInput(metadata, bebop::ViewIndexValidation::kTrusted);
    const auto depth =
        sample::EnvelopeView::Parse(bytes, trusted, {.max_depth = 1});
    Check(!depth, "trusted open honors depth limit");
    const auto elements =
        sample::EnvelopeView::Parse(bytes, trusted, {.max_elements = 1});
    Check(!elements, "trusted open honors collection limit");

    std::array<std::byte, 4096> workspace;
    bebop::MapLookupStorage lookup(workspace);
    for (int run = 0; run < 100; ++run) {
      auto input = bebop::IndexInput(lookup);
      if (run % 2 == 0) {
        input = trusted;
        input.map_lookup = &lookup;
      }
      {
        auto reopened = sample::EnvelopeView::Parse(bytes, input);
        Check(reopened.has_value(), "reuse fixed map lookup storage");
        auto nested = std::get<sample::SceneView>(reopened->value()).snapshot();
        Check(nested->names().Find("cat") == 19, "find key after reset");
      }
      lookup.Reset();
    }
  }

  Bebop_Context* context = bebop_context_new(nullptr);
  Bebop_Writer* c_payload = bebop_context_writer(context, 16);
  Bebop_Writer* c_metadata = bebop_context_writer(context, 16);
  std::array<Bebop_String, 3> tags{
      bebop_string("red"), bebop_string(""), bebop_string("blue")};
  View_index_test_Entity c_entity{};
  c_entity.id = 7;
  c_entity.name = bebop_string("hero");
  c_entity.tags.data = tags.data();
  c_entity.tags.length = tags.size();
  View_index_test_Envelope c_value{};
  c_value.discriminator = VIEW_INDEX_TEST_ENVELOPE_CURRENT;
  auto& c_scene = c_value.current;
  BEBOP_SET(c_scene.tick, UINT64_C(123));
  c_scene.snapshot.has_value = true;
  auto& c_snapshot = c_scene.snapshot.value;
  c_snapshot.entities.data = &c_entity;
  c_snapshot.entities.length = 1;
  bebop_map_init(&c_snapshot.counters, context, BEBOP_MAP_KEY_I32);
  std::array<std::int32_t, 3> keys{15, -9, 0};
  std::array<std::uint32_t, 3> values{53, 47, 90};
  for (std::size_t row = 0; row < keys.size(); ++row) {
    Check(bebop_map_set(&c_snapshot.counters, &keys[row], &values[row]),
        "C insert integer");
  }
  bebop_map_init(&c_snapshot.names, context, BEBOP_MAP_KEY_STRING);
  std::array<Bebop_String, 3> names{bebop_string("\xf0\x90\x80\x80"),
      bebop_string("cat"),
      bebop_string("\xee\x80\x80")};
  std::array<std::uint32_t, 3> named{2, 19, 1};
  for (std::size_t row = 0; row < names.size(); ++row) {
    Check(bebop_map_set(&c_snapshot.names, &names[row], &named[row]),
        "C insert string");
  }
  bebop_map_init(&c_snapshot.by_name, context, BEBOP_MAP_KEY_STRING);
  Check(bebop_map_set(&c_snapshot.by_name, &c_entity.name, &c_entity),
      "C insert record");
  Check(View_index_test_Envelope_encode_to(c_payload, &c_value, c_metadata) ==
            BEBOP_RESULT_OK,
      "encode C index");
  Check(std::ranges::equal(bytes, Bytes(bebop_writer_view(c_payload))),
      "C and C++ payload bytes");
  Check(std::ranges::equal(metadata, Bytes(bebop_writer_view(c_metadata))),
      "C and C++ index bytes");

  for (bool trusted : {false, true}) {
    Bebop_ViewIndexReader state{};
    View_index_test_Envelope_View wrapper{};
    Check(View_index_test_Envelope_view_from_index(
              bebop_view(bytes.data(), bytes.size()),
              {bebop_view(metadata.data(), metadata.size()), trusted, context},
              &state,
              &wrapper) == BEBOP_RESULT_OK,
        "C open index");
    const auto indexed = View_index_test_Scene_snapshot(
        View_index_test_Envelope_current(wrapper));
    auto view = View_index_test_Snapshot_counters(indexed);
    std::uint32_t value = 0;
    bool found = false;
    Check(View_index_test_Snapshot_counters_find(view, -9, &value, &found) ==
                  BEBOP_RESULT_OK &&
              found && value == 47,
        "C fenced lookup");
  }
  View_index_test_Envelope_View local{};
  Bebop_ViewIndexReader local_state{};
  Check(View_index_test_Envelope_view_from_index(
            bebop_view(bytes.data(), bytes.size()),
            {{nullptr, 0}, false, context},
            &local_state,
            &local) == BEBOP_RESULT_OK,
      "C prepare without sidecar");
  const auto local_snapshot =
      View_index_test_Scene_snapshot(View_index_test_Envelope_current(local));
  const auto local_names = View_index_test_Snapshot_names(local_snapshot);
  std::uint32_t local_value = 0;
  bool local_found = false;
  Check(View_index_test_Snapshot_names_find(
            local_names, bebop_string("cat"), &local_value, &local_found) ==
                BEBOP_RESULT_OK &&
            local_found && local_value == 19,
      "C lookup without sidecar");
  bebop_writer_reset(c_payload);
  bebop_writer_reset(c_metadata);
  Check(View_index_test_Envelope_encode_to(c_payload, &c_value, c_metadata) ==
            BEBOP_RESULT_OK,
      "reuse C writers");
  Check(std::ranges::equal(metadata, Bytes(bebop_writer_view(c_metadata))),
      "reused index");
  bebop_context_free(context);

  Check(!sample::EnvelopeView::Parse(
            bytes, bebop::IndexInput(metadata.first(27))),
      "short index rejected");
  {
    bebop::MapLookupStorage empty_lookup;
    std::vector<std::byte> empty_index;
    auto empty_input = bebop::IndexInput(empty_index);
    empty_input.map_lookup = &empty_lookup;
    Check(empty_input.has_index(), "empty vector IndexInput marks has_index");
    auto rejected = sample::EnvelopeView::Parse(bytes, empty_input);
    Check(!rejected && rejected.error().code == bebop::ErrorCode::kInvalidMessage,
        "empty index buffer with map_lookup is rejected");

    auto null_span = bebop::IndexInput(std::span<const std::byte>{});
    null_span.map_lookup = &empty_lookup;
    auto rejected_span = sample::EnvelopeView::Parse(bytes, null_span);
    Check(!rejected_span &&
              rejected_span.error().code == bebop::ErrorCode::kInvalidMessage,
        "empty span IndexInput with map_lookup is rejected");
  }
  {
    // Verify message trailing sentinel row validation in IndexValidationFrame.
    // Block 0 (at offset 28) is Envelope union (9 + 2*8 = 25 bytes -> ends at 53).
    // Block 1 (at offset 53) is Scene message (9 + 3*8 = 33 bytes; row 2 is sentinel).
    const std::size_t scene_sentinel = 53 + 9 + 2 * 8;
    std::vector<std::byte> bad_sentinel(metadata.begin(), metadata.end());
    bad_sentinel[scene_sentinel] ^= std::byte{1};
    auto bad_end = sample::EnvelopeView::Parse(
        bytes, bebop::IndexInput(bad_sentinel));
    Check(!bad_end && bad_end.error().code == bebop::ErrorCode::kInvalidMessage,
        "corrupted message sentinel offset rejected");

    std::vector<std::byte> bad_child(metadata.begin(), metadata.end());
    bad_child[scene_sentinel + 4] ^= std::byte{1};
    auto bad_link =
        sample::EnvelopeView::Parse(bytes, bebop::IndexInput(bad_child));
    Check(!bad_link && bad_link.error().code == bebop::ErrorCode::kInvalidMessage,
        "corrupted message sentinel child link rejected");
  }
  {
    // Verify IndexValidation::Visit reports packet-relative error offset.
    const auto hero_pos =
        std::string_view(reinterpret_cast<const char*>(bytes.data()),
            bytes.size())
            .find("hero");
    Check(hero_pos != std::string_view::npos && hero_pos > 10,
        "locate hero string in payload");
    const std::size_t terminator_offset = hero_pos + 4;
    std::vector<std::byte> bad_payload(bytes.begin(), bytes.end());
    bad_payload[terminator_offset] = std::byte{1};
    auto bad_str = sample::EnvelopeView::Parse(
        bad_payload, bebop::IndexInput(metadata));
    Check(!bad_str &&
              bad_str.error() ==
                  bebop::Error{bebop::ErrorCode::kInvalidString,
                      terminator_offset},
        "packet-relative error offset in IndexValidation::Visit");
  }
  {
    // Verify IndexValidationFrame::Start reports packet-relative offset on
    // malformed nested message (Scene starts at offset 5 inside Envelope).
    const std::size_t scene_control_offset = bytes.size() - 1;
    std::vector<std::byte> bad_scene(bytes.begin(), bytes.end());
    bad_scene[scene_control_offset] = std::byte{0xff};
    auto bad_msg = sample::EnvelopeView::Parse(
        bad_scene, bebop::IndexInput(metadata));
    Check(!bad_msg &&
              bad_msg.error() ==
                  bebop::Error{bebop::ErrorCode::kInvalidMessage,
                      scene_control_offset},
        "packet-relative error offset for nested MessageIndex::Parse");

    // Verify IndexValidationFrame::Start reports packet-relative offset on
    // truncated nested sequence length prefix (Snapshot block starts at 86;
    // row 0 offset is entities start at byte 95, row 1 offset is at byte 103).
    const std::size_t entities_start =
        bebop::internal::LoadOffset(metadata.data() + 95, 4);
    Check(entities_start > 5, "nested entities start offset is non-zero");
    std::vector<std::byte> short_slice(metadata.begin(), metadata.end());
    const auto truncated_end = static_cast<std::uint32_t>(entities_start + 2);
    std::memcpy(short_slice.data() + 103, &truncated_end, 4);
    auto bad_len = sample::EnvelopeView::Parse(
        bytes, bebop::IndexInput(short_slice));
    Check(!bad_len &&
              bad_len.error() ==
                  bebop::Error{bebop::ErrorCode::kTruncated, entities_start},
        "packet-relative error offset for nested sequence length");
  }
  index[0] ^= std::byte{1};
  Check(!sample::EnvelopeView::Parse(bytes, bebop::IndexInput(metadata)),
      "schema ID rejected");
  CheckZeroWidthValues();
  CheckZeroWidthMessageSlots();
  CheckIntegerMap();
}
