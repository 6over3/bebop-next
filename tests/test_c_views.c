#include <stdlib.h>
#include <string.h>

#include "bebop_wire_codegen.h"
#include "unity.h"
#include "views.bb.h"

void setUp(void) {}

void tearDown(void) {}

static void assert_str(Bebop_String actual, const char* expected)
{
  TEST_ASSERT_EQUAL(strlen(expected), actual.length);
  TEST_ASSERT_EQUAL_MEMORY(expected, actual.data, actual.length);
}

static void* test_alloc(void* pointer, size_t old_size, size_t new_size, void* context)
{
  (void)old_size;
  (void)context;
  if (new_size == 0) {
    free(pointer);
    return NULL;
  }
  return realloc(pointer, new_size);
}

static void test_composed_aggregate_views(void)
{
  Bebop_ContextOptions options = bebop_context_options();
  options.arena_options.allocator.alloc = test_alloc;
  Bebop_Context* ctx = bebop_context_new(&options);
  TEST_ASSERT_NOT_NULL(ctx);

  Point origin = {.label = bebop_string("origin"), .x = 42};
  Payload payload = {.discriminator = PAYLOAD_POINT};
  payload.point = (Point) {.label = bebop_string("union point"), .x = 7};

  Child child = {0};
  BEBOP_SET(child.value, bebop_string("nested child"));

  Child children_data[2] = {0};
  BEBOP_SET(children_data[0].value, bebop_string("first"));
  BEBOP_SET(children_data[1].value, bebop_string("second"));
  Child_Array children = {.data = children_data, .length = 2, .capacity = 0};

  Bebop_String lookup_key = bebop_string("answer");
  Child lookup_value = {0};
  BEBOP_SET(lookup_value.value, bebop_string("mapped child"));
  Bebop_Map lookup = {0};
  BEBOP_MAP_INIT(&lookup, ctx, Bebop_String);
  TEST_ASSERT_TRUE(bebop_map_set(&lookup, &lookup_key, &lookup_value));

  Envelope envelope = {0};
  BEBOP_SET(envelope.origin, origin);
  BEBOP_SET(envelope.payload, &payload);
  BEBOP_SET(envelope.children, children);
  BEBOP_SET(envelope.child, &child);
  BEBOP_SET(envelope.lookup, lookup);

  Bebop_Writer* writer;
  writer = bebop_context_writer(ctx, 0);
  TEST_ASSERT_NOT_NULL(writer);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_encode(writer, &envelope));
  const Bebop_View encoded = bebop_writer_view(writer);
  Envelope_View view;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_view(encoded, &view));
  TEST_ASSERT_TRUE(Envelope_has_origin(view));
  const Point_View origin_view = Envelope_origin(view);
  TEST_ASSERT_EQUAL_INT32(42, Point_x(origin_view));
  assert_str(Point_label(origin_view), "origin");

  TEST_ASSERT_TRUE(Envelope_has_payload(view));
  const Payload_View payload_view = Envelope_payload(view);
  TEST_ASSERT_EQUAL(PAYLOAD_POINT, Payload_discriminator(payload_view));
  TEST_ASSERT_TRUE(Payload_has_point(payload_view));
  TEST_ASSERT_FALSE(Payload_has_child(payload_view));
  const Point_View union_point = Payload_point(payload_view);
  TEST_ASSERT_EQUAL_INT32(7, Point_x(union_point));
  assert_str(Point_label(union_point), "union point");

  TEST_ASSERT_TRUE(Envelope_has_children(view));
  TEST_ASSERT_EQUAL_UINT32(2, Envelope_children(view).count);
  Bebop_SequenceView child_views = Envelope_children(view);
  size_t child_offsets[3];
  TEST_ASSERT_NULL(child_views.offsets);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_INVALID, Envelope_children_index(&child_views, child_offsets, 2));
  TEST_ASSERT_NULL(child_views.offsets);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_children_index(&child_views, child_offsets, 3));
  TEST_ASSERT_EQUAL_PTR(child_offsets, child_views.offsets);
  TEST_ASSERT_EQUAL_UINT64(0, child_offsets[0]);
  TEST_ASSERT_EQUAL_UINT64(child_views.elements.length, child_offsets[2]);
  Bebop_ViewIterator child_iterator = Envelope_children_iter(child_views);
  Child_View child_view;
  TEST_ASSERT_TRUE(Envelope_children_next(&child_iterator, &child_view));
  assert_str(Child_value(child_view), "first");
  TEST_ASSERT_TRUE(Envelope_children_next(&child_iterator, &child_view));
  assert_str(Child_value(child_view), "second");
  TEST_ASSERT_FALSE(Envelope_children_next(&child_iterator, &child_view));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, child_iterator.result);
  TEST_ASSERT_EQUAL_UINT32(0, child_iterator.remaining_count);

  Bebop_ViewIterator malformed_children = Envelope_children_iter(child_views);
  malformed_children.remaining.length = 1;
  TEST_ASSERT_FALSE(Envelope_children_next(&malformed_children, &child_view));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_MALFORMED, malformed_children.result);
  TEST_ASSERT_EQUAL_UINT32(2, malformed_children.remaining_count);

  assert_str(Child_value(Envelope_children_at(child_views, 1)), "second");
  const size_t second_offset = child_offsets[1];
  child_offsets[1] = child_offsets[2] + 1;
  TEST_ASSERT_NULL(Envelope_children_at(child_views, 1).data);
  child_offsets[1] = second_offset;

  TEST_ASSERT_TRUE(Envelope_has_child(view));
  assert_str(Child_value(Envelope_child(view)), "nested child");

  TEST_ASSERT_TRUE(Envelope_has_lookup(view));
  TEST_ASSERT_EQUAL_UINT32(1, Envelope_lookup(view).count);
  Bebop_MapView lookup_view = Envelope_lookup(view);
  size_t map_offsets[2];
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_lookup_index(&lookup_view, map_offsets, 2));
  TEST_ASSERT_EQUAL_PTR(map_offsets, lookup_view.offsets);
  TEST_ASSERT_EQUAL_UINT64(lookup_view.entries.length, map_offsets[1]);
  assert_str(Envelope_lookup_at(lookup_view, 0).key, "answer");
  Bebop_ViewIterator entries = Envelope_lookup_iter(lookup_view);
  Envelope_lookup_entry entry;
  TEST_ASSERT_TRUE(Envelope_lookup_next(&entries, &entry));
  assert_str(entry.key, "answer");
  assert_str(Child_value(entry.value), "mapped child");
  TEST_ASSERT_FALSE(Envelope_lookup_next(&entries, &entry));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, entries.result);

  Bebop_ViewIterator invalid_iterator = Envelope_lookup_iter(lookup_view);
  TEST_ASSERT_FALSE(Envelope_lookup_next(NULL, &entry));
  TEST_ASSERT_FALSE(Envelope_lookup_next(&invalid_iterator, NULL));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_NULL, invalid_iterator.result);

  Envelope decoded = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_decode(ctx, encoded, &decoded));
  TEST_ASSERT_TRUE(BEBOP_HAS_VALUE(decoded.origin));
  TEST_ASSERT_EQUAL_INT32(42, decoded.origin.value.x);
  TEST_ASSERT_TRUE(BEBOP_HAS_VALUE(decoded.payload));
  TEST_ASSERT_EQUAL(PAYLOAD_POINT, decoded.payload.value->discriminator);
  TEST_ASSERT_TRUE(BEBOP_HAS_VALUE(decoded.children));
  TEST_ASSERT_EQUAL(2, decoded.children.value.length);
  TEST_ASSERT_TRUE(BEBOP_HAS_VALUE(decoded.child));
  assert_str(decoded.child.value->value.value, "nested child");
  TEST_ASSERT_TRUE(BEBOP_HAS_VALUE(decoded.lookup));
  const Child* decoded_lookup = bebop_map_get(&decoded.lookup.value, &lookup_key);
  TEST_ASSERT_NOT_NULL(decoded_lookup);
  assert_str(decoded_lookup->value.value, "mapped child");

  bebop_context_free(ctx);
}

