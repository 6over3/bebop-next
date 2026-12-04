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
    Bebop_ViewIndexInput c_input{.map_lookup = context};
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
  Check(View_index_test_Snapshot_view_from_index(
            c_bytes, {.map_lookup = context}, &reader, &c_view) ==
            BEBOP_RESULT_MALFORMED,
      "duplicate fixed-width key rejected in C");
  bebop_context_free(context);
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
  index[0] ^= std::byte{1};
  Check(!sample::EnvelopeView::Parse(bytes, bebop::IndexInput(metadata)),
      "schema ID rejected");
  CheckZeroWidthValues();
  CheckIntegerMap();
}
