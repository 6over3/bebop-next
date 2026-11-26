#include <string.h>

#include "bebop_wire_codegen.h"
#include "deprecated_fields.bb.h"
#include "unity.h"

void setUp(void) {}

void tearDown(void) {}

static void test_deprecated_fields(void)
{
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);
  const uint8_t tags[] = {1, 33, 255};
  for (size_t i = 0; i < sizeof(tags); ++i) {
    DeprecationWire old = {0};
    BEBOP_SET(old.current, 42);
    if (tags[i] == 1) {
      BEBOP_SET(old.old_text, bebop_string("obsolete"));
    } else if (tags[i] == 33) {
      BEBOP_SET(old.old_block, bebop_string("obsolete"));
    } else {
      BEBOP_SET(old.old_sparse, bebop_string("obsolete"));
    }
    Bebop_Writer* writer = bebop_context_writer(ctx, 0);
    TEST_ASSERT_NOT_NULL(writer);
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, DeprecationWire_encode(writer, &old));
    const Bebop_View encoded = bebop_writer_view(writer);
    uint8_t bytes[256];
    TEST_ASSERT_LESS_OR_EQUAL(sizeof(bytes), encoded.length);
    memcpy(bytes, encoded.data, encoded.length);
    const Bebop_View malformed = {bytes, encoded.length};
    Bebop_MessageIndex index;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_message_index_begin(&index, malformed));
    Bebop_View field;
    bool present;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_message_index_field(&index, tags[i], &field, &present));
    TEST_ASSERT_TRUE(present);
    bytes[(size_t)(field.data - bytes) + field.length - 1] = 255;

    DeprecationCurrent current = {0};
    BEBOP_SET(current.old_text, bebop_string("clear this"));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, DeprecationCurrent_decode(ctx, malformed, &current));
    TEST_ASSERT_FALSE(BEBOP_HAS_VALUE(current.old_text));
    TEST_ASSERT_FALSE(BEBOP_HAS_VALUE(current.old_block));
    TEST_ASSERT_FALSE(BEBOP_HAS_VALUE(current.old_sparse));
    TEST_ASSERT_EQUAL_UINT32(42, BEBOP_VALUE(current.current));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, DeprecationCurrent_verify(malformed));
    const DeprecationCurrent_View view = DeprecationCurrent_view(malformed);
    TEST_ASSERT_FALSE(DeprecationCurrent_has_old_text(view));
    TEST_ASSERT_FALSE(DeprecationCurrent_has_old_block(view));
    TEST_ASSERT_FALSE(DeprecationCurrent_has_old_sparse(view));
    TEST_ASSERT_EQUAL_UINT32(0, DeprecationCurrent_old_text(view).length);
    TEST_ASSERT_EQUAL_UINT32(42, DeprecationCurrent_current(view));

    BEBOP_SET(current.old_text, bebop_string("omit this"));
    BEBOP_SET(current.old_block, bebop_string("omit this"));
    BEBOP_SET(current.old_sparse, bebop_string("omit this"));
    bebop_writer_reset(writer);
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, DeprecationCurrent_encode(writer, &current));
    const Bebop_View fresh = bebop_writer_view(writer);
    TEST_ASSERT_EQUAL(DeprecationCurrent_encoded_size(&current), fresh.length);
    DeprecationWire decoded = {0};
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, DeprecationWire_decode(ctx, fresh, &decoded));
    TEST_ASSERT_FALSE(BEBOP_HAS_VALUE(decoded.old_text));
    TEST_ASSERT_FALSE(BEBOP_HAS_VALUE(decoded.old_block));
    TEST_ASSERT_FALSE(BEBOP_HAS_VALUE(decoded.old_sparse));

    DeprecationEmpty empty = {0};
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, DeprecationEmpty_decode(ctx, malformed, &empty));
    TEST_ASSERT_FALSE(BEBOP_HAS_VALUE(empty.old_text));
    TEST_ASSERT_EQUAL_UINT32(5, DeprecationEmpty_encoded_size(&empty));
  }
  bebop_context_free(ctx);
}

int main(void)
{
  UNITY_BEGIN();
  RUN_TEST(test_deprecated_fields);
  return UNITY_END();
}