static void test_fixed_record_wire_bytes(void)
{
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);
  Bebop_Writer* writer = bebop_context_writer(ctx, 0);
  TEST_ASSERT_NOT_NULL(writer);
  const FixedRecord source = {
      .id = UINT64_C(0x0807060504030201),
      .samples = {1.0f, -2.0f, 0.5f},
      .enabled = true,
      .state = STATE_ACTIVE,
  };
  const uint8_t expected[] = {
      1, 2, 3, 4, 5, 6, 7, 8,
      0, 0, 0x80, 0x3f, 0, 0, 0, 0xc0, 0, 0, 0, 0x3f,
      1, 1, 0,
  };
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_byte(writer, 0xaa));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, FixedRecord_encode(writer, &source));
  const Bebop_View encoded = bebop_writer_view(writer);
  TEST_ASSERT_EQUAL_UINT64(sizeof(expected) + 1, encoded.length);
  TEST_ASSERT_EQUAL_UINT8(0xaa, encoded.data[0]);
  TEST_ASSERT_EQUAL_MEMORY(expected, encoded.data + 1, sizeof(expected));

  FixedRecord decoded = {0};
  for (size_t length = 0; length < sizeof(expected); ++length) {
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_MALFORMED, FixedRecord_decode(ctx, bebop_view(encoded.data + 1, length), &decoded)
    );
  }
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK, FixedRecord_decode(ctx, bebop_view(encoded.data + 1, sizeof(expected)), &decoded)
  );
  TEST_ASSERT_EQUAL_UINT64(source.id, decoded.id);
  TEST_ASSERT_EQUAL_FLOAT_ARRAY(source.samples, decoded.samples, 3);
  TEST_ASSERT_TRUE(decoded.enabled);
  TEST_ASSERT_EQUAL(STATE_ACTIVE, decoded.state);
  bebop_context_free(ctx);
}

static void test_fixed_collection_views(void)
{
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);
  FixedRecord records[2] = {
      {.id = 1, .samples = {1, 2, 3}, .enabled = true, .state = STATE_ACTIVE},
      {.id = 2, .samples = {4, 5, 6}, .enabled = false, .state = STATE_IDLE},
  };
  uint32_t values[3] = {7, 8, 9};
  const FixedCollections source = {
      .records = {.data = records, .length = 2},
      .samples = {10, 11, 12, 13},
      .values = {.data = values, .length = 3},
  };
  Bebop_Writer* writer = bebop_context_writer(ctx, 0);
  TEST_ASSERT_NOT_NULL(writer);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, FixedCollections_encode(writer, &source));
  const Bebop_View encoded = bebop_writer_view(writer);
  FixedCollections_View view;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, FixedCollections_view(encoded, &view));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_NULL, FixedCollections_view(encoded, NULL));
  Bebop_SequenceView record_views = FixedCollections_records(view);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, FixedCollections_records_index(&record_views, NULL, 0));
  TEST_ASSERT_NULL(record_views.offsets);
  const FixedRecord_View record = FixedCollections_records_at(record_views, 1);
  TEST_ASSERT_EQUAL_UINT64(2, FixedRecord_id(record));
  TEST_ASSERT_EQUAL_FLOAT(6, FixedRecord_samples_at(FixedRecord_samples(record), 2));
  TEST_ASSERT_FALSE(FixedRecord_enabled(record));
  TEST_ASSERT_EQUAL(STATE_IDLE, FixedRecord_state(record));
  TEST_ASSERT_EQUAL_FLOAT(13, FixedCollections_samples_at(FixedCollections_samples(view), 3));
  TEST_ASSERT_EQUAL_UINT32(9, FixedCollections_values_at(FixedCollections_values(view), 2));
  for (size_t length = 0; length < encoded.length; ++length) {
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_MALFORMED, FixedCollections_view(bebop_view(encoded.data, length), &view)
    );
  }

  uint8_t invalid[256];
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(invalid), encoded.length);
  memcpy(invalid, encoded.data, encoded.length);
  memset(invalid, 0xff, 4);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, FixedCollections_view(bebop_view(invalid, encoded.length), &view)
  );
  TEST_ASSERT_EQUAL_PTR(encoded.data, view.data);
  TEST_ASSERT_EQUAL_UINT64(encoded.length, view.length);
  bebop_context_free(ctx);
}

static void test_map_view_indexes(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  Bebop_Writer* writer = bebop_context_writer(context, 0);
  TEST_ASSERT_NOT_NULL(writer);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, 2));
  for (uint32_t i = 1; i <= 2; ++i) {
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, i));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u64(writer, i * 100));
  }
  const char* keys[] = {"a", "longer key", "last"};
  const char* values[] = {"first", "second value", "third"};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, 3));
  for (size_t i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_string(writer, bebop_string(keys[i])));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_string(writer, bebop_string(values[i])));
  }
  const Bebop_View encoded = bebop_writer_view(writer);
  MapCollections_View view;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, MapCollections_view(encoded, &view));
  Bebop_MapView fixed = MapCollections_fixed(view);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, MapCollections_fixed_index(&fixed, NULL, 0));
  TEST_ASSERT_NULL(fixed.offsets);
  const MapCollections_fixed_entry entry = MapCollections_fixed_at(fixed, 1);
  TEST_ASSERT_EQUAL_UINT32(2, entry.key);
  TEST_ASSERT_EQUAL_UINT64(200, entry.value);

  Bebop_MapView variable = MapCollections_variable(view);
  assert_str(MapCollections_variable_at(variable, 2).value, "third");
  size_t offsets[4];
  TEST_ASSERT_EQUAL(BEBOP_RESULT_INVALID, MapCollections_variable_index(&variable, offsets, 3));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, MapCollections_variable_index(&variable, offsets, 4));
  for (uint32_t i = 0; i < 3; ++i) {
    const MapCollections_variable_entry value = MapCollections_variable_at(variable, i);
    assert_str(value.key, keys[i]);
    assert_str(value.value, values[i]);
  }
  TEST_ASSERT_EQUAL_PTR(offsets, variable.offsets);
  offsets[3] = variable.entries.length + 1;
  TEST_ASSERT_NULL(MapCollections_variable_at(variable, 2).key.data);

  Bebop_ViewIndexReader storage;
  const Bebop_ViewIndexInput options = {.map_lookup = context};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK, MapCollections_view_from_index(encoded, options, &storage, &view)
  );
  variable = MapCollections_variable(view);
  Bebop_String found = {0};
  bool present = false;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      MapCollections_variable_find(variable, bebop_string("last"), &found, &present)
  );
  TEST_ASSERT_TRUE(present);
  assert_str(found, "third");
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      MapCollections_variable_find(variable, bebop_string("missing"), &found, &present)
  );
  TEST_ASSERT_FALSE(present);

  Bebop_Writer* duplicate = bebop_context_writer(context, 0);
  TEST_ASSERT_NOT_NULL(duplicate);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(duplicate, 0));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(duplicate, 2));
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, bebop_writer_write_string(duplicate, bebop_string(keys[0]))
    );
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, bebop_writer_write_string(duplicate, bebop_string(values[i]))
    );
  }
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      MapCollections_view_from_index(bebop_writer_view(duplicate), options, &storage, &view)
  );
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK, MapCollections_view_from_index(encoded, options, &storage, &view)
  );

  MapCollections decoded = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, MapCollections_decode(context, encoded, &decoded));
  Bebop_Writer* sorted = bebop_context_writer(context, 0);
  Bebop_Writer* metadata = bebop_context_writer(context, 0);
  TEST_ASSERT_NOT_NULL(sorted);
  TEST_ASSERT_NOT_NULL(metadata);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, MapCollections_encode_to(sorted, &decoded, metadata));
  const Bebop_ViewIndexInput sidecar = {.bytes = bebop_writer_view(metadata)};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      MapCollections_view_from_index(bebop_writer_view(sorted), sidecar, &storage, &view)
  );
  variable = MapCollections_variable(view);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      MapCollections_variable_find(variable, bebop_string("last"), &found, &present)
  );
  TEST_ASSERT_TRUE(present);
  assert_str(found, "third");
  TEST_ASSERT_EQUAL_PTR(MapCollections_variable_at(variable, 1).value.data, found.data);
  bebop_context_free(context);
}

