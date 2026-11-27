#include <bebop_wire_codegen.h>
#include <string.h>

#include "map_decode.bb.h"
#include "unity.h"

void setUp(void) {}

void tearDown(void) {}

void test_map_keys_must_be_unique(void);
void test_map_allocation_failure(void);
void test_nested_map_keys(void);

static const uint8_t unique[] = {
    20, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 11, 0, 0, 0, 22, 0, 0, 0,
};

void test_map_keys_must_be_unique(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  uint8_t duplicate[sizeof(unique)];
  memcpy(duplicate, unique, sizeof(unique));
  duplicate[12] = 1;
  Map_decode_Mutable mutable_value = {0};
  Map_decode_Immutable immutable_value = {0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Map_decode_Mutable_decode(context, bebop_view(duplicate, sizeof(duplicate)), &mutable_value)
  );
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED,
      Map_decode_Immutable_decode(
          context, bebop_view(duplicate, sizeof(duplicate)), &immutable_value
      )
  );
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Map_decode_Mutable_decode(context, bebop_view(unique, sizeof(unique)), &mutable_value)
  );
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Map_decode_Immutable_decode(context, bebop_view(unique, sizeof(unique)), &immutable_value)
  );
  TEST_ASSERT_EQUAL_UINT64(2, mutable_value.values.length);
  TEST_ASSERT_EQUAL_UINT64(2, immutable_value.values.length);
  const uint32_t key = 2;
  const uint32_t* value = bebop_map_get(&immutable_value.values, &key);
  TEST_ASSERT_NOT_NULL(value);
  TEST_ASSERT_EQUAL_UINT32(22, *value);
  bebop_context_free(context);
}

void test_map_allocation_failure(void)
{
  Bebop_ContextOptions options = bebop_context_options();
  options.arena_options.initial_block_size = 64;
  options.arena_options.max_block_size = 64;
  Bebop_Context* context = bebop_context_new(&options);
  TEST_ASSERT_NOT_NULL(context);
  Map_decode_Mutable mutable_value = {0};
  Map_decode_Immutable immutable_value = {0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OOM,
      Map_decode_Mutable_decode(context, bebop_view(unique, sizeof(unique)), &mutable_value)
  );
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OOM,
      Map_decode_Immutable_decode(context, bebop_view(unique, sizeof(unique)), &immutable_value)
  );
  const uint8_t empty[] = {4, 0, 0, 0, 0, 0, 0, 0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK,
      Map_decode_Mutable_decode(context, bebop_view(empty, sizeof(empty)), &mutable_value)
  );
  TEST_ASSERT_EQUAL_UINT64(0, mutable_value.values.length);
  bebop_context_free(context);
}

void test_nested_map_keys(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  Bebop_Writer* writer = bebop_context_writer(context, 0);
  TEST_ASSERT_NOT_NULL(writer);
  for (unsigned duplicate = 0; duplicate < 2; ++duplicate) {
    bebop_writer_reset(writer);
    Bebop_BoundaryWriter record;
    Bebop_BoundaryWriter outer_values;
    Bebop_BoundaryWriter keys;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_begin_boundaries(writer, 1, &record));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, 1));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, 9));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_begin_boundaries(writer, 1, &outer_values));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, 2));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_begin_boundaries(writer, 2, &keys));
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, bebop_writer_write_string_body(writer, bebop_string("first"))
    );
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_mark_boundary(writer, &keys, 0));
    const char* second = "second";
    if (duplicate) {
      second = "first";
    }
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, bebop_writer_write_string_body(writer, bebop_string(second))
    );
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_end_boundaries(writer, &keys));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, 11));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, 22));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_end_boundaries(writer, &outer_values));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_end_boundaries(writer, &record));
    Map_decode_Nested value = {0};
    const Bebop_Result result =
        Map_decode_Nested_decode(context, bebop_writer_view(writer), &value);
    if (duplicate) {
      TEST_ASSERT_EQUAL(BEBOP_RESULT_MALFORMED, result);
    } else {
      TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, result);
      const uint32_t key = 9;
      const Bebop_Map* nested = bebop_map_get(&value.values, &key);
      TEST_ASSERT_NOT_NULL(nested);
      TEST_ASSERT_EQUAL_UINT64(2, nested->length);
    }
  }
  bebop_context_free(context);
}

int main(void)
{
  UNITY_BEGIN();
  RUN_TEST(test_map_keys_must_be_unique);
  RUN_TEST(test_map_allocation_failure);
  RUN_TEST(test_nested_map_keys);
  return UNITY_END();
}
