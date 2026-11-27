#include "empty_collections.bb.h"
#include "unity.h"

void setUp(void) {}

void tearDown(void) {}

void test_empty_records_round_trip(void);
void test_empty_record_views(void);

void test_empty_records_round_trip(void)
{
  const uint8_t bytes[] = {3, 0, 0, 0, 2, 0, 0, 0};
  const Bebop_View wire = bebop_view(bytes, sizeof(bytes));
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  Empty_collections_Batch value = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Empty_collections_Batch_decode(context, wire, &value));
  TEST_ASSERT_EQUAL_UINT64(3, value.markers.length);
  TEST_ASSERT_EQUAL_UINT64(2, value.pairs.length);
  TEST_ASSERT_NOT_NULL(value.markers.data);
  TEST_ASSERT_NOT_NULL(value.pairs.data);
  TEST_ASSERT_EQUAL_UINT64(sizeof(bytes), Empty_collections_Batch_encoded_size(&value));
  Bebop_Writer* writer = bebop_context_writer(context, 0);
  TEST_ASSERT_NOT_NULL(writer);
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Empty_collections_Batch_encode(writer, &value));
  const Bebop_View encoded = bebop_writer_view(writer);
  TEST_ASSERT_EQUAL_UINT64(sizeof(bytes), encoded.length);
  TEST_ASSERT_EQUAL_MEMORY(bytes, encoded.data, sizeof(bytes));
  bebop_context_free(context);
}

void test_empty_record_views(void)
{
  const uint8_t bytes[] = {255, 255, 255, 255, 255, 255, 255, 255};
  const Bebop_View wire = bebop_view(bytes, sizeof(bytes));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, Empty_collections_Batch_verify(wire));
  const Empty_collections_Batch_View view = Empty_collections_Batch_view(wire);
  TEST_ASSERT_EQUAL_UINT32(
      UINT32_MAX, Empty_collections_Batch_markers_count(Empty_collections_Batch_markers(view))
  );
  TEST_ASSERT_EQUAL_UINT32(
      UINT32_MAX, Empty_collections_Batch_pairs_count(Empty_collections_Batch_pairs(view))
  );
  const Empty_collections_Marker_View marker =
      Empty_collections_Batch_markers_at(Empty_collections_Batch_markers(view), UINT32_MAX - 1);
  TEST_ASSERT_NOT_NULL(marker.data);
  TEST_ASSERT_EQUAL_UINT64(0, marker.length);
  const Empty_collections_EmptyPair_View pair =
      Empty_collections_Batch_pairs_at(Empty_collections_Batch_pairs(view), UINT32_MAX - 1);
  TEST_ASSERT_NOT_NULL(pair.data);
  TEST_ASSERT_EQUAL_UINT64(0, pair.length);
  TEST_ASSERT_EQUAL_UINT32(
      2, Empty_collections_EmptyPair_values_count(Empty_collections_EmptyPair_values(pair))
  );

  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  Empty_collections_Batch value = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OOM, Empty_collections_Batch_decode(context, wire, &value));
  bebop_context_free(context);
}

int main(void)
{
  UNITY_BEGIN();
  RUN_TEST(test_empty_records_round_trip);
  RUN_TEST(test_empty_record_views);
  return UNITY_END();
}