static void test_checked_index_matches_collection_boundaries(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  Bebop_Writer* first = bebop_context_writer(context, 0);
  Bebop_Writer* second = bebop_context_writer(context, 0);
  Bebop_Writer* index = bebop_context_writer(context, 0);
  TEST_ASSERT_NOT_NULL(first);
  TEST_ASSERT_NOT_NULL(second);
  TEST_ASSERT_NOT_NULL(index);

  Bebop_String items[] = {bebop_string("one"), bebop_string("two")};
  ViewNames value = {
      .items = {.data = items, .length = 2}, .items_index = 17, .items_index_field = 42,
  };
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, ViewNames_encode_to(first, &value, index));
  items[0] = bebop_string("on");
  items[1] = bebop_string("etwo");
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, ViewNames_encode(second, &value));
  TEST_ASSERT_EQUAL_UINT(bebop_writer_length(first), bebop_writer_length(second));

  Bebop_ViewIndexReader reader;
  ViewNames_View view;
  Bebop_ViewIndexInput input = {.bytes = bebop_writer_view(index)};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      ViewNames_view_from_index(bebop_writer_view(second), input, &reader, &view)
  );
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK, ViewNames_view_from_index(bebop_writer_view(first), input, &reader, &view)
  );
  TEST_ASSERT_EQUAL_UINT32(17, ViewNames_items_index_field_2(view));
  TEST_ASSERT_EQUAL_UINT32(42, ViewNames_items_index_field(view));
  Bebop_SequenceView sequence = ViewNames_items(view);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, ViewNames_items_index(&sequence, NULL, 0));
  assert_str(ViewNames_items_at(sequence, 1), "two");
  bebop_context_free(context);
}

static void test_timestamp_views(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  Bebop_Writer* payload = bebop_context_writer(context, 64);
  Bebop_Writer* metadata = bebop_context_writer(context, 64);
  TEST_ASSERT_NOT_NULL(payload);
  TEST_ASSERT_NOT_NULL(metadata);

  Bebop_Timestamp readings[] = {
      {.seconds = 60, .nanos = 1, .offset_ms = 0},
      {.seconds = 61, .nanos = 2, .offset_ms = 3600000},
  };
  TimedReadings value = {0};
  BEBOP_SET(value.captured, readings[0]);
  BEBOP_SET(value.samples, ((Bebop_Timestamp_Array) {.data = readings, .length = 2}));
  Bebop_Map deadlines = {0};
  BEBOP_MAP_INIT(&deadlines, context, uint32_t);
  uint32_t key = 17;
  TEST_ASSERT_TRUE(bebop_map_set(&deadlines, &key, &readings[1]));
  BEBOP_SET(value.deadlines, deadlines);

  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, TimedReadings_encode_to(payload, &value, metadata));
  const Bebop_View bytes = bebop_writer_view(payload);
  const Bebop_ViewIndexInput index = {.bytes = bebop_writer_view(metadata)};
  Bebop_ViewIndexReader storage;
  TimedReadings_View plain;
  TimedReadings_View indexed;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, TimedReadings_view(bytes, &plain));
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK, TimedReadings_view_from_index(bytes, index, &storage, &indexed)
  );

  const TimedReadings_View views[] = {plain, indexed};
  for (size_t i = 0; i < BEBOP_ARRAY_COUNT(views); ++i) {
    const TimedReadings_View view = views[i];
    TEST_ASSERT_EQUAL_INT64(60, TimedReadings_captured(view).seconds);
    const Bebop_SequenceView samples = TimedReadings_samples(view);
    TEST_ASSERT_EQUAL_UINT32(2, samples.count);
    TEST_ASSERT_EQUAL_INT32(3600000, TimedReadings_samples_at(samples, 1).offset_ms);
    const Bebop_MapView map = TimedReadings_deadlines(view);
    Bebop_Timestamp found = {0};
    bool present = false;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, TimedReadings_deadlines_find(map, key, &found, &present));
    TEST_ASSERT_TRUE(present);
    TEST_ASSERT_EQUAL_INT64(61, found.seconds);
    TEST_ASSERT_EQUAL_INT32(3600000, found.offset_ms);
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, TimedReadings_deadlines_find(map, key + 1, &found, &present));
    TEST_ASSERT_FALSE(present);
  }
  bebop_context_free(context);
}

static void store_u32_le(uint8_t* dst, uint32_t value)
{
  dst[0] = (uint8_t)(value & 0xffu);
  dst[1] = (uint8_t)((value >> 8) & 0xffu);
  dst[2] = (uint8_t)((value >> 16) & 0xffu);
  dst[3] = (uint8_t)((value >> 24) & 0xffu);
}

static uint32_t load_u32_le(const uint8_t* src)
{
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16)
      | ((uint32_t)src[3] << 24);
}

