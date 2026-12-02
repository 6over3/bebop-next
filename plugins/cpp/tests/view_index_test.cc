#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string_view>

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
  source.values.resize(3);
  source.by_id.try_emplace(13);
  std::array<std::byte, 128> payload;
  std::array<std::byte, 128> index;
  const auto written =
      bebop::EncodeTo(source, payload, bebop::ViewIndexOutput(index));
  Check(written.has_value(), "encode zero-width values");
  const auto bytes = std::span(payload).first(written->payload);
  const auto metadata = std::span(index).first(written->index);
  auto reader = view_index_test::ZeroWidthValuesView::Parse(
      bytes, bebop::ViewIndexInput(metadata));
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

}  // namespace

int main() {
  namespace sample = view_index_test;

  sample::Scene scene;
  scene.tick = 123;
  scene.snapshot.emplace();
  auto& snapshot = *scene.snapshot;
  sample::Entity hero;
  hero.id = 7;
  hero.name = "hero";
  hero.tags = {"red", "", "blue"};
  snapshot.entities.push_back(hero);
  snapshot.counters.emplace(-9, 47);
  snapshot.counters.emplace(0, 90);
  snapshot.counters.emplace(15, 53);
  snapshot.names.emplace("cat", 19);
  snapshot.names.emplace("\xee\x80\x80", 1);
  snapshot.names.emplace("\xf0\x90\x80\x80", 2);
  snapshot.by_name.emplace("hero", hero);
  sample::Envelope envelope;
  envelope.value = scene;

  std::array<std::byte, 2048> payload;
  std::array<std::byte, 2048> index;
  auto encoded =
      bebop::EncodeTo(envelope, payload, bebop::ViewIndexOutput(index));
  Check(encoded.has_value(), "encode C++ index");
  const auto bytes = std::span(payload).first(encoded->payload);
  const auto metadata = std::span(index).first(encoded->index);
  auto decoded = bebop::Decode<sample::Envelope>(bytes);
  Check(decoded && std::get<sample::Scene>(decoded->value) == scene,
      "ordinary decode");

  auto schema = bebop::Decode<bebop::ViewIndex>(metadata);
  Check(schema && schema->payload_size() == bytes.size(),
      "read with the built-in schema");
  auto canonical = bebop::Encode(*schema);
  Check(canonical && std::ranges::equal(*canonical, metadata),
      "schema re-encode");

  for (auto validation : {bebop::ViewIndexValidation::kChecked,
           bebop::ViewIndexValidation::kTrusted}) {
    auto view = sample::EnvelopeView::Parse(
        bytes, bebop::ViewIndexInput(metadata, validation));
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
              {bebop_view(metadata.data(), metadata.size()), trusted},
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
  bebop_writer_reset(c_payload);
  bebop_writer_reset(c_metadata);
  Check(View_index_test_Envelope_encode_to(c_payload, &c_value, c_metadata) ==
            BEBOP_RESULT_OK,
      "reuse C writers");
  Check(std::ranges::equal(metadata, Bytes(bebop_writer_view(c_metadata))),
      "reused index");
  bebop_context_free(context);

  Check(!sample::EnvelopeView::Parse(
            bytes, bebop::ViewIndexInput(metadata.first(27))),
      "short index rejected");
  index[0] ^= std::byte{1};
  Check(!sample::EnvelopeView::Parse(bytes, bebop::ViewIndexInput(metadata)),
      "schema ID rejected");
  CheckZeroWidthValues();
}
