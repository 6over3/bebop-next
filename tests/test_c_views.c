#include <stdlib.h>
#include <string.h>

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
  TEST_ASSERT_NOT_NULL(child_views.end_offsets);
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
  malformed_children.first.elements.length = 1;
  TEST_ASSERT_FALSE(Envelope_children_next(&malformed_children, &child_view));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_MALFORMED, malformed_children.result);
  TEST_ASSERT_EQUAL_UINT32(2, malformed_children.remaining_count);

  assert_str(Child_value(Envelope_children_at(child_views, 1)), "second");
  TEST_ASSERT_NULL(Envelope_children_at(child_views, 2).data);

  TEST_ASSERT_TRUE(Envelope_has_child(view));
  assert_str(Child_value(Envelope_child(view)), "nested child");

  TEST_ASSERT_TRUE(Envelope_has_lookup(view));
  TEST_ASSERT_EQUAL_UINT32(1, Envelope_lookup(view).count);
  Bebop_MapView lookup_view = Envelope_lookup(view);
  assert_str(Envelope_lookup_at(lookup_view, 0).key, "answer");
  Child_View found_child;
  TEST_ASSERT_TRUE(Envelope_lookup_find(lookup_view, lookup_key, &found_child));
  assert_str(Child_value(found_child), "mapped child");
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
  TEST_ASSERT_NULL(record_views.end_offsets);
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

static void test_sorted_map_views(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  Bebop_Writer* writer = bebop_context_writer(context, 0);
  TEST_ASSERT_NOT_NULL(writer);

  MapCollections source = {0};
  BEBOP_MAP_INIT(&source.fixed, context, int32_t);
  BEBOP_MAP_INIT(&source.variable, context, Bebop_String);
  int32_t ids[] = {7, -1, INT32_MAX, INT32_MIN, 0};
  uint64_t scores[] = {200, 100, 400, 500, 300};
  for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
    TEST_ASSERT_TRUE(bebop_map_set(&source.fixed, &ids[i], &scores[i]));
  }
  const char* keys[] = {"a", "last", "longer key"};
  const char* values[] = {"first", "third", "second value"};
  Bebop_String map_keys[3], map_values[3];
  for (size_t i = 3; i != 0; --i) {
    map_keys[i - 1] = bebop_string(keys[i - 1]);
    map_values[i - 1] = bebop_string(values[i - 1]);
    TEST_ASSERT_TRUE(bebop_map_set(&source.variable, &map_keys[i - 1], &map_values[i - 1]));
  }
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, MapCollections_encode(writer, &source));
  const Bebop_View encoded = bebop_writer_view(writer);
  MapCollections_View view;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, MapCollections_view(encoded, &view));

  const Bebop_MapView fixed = MapCollections_fixed(view);
  const MapCollections_fixed_entry entry = MapCollections_fixed_at(fixed, 3);
  TEST_ASSERT_EQUAL_INT32(7, entry.key);
  TEST_ASSERT_EQUAL_UINT64(200, entry.value);
  uint64_t score;
  for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
    TEST_ASSERT_TRUE(MapCollections_fixed_find(fixed, ids[i], &score));
    TEST_ASSERT_EQUAL_UINT64(scores[i], score);
  }
  TEST_ASSERT_FALSE(MapCollections_fixed_find(fixed, -2, &score));
  TEST_ASSERT_FALSE(MapCollections_fixed_find(fixed, 8, &score));
  TEST_ASSERT_FALSE(MapCollections_fixed_find((Bebop_MapView) {0}, 0, &score));
  Bebop_MapView truncated = fixed;
  truncated.values.elements.length--;
  score = 42;
  TEST_ASSERT_FALSE(MapCollections_fixed_find(truncated, INT32_MAX, &score));
  TEST_ASSERT_EQUAL_UINT64(42, score);

  uint8_t duplicate[256];
  TEST_ASSERT_LESS_OR_EQUAL(sizeof(duplicate), encoded.length);
  memcpy(duplicate, encoded.data, encoded.length);
  uint8_t* first_key = duplicate + (fixed.keys.elements.data - encoded.data);
  memcpy(first_key + sizeof(int32_t), first_key, sizeof(int32_t));
  MapCollections_View malformed;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      MapCollections_view(bebop_view(duplicate, encoded.length), &malformed)
  );

  const Bebop_MapView variable = MapCollections_variable(view);
  for (uint32_t i = 0; i < 3; ++i) {
    const MapCollections_variable_entry value = MapCollections_variable_at(variable, i);
    assert_str(value.key, keys[i]);
    assert_str(value.value, values[i]);
    Bebop_String found;
    TEST_ASSERT_TRUE(MapCollections_variable_find(variable, bebop_string(keys[i]), &found));
    assert_str(found, values[i]);
  }
  Bebop_String missing;
  TEST_ASSERT_FALSE(MapCollections_variable_find(variable, bebop_string("missing"), &missing));
  TEST_ASSERT_FALSE(MapCollections_variable_find(variable, bebop_string("las"), &missing));
  TEST_ASSERT_FALSE(MapCollections_variable_find(variable, bebop_string("last!"), &missing));
  TEST_ASSERT_NULL(MapCollections_variable_at(variable, 3).key.data);
  bebop_context_free(context);
}