static void test_reserved_container_field_names(void)
{
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);

  Bebop_String vr_items[] = {bebop_string("alpha"), bebop_string("beta")};
  Bebop_String vf_items[] = {bebop_string("gamma")};
  Bebop_Map view_map = {0};
  BEBOP_MAP_INIT(&view_map, ctx, Bebop_String);
  Bebop_String k1 = bebop_string("k1");
  Bebop_String k2 = bebop_string("k2");
  uint32_t v1 = 10, v2 = 20;
  TEST_ASSERT_TRUE(bebop_map_set(&view_map, &k1, &v1));
  TEST_ASSERT_TRUE(bebop_map_set(&view_map, &k2, &v2));

  Bebop_Map enc_map = {0};
  BEBOP_MAP_INIT(&enc_map, ctx, uint64_t);
  uint64_t ek1 = UINT64_C(0x1000000000000001);
  uint64_t ek2 = UINT64_C(0x2000000000000002);
  uint64_t ev1 = 111, ev2 = 222;
  TEST_ASSERT_TRUE(bebop_map_set(&enc_map, &ek1, &ev1));
  TEST_ASSERT_TRUE(bebop_map_set(&enc_map, &ek2, &ev2));

  ReservedContainers src = {
      .view_read = {.data = vr_items, .length = 2},
      .view = view_map,
      .encode = enc_map,
      .view_from = {.data = vf_items, .length = 1},
      .decode_body = 314159,
  };
  Bebop_Writer* payload = bebop_context_writer(ctx, 256);
  Bebop_Writer* metadata = bebop_context_writer(ctx, 256);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, ReservedContainers_encode_to(payload, &src, metadata));
  const Bebop_View bytes = bebop_writer_view(payload);
  const Bebop_View sidecar = bebop_writer_view(metadata);

  ReservedContainers_View plain;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, ReservedContainers_view(bytes, &plain));
  TEST_ASSERT_EQUAL_UINT32(314159, ReservedContainers_decode_body_field(plain));
  Bebop_SequenceView seq = ReservedContainers_view_read_field(plain);
  size_t offsets[3];
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, ReservedContainers_view_read_field_index(&seq, offsets, 3));
  assert_str(ReservedContainers_view_read_field_at(seq, 1), "beta");
  Bebop_ViewIterator it = ReservedContainers_view_read_field_iter(seq);
  Bebop_String elem;
  TEST_ASSERT_TRUE(ReservedContainers_view_read_field_next(&it, &elem));
  assert_str(elem, "alpha");
  assert_str(ReservedContainers_view_from_field_at(ReservedContainers_view_from_field(plain), 0), "gamma");

  const Bebop_ViewIndexInput modes[] = {
      {.bytes = sidecar, .trusted = false, .map_lookup = NULL},
      {.bytes = sidecar, .trusted = true, .map_lookup = NULL},
      {.bytes = {NULL, 0}, .trusted = false, .map_lookup = ctx},
      {.bytes = sidecar, .trusted = false, .map_lookup = ctx},
  };
  for (size_t m = 0; m < BEBOP_ARRAY_COUNT(modes); ++m) {
    Bebop_ViewIndexReader reader;
    ReservedContainers_View view;
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, ReservedContainers_view_from_index(bytes, modes[m], &reader, &view)
    );
    uint32_t u32_val = 0;
    bool found = false;
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK,
        ReservedContainers_view_field_find(ReservedContainers_view_field(view), k2, &u32_val, &found)
    );
    TEST_ASSERT_TRUE(found);
    TEST_ASSERT_EQUAL_UINT32(20, u32_val);

    Bebop_MapView u64_map = ReservedContainers_encode_field(view);
    uint64_t u64_val = 0;
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, ReservedContainers_encode_field_find(u64_map, ek2, &u64_val, &found)
    );
    TEST_ASSERT_TRUE(found);
    TEST_ASSERT_EQUAL_UINT64(222, u64_val);
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, ReservedContainers_encode_field_find(u64_map, ek2 + 1, &u64_val, &found)
    );
    TEST_ASSERT_FALSE(found);
    TEST_ASSERT_EQUAL_UINT64(111, ReservedContainers_encode_field_at(u64_map, 0).value);
    TEST_ASSERT_EQUAL_UINT64(222, ReservedContainers_encode_field_at(u64_map, 1).value);
  }

  Bebop_Map pt_map = {0};
  BEBOP_MAP_INIT(&pt_map, ctx, Bebop_String);
  Point pt = {.x = 99, .label = bebop_string("nested")};
  TEST_ASSERT_TRUE(bebop_map_set(&pt_map, &k1, &pt));
  ReservedContainerMessage msg = {0};
  BEBOP_SET(msg.view_read, ((Bebop_String_Array) {.data = vr_items, .length = 2}));
  BEBOP_SET(msg.encode, pt_map);
  bebop_writer_reset(payload);
  bebop_writer_reset(metadata);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, ReservedContainerMessage_encode_to(payload, &msg, metadata));
  const Bebop_View msg_bytes = bebop_writer_view(payload);
  const Bebop_View msg_sidecar = bebop_writer_view(metadata);

  const Bebop_ViewIndexInput msg_modes[] = {
      {.bytes = msg_sidecar, .trusted = false, .map_lookup = NULL},
      {.bytes = msg_sidecar, .trusted = true, .map_lookup = NULL},
      {.bytes = {NULL, 0}, .trusted = false, .map_lookup = ctx},
      {.bytes = msg_sidecar, .trusted = false, .map_lookup = ctx},
  };
  for (size_t m = 0; m < BEBOP_ARRAY_COUNT(msg_modes); ++m) {
    Bebop_ViewIndexReader reader;
    ReservedContainerMessage_View view;
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK,
        ReservedContainerMessage_view_from_index(msg_bytes, msg_modes[m], &reader, &view)
    );
    TEST_ASSERT_TRUE(ReservedContainerMessage_has_view_read_field(view));
    TEST_ASSERT_TRUE(ReservedContainerMessage_has_encode_field(view));
    assert_str(
        ReservedContainerMessage_view_read_field_at(ReservedContainerMessage_view_read_field(view), 0),
        "alpha"
    );
    Point_View found_pt = {0};
    bool found = false;
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK,
        ReservedContainerMessage_encode_field_find(
            ReservedContainerMessage_encode_field(view), k1, &found_pt, &found
        )
    );
    TEST_ASSERT_TRUE(found);
    TEST_ASSERT_EQUAL_INT32(99, Point_x(found_pt));
    assert_str(Point_label(found_pt), "nested");
  }

  bebop_context_free(ctx);
}

