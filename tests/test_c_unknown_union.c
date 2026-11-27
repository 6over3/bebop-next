#include <stdint.h>
#include <string.h>

#include "unity.h"
#include "unknown_union.bb.h"

void setUp(void) {}

void tearDown(void) {}

static void test_unknown_payload_roundtrip(void)
{
  const uint8_t discriminators[] = {0, 3, 128, 255};
  for (size_t i = 0; i < sizeof(discriminators); ++i) {
    uint8_t bytes[] = {5, 0, 0, 0, discriminators[i], 0xff, 0, 0x80, 0x42};
    const Bebop_View encoded = {bytes, sizeof(bytes)};
    Bebop_Context* ctx = bebop_context_new(NULL);
    TEST_ASSERT_NOT_NULL(ctx);
    UnknownUnion value = {0};
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, UnknownUnion_decode(ctx, encoded, &value));
    TEST_ASSERT_EQUAL_UINT8(discriminators[i], value.discriminator);
    TEST_ASSERT_EQUAL_PTR(bytes + 5, value.unknown_payload_.data);
    TEST_ASSERT_EQUAL_UINT32(4, value.unknown_payload_.length);
    TEST_ASSERT_EQUAL(sizeof(bytes), UnknownUnion_encoded_size(&value));
    UnknownUnion_View view;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, UnknownUnion_view(encoded, &view));
    TEST_ASSERT_EQUAL_UINT8(discriminators[i], UnknownUnion_discriminator(view));

    Bebop_Writer* writer = bebop_context_writer(ctx, 0);
    TEST_ASSERT_NOT_NULL(writer);
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, UnknownUnion_encode(writer, &value));
    const Bebop_View result = bebop_writer_view(writer);
    TEST_ASSERT_EQUAL(sizeof(bytes), result.length);
    TEST_ASSERT_EQUAL_MEMORY(bytes, result.data, sizeof(bytes));

    UnknownEnvelope envelope = {0};
    BEBOP_SET(envelope.value, &value);
    BEBOP_SET(envelope.sequence, 37);
    bebop_writer_reset(writer);
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, UnknownEnvelope_encode(writer, &envelope));
    UnknownEnvelope decoded = {0};
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, UnknownEnvelope_decode(ctx, bebop_writer_view(writer), &decoded)
    );
    TEST_ASSERT_EQUAL_UINT32(37, BEBOP_VALUE(decoded.sequence));
    const UnknownUnion* nested = BEBOP_VALUE(decoded.value);
    TEST_ASSERT_EQUAL_UINT8(discriminators[i], nested->discriminator);
    TEST_ASSERT_EQUAL_MEMORY(bytes + 5, nested->unknown_payload_.data, 4);
    bebop_context_free(ctx);
  }
}

static void test_empty_unknown_and_known_payloads(void)
{
  const uint8_t empty[] = {1, 0, 0, 0, 255};
  Bebop_Context* ctx = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(ctx);
  UnknownUnion value = {0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK, UnknownUnion_decode(ctx, bebop_view(empty, sizeof(empty)), &value)
  );
  TEST_ASSERT_EQUAL_UINT32(0, value.unknown_payload_.length);
  Bebop_Writer* writer = bebop_context_writer(ctx, 0);
  TEST_ASSERT_NOT_NULL(writer);
  value.unknown_payload_.data = NULL;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, UnknownUnion_encode(writer, &value));
  TEST_ASSERT_EQUAL_MEMORY(empty, bebop_writer_view(writer).data, sizeof(empty));
  value.unknown_payload_.length = UINT32_MAX;
  bebop_writer_reset(writer);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OVERFLOW, UnknownUnion_encode(writer, &value));

  const uint8_t known[] = {5, 0, 0, 0, 2, 42, 0, 0, 0};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_OK, UnknownUnion_decode(ctx, bebop_view(known, sizeof(known)), &value)
  );
  TEST_ASSERT_EQUAL_UINT32(42, value.unknown_payload.value);
  const uint8_t extra[] = {6, 0, 0, 0, 1, 42, 0, 0, 0, 99};
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, UnknownUnion_decode(ctx, bebop_view(extra, sizeof(extra)), &value)
  );
  UnknownUnion_View view;
  TEST_ASSERT_EQUAL(
      BEBOP_RESULT_MALFORMED, UnknownUnion_view(bebop_view(extra, sizeof(extra)), &view)
  );
  const uint8_t short_body[] = {5, 0, 0, 0, 255, 0};
  TEST_ASSERT_NOT_EQUAL(
      BEBOP_RESULT_OK, UnknownUnion_decode(ctx, bebop_view(short_body, sizeof(short_body)), &value)
  );
  bebop_context_free(ctx);
}

int main(void)
{
  UNITY_BEGIN();
  RUN_TEST(test_unknown_payload_roundtrip);
  RUN_TEST(test_empty_unknown_and_known_payloads);
  return UNITY_END();
}