static void test_packed_map_lookup_across_column_lengths(void)
{
  enum {
    max_count = 24
  };

  int32_t keys[max_count];
  uint64_t values[max_count];
  for (int32_t i = 0; i < max_count; ++i) {
    keys[i] = i * 3 - max_count;
    values[i] = (uint64_t)i + 100;
  }
  for (uint32_t count = 0; count <= max_count; ++count) {
    const Bebop_MapView map = {
        .count = count,
        .keys =
            {.elements = bebop_view((const uint8_t*)keys, count * sizeof(keys[0])), .count = count},
        .values = {
            .elements = bebop_view((const uint8_t*)values, count * sizeof(values[0])),
            .count = count
        },
    };
    uint64_t actual;
    for (uint32_t i = 0; i < count; ++i) {
      TEST_ASSERT_TRUE(MapCollections_fixed_find(map, keys[i], &actual));
      TEST_ASSERT_EQUAL_UINT64(values[i], actual);
      TEST_ASSERT_FALSE(MapCollections_fixed_find(map, keys[i] + 1, &actual));
    }
    TEST_ASSERT_FALSE(MapCollections_fixed_find(map, keys[0] - 1, &actual));
    TEST_ASSERT_FALSE(MapCollections_fixed_find(map, keys[max_count - 1] + 1, &actual));
  }
}

static void test_wide_map_keys(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  Bebop_Writer* writer = bebop_context_writer(context, 0);
  TEST_ASSERT_NOT_NULL(writer);

  WideMapCollections maps = {0};
  BEBOP_MAP_INIT(&maps.signed_keys, context, Bebop_Int128);
  BEBOP_MAP_INIT(&maps.ids, context, Bebop_UUID);
#if BEBOP_WIRE_HAS_I128
  Bebop_Int128 keys[] = {((Bebop_Int128)1 << 64) + 7, -3, 7};
#else
  Bebop_Int128 keys[] = {BEBOP_I128(1, 7), BEBOP_I128(-1, UINT64_MAX - 2), BEBOP_I128(0, 7)};
#endif
  Bebop_UUID ids[] = {
      bebop_uuid_parse("ff000000-0000-0000-0000-000000000000"),
      bebop_uuid_parse("00000000-0000-0000-0000-000000000001"),
      bebop_uuid_parse("10000000-0000-0000-0000-000000000000"),
  };
  uint32_t values[] = {10, 20, 30};
  for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
    TEST_ASSERT_TRUE(bebop_map_set(&maps.signed_keys, &keys[i], &values[i]));
    TEST_ASSERT_TRUE(bebop_map_set(&maps.ids, &ids[i], &values[i]));
  }
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, WideMapCollections_encode(writer, &maps));
  WideMapCollections_View view;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, WideMapCollections_view(bebop_writer_view(writer), &view));

  const Bebop_MapView signed_keys = WideMapCollections_signed_keys(view);
  const Bebop_MapView uuid_keys = WideMapCollections_ids(view);
  uint32_t value;
  for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
    TEST_ASSERT_TRUE(WideMapCollections_signed_keys_find(signed_keys, keys[i], &value));
    TEST_ASSERT_EQUAL_UINT32(values[i], value);
    TEST_ASSERT_TRUE(WideMapCollections_ids_find(uuid_keys, ids[i], &value));
    TEST_ASSERT_EQUAL_UINT32(values[i], value);
  }
  const Bebop_Int128 missing_key = {0};
  const Bebop_UUID missing_id = {0};
  TEST_ASSERT_FALSE(WideMapCollections_signed_keys_find(signed_keys, missing_key, &value));
  TEST_ASSERT_FALSE(WideMapCollections_ids_find(uuid_keys, missing_id, &value));
  bebop_context_free(context);
}

int main(void)
{
  UNITY_BEGIN();
  RUN_TEST(test_composed_aggregate_views);
  RUN_TEST(test_fixed_collection_views);
  RUN_TEST(test_sorted_map_views);
  RUN_TEST(test_packed_map_lookup_across_column_lengths);
  RUN_TEST(test_wide_map_keys);
  return UNITY_END();
}