static void test_empty_payload_and_union_getters(void)
{
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);

  EmptyMarker marker = {0};
  Bebop_Writer* payload = bebop_context_writer(ctx, 64);
  Bebop_Writer* metadata = bebop_context_writer(ctx, 64);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, EmptyMarker_encode_to(payload, &marker, metadata));
  TEST_ASSERT_EQUAL_UINT(0, bebop_writer_length(payload));
  const Bebop_View sidecar = bebop_writer_view(metadata);

  EmptyMarker_View empty_view = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, EmptyMarker_view(bebop_view(NULL, 0), &empty_view));
  TEST_ASSERT_NOT_NULL(empty_view.data);
  TEST_ASSERT_EQUAL_UINT(0, empty_view.length);

  EmptyMarker decoded_marker = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, EmptyMarker_decode(ctx, bebop_view(NULL, 0), &decoded_marker));
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_NULL, EmptyMarker_decode(ctx, bebop_view(NULL, 4), &decoded_marker)
  );
  FixedRecord decoded_fixed = {0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, FixedRecord_decode(ctx, bebop_view(NULL, 0), &decoded_fixed)
  );
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_NULL, FixedRecord_decode(ctx, bebop_view(NULL, 4), &decoded_fixed)
  );

  Bebop_ViewIndexReader reader;
  const Bebop_ViewIndexInput empty_modes[] = {
      {.bytes = sidecar, .trusted = false, .map_lookup = NULL},
      {.bytes = sidecar, .trusted = true, .map_lookup = NULL},
      {.bytes = {NULL, 0}, .trusted = false, .map_lookup = ctx},
  };
  for (size_t i = 0; i < BEBOP_ARRAY_COUNT(empty_modes); ++i) {
    empty_view = (EmptyMarker_View) {0};
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK,
        EmptyMarker_view_from_index(bebop_view(NULL, 0), empty_modes[i], &reader, &empty_view)
    );
    TEST_ASSERT_NOT_NULL(empty_view.data);
    TEST_ASSERT_EQUAL_UINT(0, empty_view.length);
  }
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      EmptyMarker_view_from_index(
          bebop_view(NULL, 4), (Bebop_ViewIndexInput) {.bytes = sidecar}, &reader, &empty_view
      )
  );
  FixedRecord_View fixed_view = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_MALFORMED, FixedRecord_view(bebop_view(NULL, 0), &fixed_view));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_NULL, FixedRecord_view(bebop_view(NULL, 4), &fixed_view));

  // Union with fixed-size struct branch
  FixedOrVar fixed_union = {.discriminator = FIXED_OR_VAR_FIXED};
  fixed_union.fixed = (FixedRecord) {.id = 77, .samples = {1.5f, 2.5f, 3.5f}, .enabled = true, .state = STATE_ACTIVE};
  bebop_writer_reset(payload);
  bebop_writer_reset(metadata);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, FixedOrVar_encode_to(payload, &fixed_union, metadata));
  FixedOrVar_View fov_view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      FixedOrVar_view_from_index(
          bebop_writer_view(payload),
          (Bebop_ViewIndexInput) {.bytes = bebop_writer_view(metadata)},
          &reader,
          &fov_view
      )
  );
  TEST_ASSERT_EQUAL(FIXED_OR_VAR_FIXED, FixedOrVar_discriminator(fov_view));
  FixedRecord_View branch_fixed = FixedOrVar_fixed(fov_view);
  TEST_ASSERT_EQUAL_UINT64(77, FixedRecord_id(branch_fixed));
  TEST_ASSERT_TRUE(FixedRecord_enabled(branch_fixed));
  TEST_ASSERT_EQUAL(STATE_ACTIVE, FixedRecord_state(branch_fixed));

  // Union branch whose name matches type suffix keeps its name (FIXED_OR_VAR_VAR)
  FixedOrVar var_union = {.discriminator = FIXED_OR_VAR_VAR};
  var_union.var = (Point) {.x = -5, .label = bebop_string("var branch")};
  bebop_writer_reset(payload);
  bebop_writer_reset(metadata);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, FixedOrVar_encode_to(payload, &var_union, metadata));
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      FixedOrVar_view_from_index(
          bebop_writer_view(payload),
          (Bebop_ViewIndexInput) {.bytes = bebop_writer_view(metadata)},
          &reader,
          &fov_view
      )
  );
  TEST_ASSERT_EQUAL(FIXED_OR_VAR_VAR, FixedOrVar_discriminator(fov_view));
  TEST_ASSERT_TRUE(FixedOrVar_has_var(fov_view));
  Point_View branch_var = FixedOrVar_var(fov_view);
  TEST_ASSERT_EQUAL_INT32(-5, Point_x(branch_var));
  assert_str(Point_label(branch_var), "var branch");

  // Coalesced consecutive fixed-size leading fields in struct view getter
  CoalescedFixed coalesced = {
      .a = UINT64_C(0x1122334455667788),
      .b = 42,
      .empty = {0},
      .flag = true,
      .tail = bebop_string("after fixed"),
  };
  bebop_writer_reset(payload);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, CoalescedFixed_encode(payload, &coalesced));
  CoalescedFixed_View coalesced_view = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, CoalescedFixed_view(bebop_writer_view(payload), &coalesced_view));
  TEST_ASSERT_EQUAL_UINT64(UINT64_C(0x1122334455667788), CoalescedFixed_a(coalesced_view));
  TEST_ASSERT_EQUAL_UINT32(42, CoalescedFixed_b(coalesced_view));
  TEST_ASSERT_TRUE(CoalescedFixed_flag(coalesced_view));
  assert_str(CoalescedFixed_tail(coalesced_view), "after fixed");

  // Malformed union views: body_length == 0 with trailing bytes, or body_length mismatch
  uint8_t zero_body[8] = {0, 0, 0, 0, PAYLOAD_POINT, 0, 0, 0};
  Payload_View bad_union = {.data = zero_body, .length = sizeof(zero_body)};
  TEST_ASSERT_EQUAL(0, Payload_discriminator(bad_union));
  TEST_ASSERT_NULL(Payload_point(bad_union).data);

  uint8_t trailing_union[16] = {1, 0, 0, 0, PAYLOAD_POINT, 1, 2, 3};
  Payload_View trailing_view = {.data = trailing_union, .length = 8};
  TEST_ASSERT_EQUAL(0, Payload_discriminator(trailing_view));
  TEST_ASSERT_NULL(Payload_point(trailing_view).data);

  // Union getter zeroes out.index on bebop_view_index_union failure
  Payload p = {.discriminator = PAYLOAD_POINT};
  p.point = (Point) {.x = 5, .label = bebop_string("ok")};
  bebop_writer_reset(payload);
  bebop_writer_reset(metadata);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Payload_encode_to(payload, &p, metadata));
  const Bebop_View p_bytes = bebop_writer_view(payload);
  const Bebop_View p_meta = bebop_writer_view(metadata);
  uint8_t bad_meta[256];
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(bad_meta), p_meta.length);
  memcpy(bad_meta, p_meta.data, p_meta.length);
  // Corrupt the union record's branch offset (header=28, block hdr=9 -> entry 0 at 37)
  store_u32_le(bad_meta + 37, 9999);
  Payload_View trusted_bad;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Payload_view_from_index(
          p_bytes,
          (Bebop_ViewIndexInput) {.bytes = bebop_view(bad_meta, p_meta.length), .trusted = true},
          &reader,
          &trusted_bad
      )
  );
  Point_View failed_branch = Payload_point(trusted_bad);
  TEST_ASSERT_NULL(failed_branch.data);
  TEST_ASSERT_EQUAL_UINT(0, failed_branch.length);
  TEST_ASSERT_NULL(failed_branch.index.reader);
  TEST_ASSERT_EQUAL_UINT32(0, failed_branch.index.block);

  bebop_context_free(ctx);
}

