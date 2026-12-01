#include <bebop_wire_codegen.h>

#define BEBOP_WIRE_GENERATED_IMPLEMENTATION 1
#include "view_depth.bb.h"
#undef BEBOP_WIRE_GENERATED_IMPLEMENTATION

#include "unity.h"

void setUp(void) {}

void tearDown(void) {}

void test_node_view_depth(void);
void test_union_view_depth(void);

static Bebop_View node_wire(Bebop_Context* context, uint32_t depth, bool array)
{
  Bebop_Writer* writers[] = {
      bebop_context_writer(context, 65536), bebop_context_writer(context, 65536)
  };
  TEST_ASSERT_NOT_NULL(writers[0]);
  TEST_ASSERT_NOT_NULL(writers[1]);
  View_depth_Node empty = {0};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, View_depth_Node_encode(writers[0], &empty));
  Bebop_View wire = bebop_writer_view(writers[0]);
  const uint32_t offset = 0;
  uint8_t tag = 1;
  if (array) {
    tag = 2;
  }
  for (uint32_t i = 0; i < depth; ++i) {
    Bebop_Writer* writer = writers[(i + 1) % 2];
    bebop_writer_reset(writer);
    size_t position;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_begin_length(writer, &position));
    const size_t start = bebop_writer_length(writer);
    if (array) {
      TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_u32(writer, 1));
    }
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, bebop_writer_write_fixed_bytes(writer, bebop_bytes(wire.data, wire.length))
    );
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, bebop_writer_end_indexed_message(writer, position, start, &tag, &offset, 1)
    );
    wire = bebop_writer_view(writer);
  }
  return wire;
}

static Bebop_View tree_wire(Bebop_Context* context, uint32_t depth)
{
  Bebop_Writer* writers[] = {
      bebop_context_writer(context, 65536), bebop_context_writer(context, 65536)
  };
  TEST_ASSERT_NOT_NULL(writers[0]);
  TEST_ASSERT_NOT_NULL(writers[1]);
  const View_depth_Tree leaf = {.discriminator = VIEW_DEPTH_TREE_LEAF};
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, View_depth_Tree_encode(writers[0], &leaf));
  Bebop_View wire = bebop_writer_view(writers[0]);
  const uint8_t tag = 1;
  const uint32_t offset = 0;
  for (uint32_t i = 0; i < depth; ++i) {
    Bebop_Writer* writer = writers[(i + 1) % 2];
    bebop_writer_reset(writer);
    size_t union_position, message_position;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_begin_length(writer, &union_position));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_write_byte(writer, VIEW_DEPTH_TREE_BRANCH));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_begin_length(writer, &message_position));
    const size_t start = bebop_writer_length(writer);
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK, bebop_writer_write_fixed_bytes(writer, bebop_bytes(wire.data, wire.length))
    );
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_OK,
        bebop_writer_end_indexed_message(writer, message_position, start, &tag, &offset, 1)
    );
    const uint32_t length = (uint32_t)(bebop_writer_length(writer) - union_position - 4);
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_writer_end_length(writer, union_position, length));
    wire = bebop_writer_view(writer);
  }
  return wire;
}

void test_node_view_depth(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  for (unsigned array = 0; array < 2; ++array) {
    const Bebop_View shallow = node_wire(context, 16, array != 0);
    View_depth_Node_View view;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, View_depth_Node_view(shallow, &view));
    const Bebop_View deep = node_wire(context, 1024, array != 0);
    TEST_ASSERT_EQUAL(BEBOP_RESULT_MALFORMED, View_depth_Node_view(deep, &view));
    Bebop_Reader reader;
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_reader_init(&reader, NULL, deep));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_MALFORMED, View_depth_Node_view_read(&reader, &view));
    bebop_reader_reset(&reader, shallow);
    TEST_ASSERT_EQUAL(
        BEBOP_RESULT_MALFORMED,
        View_depth_Node_view_read_depth(&reader, &view, BEBOP_WIRE_DEFAULT_MAX_DECODE_DEPTH)
    );
    TEST_ASSERT_EQUAL_UINT64(0, bebop_reader_position(&reader));
    TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, View_depth_Node_view_read(&reader, &view));
  }
  bebop_context_free(context);
}

void test_union_view_depth(void)
{
  Bebop_Context* context = bebop_context_new(NULL);
  TEST_ASSERT_NOT_NULL(context);
  const Bebop_View shallow = tree_wire(context, 16);
  const Bebop_View deep = tree_wire(context, 1024);
  View_depth_Tree_View view;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, View_depth_Tree_view(shallow, &view));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_MALFORMED, View_depth_Tree_view(deep, &view));
  Bebop_Reader reader;
  TEST_ASSERT_EQUAL(BEBOP_RESULT_OK, bebop_reader_init(&reader, NULL, deep));
  TEST_ASSERT_EQUAL(BEBOP_RESULT_MALFORMED, View_depth_Tree_view_read(&reader, &view));
  bebop_context_free(context);
}

int main(void)
{
  UNITY_BEGIN();
  RUN_TEST(test_node_view_depth);
  RUN_TEST(test_union_view_depth);
  return UNITY_END();
}