static void test_malformed_view_index(void)
{
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);

  // Build an Envelope with struct, union, array, message, MAP_ENTRIES, and OFFSETS
  Point origin = {.x = 11, .label = bebop_string("orig")};
  Child c1 = {0};
  BEBOP_SET(c1.value, bebop_string("c1"));
  Child c2 = {0};
  BEBOP_SET(c2.value, bebop_string("c2"));
  Child children_arr[] = {c1, c2};
  Bebop_Map lookup = {0};
  BEBOP_MAP_INIT(&lookup, ctx, Bebop_String);
  Bebop_String ka = bebop_string("aaa");
  Bebop_String kb = bebop_string("bbb");
  TEST_ASSERT_TRUE(bebop_map_set(&lookup, &ka, &c1));
  TEST_ASSERT_TRUE(bebop_map_set(&lookup, &kb, &c2));

  Envelope env = {0};
  BEBOP_SET(env.origin, origin);
  BEBOP_SET(env.children, ((Child_Array) {.data = children_arr, .length = 2}));
  BEBOP_SET(env.lookup, lookup);

  Bebop_Writer* pw = bebop_context_writer(ctx, 512);
  Bebop_Writer* iw = bebop_context_writer(ctx, 512);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_encode_to(pw, &env, iw));
  const Bebop_View p_view = bebop_writer_view(pw);
  const Bebop_View i_view = bebop_writer_view(iw);

  uint8_t mut_i[1024];
  uint8_t mut_p[1024];
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(mut_i) - 4, i_view.length);
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(mut_p), p_view.length);

  Bebop_ViewIndexReader reader;
  Envelope_View view;

  // Baseline valid (checked & trusted & map_lookup+sidecar)
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Envelope_view_from_index(p_view, (Bebop_ViewIndexInput) {.bytes = i_view}, &reader, &view)
  );
  Child_View found_child = {0};
  bool found = false;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK, Envelope_lookup_find(Envelope_lookup(view), kb, &found_child, &found)
  );
  TEST_ASSERT_TRUE(found);
  assert_str(Child_value(found_child), "c2");

  // 1. Schema ID mismatch
  memcpy(mut_i, i_view.data, i_view.length);
  mut_i[0] ^= 0x01;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );

  // 2. Truncated header
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(i_view.data, 27)}, &reader, &view
      )
  );

  // 3. Payload size mismatch & BEBOP_VIEW_INDEX_NONE sentinel
  memcpy(mut_i, i_view.data, i_view.length);
  store_u32_le(mut_i + 16, (uint32_t)p_view.length + 1);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );
  store_u32_le(mut_i + 16, BEBOP_VIEW_INDEX_NONE);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );

  // 4. root_offset == NONE for variable-size record
  memcpy(mut_i, i_view.data, i_view.length);
  store_u32_le(mut_i + 20, BEBOP_VIEW_INDEX_NONE);
  store_u32_le(mut_i + 24, 0);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, 28)}, &reader, &view
      )
  );

  // 5. Truncated block
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view,
          (Bebop_ViewIndexInput) {.bytes = bebop_view(i_view.data, i_view.length - 1)},
          &reader,
          &view
      )
  );

  // 6. Wrong block kind on root block (byte 28 + 4 = 32)
  memcpy(mut_i, i_view.data, i_view.length);
  mut_i[32] = BEBOP_VIEW_INDEX_OFFSETS;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );
  mut_i[32] = 99;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );

  // 7. Wrong block entry count on root block (byte 28 + 5 = 33)
  memcpy(mut_i, i_view.data, i_view.length);
  store_u32_le(mut_i + 33, load_u32_le(mut_i + 33) + 1);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );

  // 8. Trailing bytes in sidecar
  memcpy(mut_i, i_view.data, i_view.length);
  mut_i[i_view.length] = 0;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view,
          (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length + 1)},
          &reader,
          &view
      )
  );

  // 9. OOB / non-monotonic offset in root block (entry 0 offset at byte 37)
  memcpy(mut_i, i_view.data, i_view.length);
  store_u32_le(mut_i + 37, (uint32_t)p_view.length + 10);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );

  // 10. Bad child delta in root block (entry 0 child delta at byte 41)
  memcpy(mut_i, i_view.data, i_view.length);
  store_u32_le(mut_i + 41, 0);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );
  store_u32_le(mut_i + 41, (uint32_t)i_view.length + 50);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          p_view, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, i_view.length)}, &reader, &view
      )
  );

  // 11. Unsorted map keys in payload (swap "aaa" and "bbb" in mut_p)
  memcpy(mut_p, p_view.data, p_view.length);
  uint8_t* pos_a = NULL;
  uint8_t* pos_b = NULL;
  for (size_t off = 0; off + 3 <= p_view.length; ++off) {
    if (memcmp(mut_p + off, "aaa", 3) == 0) {
      pos_a = mut_p + off;
    } else if (memcmp(mut_p + off, "bbb", 3) == 0) {
      pos_b = mut_p + off;
    }
  }
  TEST_ASSERT_NOT_NULL(pos_a);
  TEST_ASSERT_NOT_NULL(pos_b);
  memcpy(pos_a, "bbb", 3);
  memcpy(pos_b, "aaa", 3);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Envelope_view_from_index(
          bebop_view(mut_p, p_view.length),
          (Bebop_ViewIndexInput) {.bytes = i_view},
          &reader,
          &view
      )
  );

  // 12. Corrupt fence key in BEBOP_VIEW_INDEX_FENCES block (MapCollections.fixed)
  Bebop_Map fixed_map = {0};
  BEBOP_MAP_INIT(&fixed_map, ctx, uint32_t);
  uint32_t fk1 = 10, fk2 = 20;
  uint64_t fv1 = 100, fv2 = 200;
  TEST_ASSERT_TRUE(bebop_map_set(&fixed_map, &fk1, &fv1));
  TEST_ASSERT_TRUE(bebop_map_set(&fixed_map, &fk2, &fv2));
  MapCollections mc = {.fixed = fixed_map};
  bebop_writer_reset(pw);
  bebop_writer_reset(iw);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, MapCollections_encode_to(pw, &mc, iw));
  const Bebop_View mc_p = bebop_writer_view(pw);
  const Bebop_View mc_i = bebop_writer_view(iw);
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(mut_i), mc_i.length);
  memcpy(mut_i, mc_i.data, mc_i.length);
  // Find the BEBOP_VIEW_INDEX_FENCES block and corrupt its first fence entry
  bool corrupted_fence = false;
  size_t blk_off = 28;
  while (blk_off + 9 <= mc_i.length) {
    const uint32_t blk_len = load_u32_le(mut_i + blk_off);
    const uint8_t blk_kind = mut_i[blk_off + 4];
    if (blk_kind == BEBOP_VIEW_INDEX_FENCES) {
      store_u32_le(mut_i + blk_off + 9, 999);
      corrupted_fence = true;
      break;
    }
    blk_off += 4 + blk_len;
  }
  TEST_ASSERT_TRUE(corrupted_fence);
  MapCollections_View mc_view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      MapCollections_view_from_index(
          mc_p, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, mc_i.length)}, &reader, &mc_view
      )
  );

  // 13. Non-zero block count on FixedRecord sidecar rejected
  FixedRecord fr = {.id = 1, .samples = {0, 0, 0}, .enabled = false, .state = STATE_IDLE};
  bebop_writer_reset(pw);
  bebop_writer_reset(iw);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, FixedRecord_encode_to(pw, &fr, iw));
  const Bebop_View fr_p = bebop_writer_view(pw);
  const Bebop_View fr_i = bebop_writer_view(iw);
  memcpy(mut_i, fr_i.data, fr_i.length);
  store_u32_le(mut_i + 20, 28);
  store_u32_le(mut_i + 24, 1);
  // Append a dummy 0-entry OFFSETS block (9 bytes)
  store_u32_le(mut_i + 28, 5);
  mut_i[32] = BEBOP_VIEW_INDEX_OFFSETS;
  store_u32_le(mut_i + 33, 0);
  FixedRecord_View fr_view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      FixedRecord_view_from_index(
          fr_p, (Bebop_ViewIndexInput) {.bytes = bebop_view(mut_i, 37)}, &reader, &fr_view
      )
  );

  bebop_context_free(ctx);
}

static void test_message_decode_rejects_corrupt_boundaries(void)
{
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);
  Bebop_Writer* w = bebop_context_writer(ctx, 256);

  // 1. MASK8 (TimedReadings with tags 1, 2, 3)
  Bebop_Timestamp ts = {.seconds = 10, .nanos = 1, .offset_ms = 0};
  TimedReadings tr = {0};
  BEBOP_SET(tr.captured, ts);
  BEBOP_SET(tr.samples, ((Bebop_Timestamp_Array) {.data = &ts, .length = 1}));
  Bebop_Map dl = {0};
  BEBOP_MAP_INIT(&dl, ctx, uint32_t);
  uint32_t dk = 1;
  TEST_ASSERT_TRUE(bebop_map_set(&dl, &dk, &ts));
  BEBOP_SET(tr.deadlines, dl);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, TimedReadings_encode(w, &tr));
  const Bebop_View tr_encoded = bebop_writer_view(w);
  uint8_t buf[512];
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(buf), tr_encoded.length);
  memcpy(buf, tr_encoded.data, tr_encoded.length);
  Bebop_MessageIndex idx;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_message_index_init(&idx, bebop_view(buf, tr_encoded.length)));
  TEST_ASSERT_EQUAL_UINT8(BEBOP_MESSAGE_DIRECTORY_MASK8, idx.directory_kind);
  const size_t b_off = (size_t)(idx.boundaries - buf);
  // Corrupt boundary 0 to OOB (0xff)
  const uint8_t saved = buf[b_off];
  buf[b_off] = 0xff;
  TimedReadings tr_out = {0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, TimedReadings_decode(ctx, bebop_view(buf, tr_encoded.length), &tr_out)
  );
  // Corrupt boundary 1 < boundary 0 (non-monotonic)
  buf[b_off] = saved;
  const uint8_t saved_b1 = buf[b_off + idx.offset_width];
  buf[b_off + idx.offset_width] = 0;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, TimedReadings_decode(ctx, bebop_view(buf, tr_encoded.length), &tr_out)
  );
  // Corrupt boundary 0 to in-bounds misaligned value (1 < 16, and 20 > 16)
  buf[b_off + idx.offset_width] = saved_b1;
  TEST_ASSERT_EQUAL_UINT8(16, saved);
  buf[b_off] = 1;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, TimedReadings_decode(ctx, bebop_view(buf, tr_encoded.length), &tr_out)
  );
  buf[b_off] = 20;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, TimedReadings_decode(ctx, bebop_view(buf, tr_encoded.length), &tr_out)
  );

  // 2. TINY2 (Envelope with tags 9 and 129 -> MessageFieldIterator path)
  Child ch = {0};
  BEBOP_SET(ch.value, bebop_string("tiny"));
  Payload pl = {.discriminator = PAYLOAD_CHILD};
  pl.child = ch;
  Envelope env_tiny = {0};
  BEBOP_SET(env_tiny.payload, &pl);
  BEBOP_SET(env_tiny.child, &ch);
  bebop_writer_reset(w);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_encode(w, &env_tiny));
  const Bebop_View tiny_enc = bebop_writer_view(w);
  memcpy(buf, tiny_enc.data, tiny_enc.length);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_message_index_init(&idx, bebop_view(buf, tiny_enc.length)));
  TEST_ASSERT_EQUAL_UINT8(BEBOP_MESSAGE_DIRECTORY_TINY2, idx.directory_kind);
  const size_t tiny_b_off = (size_t)(idx.boundaries - buf);
  const uint8_t tiny_saved = buf[tiny_b_off];
  buf[tiny_b_off] = 0xff;
  Envelope env_out = {0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, Envelope_decode(ctx, bebop_view(buf, tiny_enc.length), &env_out)
  );
  // In-bounds misaligned boundary (too short & too long) on TINY2
  buf[tiny_b_off] = 1;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, Envelope_decode(ctx, bebop_view(buf, tiny_enc.length), &env_out)
  );
  buf[tiny_b_off] = (uint8_t)(tiny_saved + 1u);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, Envelope_decode(ctx, bebop_view(buf, tiny_enc.length), &env_out)
  );

  // 3. BLOCKS (Envelope with tags 1, 9, 33, 129)
  Point orig = {.x = 3, .label = bebop_string("blk")};
  Envelope env_blk = {0};
  BEBOP_SET(env_blk.origin, orig);
  BEBOP_SET(env_blk.payload, &pl);
  BEBOP_SET(env_blk.children, ((Child_Array) {.data = &ch, .length = 1}));
  BEBOP_SET(env_blk.child, &ch);
  bebop_writer_reset(w);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_encode(w, &env_blk));
  const Bebop_View blk_enc = bebop_writer_view(w);
  memcpy(buf, blk_enc.data, blk_enc.length);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_message_index_init(&idx, bebop_view(buf, blk_enc.length)));
  TEST_ASSERT_EQUAL_UINT8(BEBOP_MESSAGE_DIRECTORY_BLOCKS, idx.directory_kind);
  const size_t blk_b_off = (size_t)(idx.boundaries - buf);
  const uint8_t blk_saved0 = buf[blk_b_off];
  const uint8_t blk_saved1 = buf[blk_b_off + idx.offset_width];
  // Non-monotonic boundaries[1] < boundaries[0]
  buf[blk_b_off + idx.offset_width] = 0;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, Envelope_decode(ctx, bebop_view(buf, blk_enc.length), &env_out)
  );
  // OOB boundary
  buf[blk_b_off] = 0xff;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, Envelope_decode(ctx, bebop_view(buf, blk_enc.length), &env_out)
  );
  // In-bounds misaligned boundary (too short & too long) on BLOCKS
  buf[blk_b_off + idx.offset_width] = blk_saved1;
  buf[blk_b_off] = 1;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, Envelope_decode(ctx, bebop_view(buf, blk_enc.length), &env_out)
  );
  buf[blk_b_off] = (uint8_t)(blk_saved0 + 1u);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, Envelope_decode(ctx, bebop_view(buf, blk_enc.length), &env_out)
  );

  bebop_context_free(ctx);
}

static void test_getter_failure_zeroing_and_map_value_atomicity(void)
{
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);
  Bebop_Writer* pw = bebop_context_writer(ctx, 512);
  Bebop_Writer* iw = bebop_context_writer(ctx, 512);
  TEST_ASSERT_NOT_NULL(pw);
  TEST_ASSERT_NOT_NULL(iw);

  // 1. Struct view getter zeroes out (including out.index) on helper failure
  Bebop_String vn_items[] = {bebop_string("one"), bebop_string("two")};
  ViewNames vn = {.items = {.data = vn_items, .length = 2}, .items_index = 1, .items_index_field = 2};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, ViewNames_encode_to(pw, &vn, iw));
  const Bebop_View vn_p = bebop_writer_view(pw);
  const Bebop_View vn_i = bebop_writer_view(iw);
  uint8_t bad_i[1024];
  uint8_t bad_p[1024];
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(bad_i), vn_i.length);
  memcpy(bad_i, vn_i.data, vn_i.length);
  // Find the OFFSETS child block for ViewNames.items and corrupt its entry count so
  // bebop_view_index_sequence fails after out->index was already assigned.
  bool found_offsets = false;
  size_t off = 28;
  while (off + 9 <= vn_i.length) {
    const uint32_t blk_len = load_u32_le(bad_i + off);
    if (bad_i[off + 4] == BEBOP_VIEW_INDEX_OFFSETS) {
      store_u32_le(bad_i + off + 9, 9999);
      found_offsets = true;
      break;
    }
    off += 4 + blk_len;
  }
  TEST_ASSERT_TRUE(found_offsets);
  Bebop_ViewIndexReader vn_reader;
  ViewNames_View vn_view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      ViewNames_view_from_index(
          vn_p,
          (Bebop_ViewIndexInput) {.bytes = bebop_view(bad_i, vn_i.length), .trusted = true},
          &vn_reader,
          &vn_view
      )
  );
  Bebop_SequenceView failed_seq = ViewNames_items(vn_view);
  TEST_ASSERT_NULL(failed_seq.elements.data);
  TEST_ASSERT_EQUAL_UINT32(0, failed_seq.count);
  TEST_ASSERT_NULL(failed_seq.index.reader);
  TEST_ASSERT_EQUAL_UINT32(0, failed_seq.index.block);

  // 2. Message view getter zeroes out.index on bebop_reader_read_u32 error (truncated field)
  Child c1 = {0};
  BEBOP_SET(c1.value, bebop_string("c1"));
  Child c2 = {0};
  BEBOP_SET(c2.value, bebop_string("c2"));
  Child children_arr[] = {c1, c2};
  Bebop_Map lookup = {0};
  BEBOP_MAP_INIT(&lookup, ctx, Bebop_String);
  Bebop_String ka = bebop_string("aaa");
  Bebop_String kb = bebop_string("bbb");
  TEST_ASSERT_TRUE(bebop_map_set(&lookup, &ka, &c1));
  TEST_ASSERT_TRUE(bebop_map_set(&lookup, &kb, &c2));

  Envelope env = {0};
  BEBOP_SET(env.children, ((Child_Array) {.data = children_arr, .length = 2}));
  BEBOP_SET(env.lookup, lookup);
  bebop_writer_reset(pw);
  bebop_writer_reset(iw);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Envelope_encode_to(pw, &env, iw));
  const Bebop_View env_p = bebop_writer_view(pw);
  const Bebop_View env_i = bebop_writer_view(iw);
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(bad_p), env_p.length);
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(bad_i), env_i.length);
  memcpy(bad_p, env_p.data, env_p.length);
  // Truncate children field (rank 0) boundary to 2 bytes (< 4 for u32 count), keeping start=0
  // matching sidecar so bebop_view_index_message_field succeeds and bebop_reader_read_u32 fails.
  Bebop_MessageIndex msg_idx;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_message_index_init(&msg_idx, bebop_view(bad_p, env_p.length)));
  bad_p[(size_t)(msg_idx.boundaries - bad_p)] = 2;
  Bebop_ViewIndexReader env_reader;
  Envelope_View env_view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Envelope_view_from_index(
          bebop_view(bad_p, env_p.length),
          (Bebop_ViewIndexInput) {.bytes = env_i, .trusted = true},
          &env_reader,
          &env_view
      )
  );
  Bebop_SequenceView failed_msg_seq = Envelope_children(env_view);
  TEST_ASSERT_NULL(failed_msg_seq.elements.data);
  TEST_ASSERT_EQUAL_UINT32(0, failed_msg_seq.count);
  TEST_ASSERT_NULL(failed_msg_seq.index.reader);
  TEST_ASSERT_EQUAL_UINT32(0, failed_msg_seq.index.block);

  // 3. bebop_view_index_map_value: child populated with value == NULL on hash-lookup MAP_ENTRIES,
  //    val_start < key_start rejected, and atomic error behavior on both lookup paths.
  Bebop_ViewIndexReader valid_reader;
  Envelope_View valid_view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Envelope_view_from_index(
          env_p,
          (Bebop_ViewIndexInput) {.bytes = env_i, .trusted = false, .map_lookup = ctx},
          &valid_reader,
          &valid_view
      )
  );
  Bebop_MapView map_view = Envelope_lookup(valid_view);
  TEST_ASSERT_NOT_NULL(map_view.map_lookup);
  TEST_ASSERT_EQUAL_UINT8(BEBOP_VIEW_INDEX_MAP_ENTRIES, map_view.index.kind);
  uint32_t matched_row = 99;
  bool matched = false;
  Bebop_ViewIndexCursor matched_child = {0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      bebop_view_index_map_value(
          &map_view, BEBOP_MAP_KEY_STRING, &kb, 0, &matched_row, &matched, NULL, &matched_child
      )
  );
  TEST_ASSERT_TRUE(matched);
  TEST_ASSERT_EQUAL_UINT32(1, matched_row);
  TEST_ASSERT_EQUAL_PTR(&valid_reader, matched_child.reader);
  TEST_ASSERT_NOT_EQUAL(0, matched_child.block);
  TEST_ASSERT_NOT_EQUAL(BEBOP_VIEW_INDEX_NONE, matched_child.block);

  // Locate the MAP_ENTRIES block in env_i
  memcpy(bad_i, env_i.data, env_i.length);
  size_t map_blk_off = 0;
  off = 28;
  while (off + 9 <= env_i.length) {
    const uint32_t blk_len = load_u32_le(bad_i + off);
    if (bad_i[off + 4] == BEBOP_VIEW_INDEX_MAP_ENTRIES) {
      map_blk_off = off;
      break;
    }
    off += 4 + blk_len;
  }
  TEST_ASSERT_NOT_EQUAL(0, map_blk_off);

  // 3a. Hash-lookup MAP_ENTRIES: corrupt val_start < key_start on row 1 (entry 1 at +9 + 12)
  const size_t row1_off = map_blk_off + 9 + 12;
  const uint32_t orig_key_start = load_u32_le(bad_i + row1_off);
  const uint32_t orig_val_start = load_u32_le(bad_i + row1_off + 4);
  const uint32_t orig_child_delta = load_u32_le(bad_i + row1_off + 8);
  TEST_ASSERT_GREATER_THAN_UINT32(0, orig_key_start);
  store_u32_le(bad_i + row1_off + 4, orig_key_start - 1u);

  Bebop_ViewIndexReader corrupt_hash_reader;
  Envelope_View corrupt_hash_view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Envelope_view_from_index(
          env_p,
          (Bebop_ViewIndexInput) {
              .bytes = bebop_view(bad_i, env_i.length), .trusted = true, .map_lookup = ctx
          },
          &corrupt_hash_reader,
          &corrupt_hash_view
      )
  );
  Bebop_MapView corrupt_hash_map = Envelope_lookup(corrupt_hash_view);
  uint32_t sentinel_row = 77;
  bool sentinel_found = true;
  Bebop_View sentinel_val = {.data = env_p.data, .length = 5};
  Bebop_ViewIndexCursor sentinel_child = {.reader = &valid_reader, .block = 1234};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      bebop_view_index_map_value(
          &corrupt_hash_map,
          BEBOP_MAP_KEY_STRING,
          &kb,
          0,
          &sentinel_row,
          &sentinel_found,
          &sentinel_val,
          &sentinel_child
      )
  );
  TEST_ASSERT_EQUAL_UINT32(77, sentinel_row);
  TEST_ASSERT_TRUE(sentinel_found);
  TEST_ASSERT_EQUAL_PTR(env_p.data, sentinel_val.data);
  TEST_ASSERT_EQUAL_UINT(5, sentinel_val.length);
  TEST_ASSERT_EQUAL_PTR(&valid_reader, sentinel_child.reader);
  TEST_ASSERT_EQUAL_UINT32(1234, sentinel_child.block);

  // 3b. Hash-lookup MAP_ENTRIES: corrupt child delta (0) leaves all outputs unmodified
  store_u32_le(bad_i + row1_off + 4, orig_val_start);
  store_u32_le(bad_i + row1_off + 8, 0);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      bebop_view_index_map_value(
          &corrupt_hash_map,
          BEBOP_MAP_KEY_STRING,
          &kb,
          0,
          &sentinel_row,
          &sentinel_found,
          &sentinel_val,
          &sentinel_child
      )
  );
  TEST_ASSERT_EQUAL_UINT32(77, sentinel_row);
  TEST_ASSERT_TRUE(sentinel_found);
  TEST_ASSERT_EQUAL_PTR(env_p.data, sentinel_val.data);
  TEST_ASSERT_EQUAL_UINT(5, sentinel_val.length);
  TEST_ASSERT_EQUAL_PTR(&valid_reader, sentinel_child.reader);
  TEST_ASSERT_EQUAL_UINT32(1234, sentinel_child.block);

  // 3c. Binary-search MAP_ENTRIES: corrupt child delta (0) leaves all outputs unmodified
  Bebop_ViewIndexReader corrupt_bin_reader;
  Envelope_View corrupt_bin_view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Envelope_view_from_index(
          env_p,
          (Bebop_ViewIndexInput) {
              .bytes = bebop_view(bad_i, env_i.length), .trusted = true, .map_lookup = NULL
          },
          &corrupt_bin_reader,
          &corrupt_bin_view
      )
  );
  Bebop_MapView corrupt_bin_map = Envelope_lookup(corrupt_bin_view);
  TEST_ASSERT_NULL(corrupt_bin_map.map_lookup);
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      bebop_view_index_map_value(
          &corrupt_bin_map,
          BEBOP_MAP_KEY_STRING,
          &kb,
          0,
          &sentinel_row,
          &sentinel_found,
          &sentinel_val,
          &sentinel_child
      )
  );
  TEST_ASSERT_EQUAL_UINT32(77, sentinel_row);
  TEST_ASSERT_TRUE(sentinel_found);
  TEST_ASSERT_EQUAL_PTR(env_p.data, sentinel_val.data);
  TEST_ASSERT_EQUAL_UINT(5, sentinel_val.length);
  TEST_ASSERT_EQUAL_PTR(&valid_reader, sentinel_child.reader);
  TEST_ASSERT_EQUAL_UINT32(1234, sentinel_child.block);
  (void)orig_child_delta;

  bebop_context_free(ctx);
}

int main(void)
{
  UNITY_BEGIN();
  RUN_TEST(test_composed_aggregate_views);
  RUN_TEST(test_fixed_record_wire_bytes);
  RUN_TEST(test_fixed_collection_views);
  RUN_TEST(test_map_view_indexes);
  RUN_TEST(test_checked_index_matches_collection_boundaries);
  RUN_TEST(test_timestamp_views);
  RUN_TEST(test_reserved_container_field_names);
  RUN_TEST(test_empty_payload_and_union_getters);
  RUN_TEST(test_malformed_view_index);
  RUN_TEST(test_message_decode_rejects_corrupt_boundaries);
  RUN_TEST(test_getter_failure_zeroing_and_map_value_atomicity);
  return UNITY_END();
}
