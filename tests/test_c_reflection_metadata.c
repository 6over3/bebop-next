#include <math.h>
#include <string.h>

#include "reflection.bb.h"
#include "unity.h"

void setUp(void) {}

void tearDown(void) {}

void test_enum_values(void);
void test_decorator_literals(void);
void test_field_metadata(void);
void test_service_metadata(void);

static const BebopReflection_Literal* find_literal(
    const BebopReflection_NamedLiteral* values, uint32_t count, const char* name
)
{
  for (uint32_t i = 0; i < count; ++i) {
    if (strcmp(values[i].name, name) == 0) {
      return &values[i].value;
    }
  }
  TEST_FAIL_MESSAGE("Missing reflected literal");
  return NULL;
}

static void assert_magnitude(Bebop_UInt128 value, uint64_t low, uint64_t high)
{
#if BEBOP_WIRE_HAS_I128
  TEST_ASSERT_EQUAL_UINT64(low, (uint64_t)value);
  TEST_ASSERT_EQUAL_UINT64(high, (uint64_t)(value >> 64));
#else
  TEST_ASSERT_EQUAL_UINT64(low, value.low);
  TEST_ASSERT_EQUAL_UINT64(high, value.high);
#endif
}

void test_enum_values(void)
{
  const BebopReflection_EnumDef* unsigned_enum = &Inspection_Unsigned_refl_descriptor.enum_def;
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_TYPE_UINT64, unsigned_enum->base_type);
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, unsigned_enum->members[0].value_bits);
  const BebopReflection_EnumDef* signed_enum = &Inspection_Signed_refl_descriptor.enum_def;
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_TYPE_INT64, signed_enum->base_type);
  TEST_ASSERT_EQUAL_UINT64(UINT64_C(0x8000000000000000), signed_enum->members[0].value_bits);
  const BebopReflection_Metadata* metadata = &signed_enum->members[2].metadata;
  TEST_ASSERT_EQUAL_UINT32(1, metadata->n_decorators);
  TEST_ASSERT_EQUAL_STRING("bebop.deprecated", metadata->decorators[0]->fqn);
  TEST_ASSERT_TRUE(Inspection_Alias_refl_descriptor.enum_def.is_flags);
  TEST_ASSERT_EQUAL_UINT64(0, Inspection_Alias_refl_descriptor.enum_def.members[1].value_bits);
}

void test_decorator_literals(void)
{
  const BebopReflection_Metadata* metadata = &Inspection_Values_refl_descriptor.metadata;
  TEST_ASSERT_EQUAL_STRING("Values exposed through reflection.", metadata->documentation);
  TEST_ASSERT_EQUAL_UINT32(1, metadata->n_decorators);
  const BebopReflection_Decorator* decorator = metadata->decorators[0];
  TEST_ASSERT_EQUAL_STRING("inspection.metadata", decorator->fqn);
  TEST_ASSERT_EQUAL_UINT32(8, decorator->n_arguments);
  const BebopReflection_Literal* value =
      find_literal(decorator->arguments, decorator->n_arguments, "magnitude");
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_LITERAL_INTEGER, value->kind);
  TEST_ASSERT_FALSE(value->integer.negative);
  assert_magnitude(value->integer.magnitude, UINT64_MAX, UINT64_MAX);
  value = find_literal(decorator->arguments, decorator->n_arguments, "negative");
  TEST_ASSERT_TRUE(value->integer.negative);
  assert_magnitude(value->integer.magnitude, 0, UINT64_C(0x8000000000000000));
  value = find_literal(decorator->arguments, decorator->n_arguments, "text");
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_LITERAL_STRING, value->kind);
  TEST_ASSERT_EQUAL_UINT64(10, value->string.length);
  TEST_ASSERT_EQUAL_MEMORY("left\0right", value->string.data, 10);
  value = find_literal(decorator->arguments, decorator->n_arguments, "id");
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_LITERAL_UUID, value->kind);
  const uint8_t uuid[] = {
      0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
  };
  TEST_ASSERT_EQUAL_MEMORY(uuid, value->uuid.bytes, sizeof(uuid));
  value = find_literal(decorator->arguments, decorator->n_arguments, "at");
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_LITERAL_TIMESTAMP, value->kind);
  TEST_ASSERT_EQUAL_INT64(0, value->timestamp.seconds);
  value = find_literal(decorator->arguments, decorator->n_arguments, "delay");
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_LITERAL_DURATION, value->kind);
  TEST_ASSERT_EQUAL_INT64(1, value->duration.seconds);
  TEST_ASSERT_EQUAL_INT32(500000000, value->duration.nanos);
  value = find_literal(decorator->arguments, decorator->n_arguments, "weight");
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_LITERAL_FLOAT, value->kind);
  TEST_ASSERT_TRUE(signbit(value->floating));
  value = find_literal(decorator->arguments, decorator->n_arguments, "enabled");
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_LITERAL_BOOL, value->kind);
  TEST_ASSERT_TRUE(value->boolean);
  TEST_ASSERT_EQUAL_UINT32(5, decorator->n_exports);
  value = find_literal(decorator->exports, decorator->n_exports, "magnitude");
  assert_magnitude(value->integer.magnitude, UINT64_MAX, UINT64_MAX);
  value = find_literal(decorator->exports, decorator->n_exports, "text");
  TEST_ASSERT_EQUAL_MEMORY("left\0right", value->string.data, 10);
}

void test_field_metadata(void)
{
  const BebopReflection_FieldDescriptor* fields =
      Inspection_Containers_refl_descriptor.message_def.fields;
  TEST_ASSERT_EQUAL_STRING("Retained for compatibility.", fields[0].metadata.documentation);
  TEST_ASSERT_EQUAL_UINT32(1, fields[0].metadata.n_decorators);
  TEST_ASSERT_EQUAL_STRING("bebop.deprecated", fields[0].metadata.decorators[0]->fqn);
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_TYPE_MAP, fields[1].type->kind);
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_TYPE_MAP, fields[1].type->value->kind);
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_TYPE_ARRAY, fields[1].type->value->value->kind);
  TEST_ASSERT_EQUAL_STRING("inspection.Values", fields[1].type->value->value->element->fqn);
  TEST_ASSERT_EQUAL_UINT32(2, fields[2].type->fixed_size);
  TEST_ASSERT_FALSE(fields[2].indirect);
  TEST_ASSERT_TRUE(fields[3].indirect);
  Inspection_Values value = {0};
  Inspection_Containers record = {.optional = BEBOP_SOME(&value)};
  Inspection_Values* reflected;
  memcpy(&reflected, (const char*)&record + fields[3].value_offset, sizeof(reflected));
  TEST_ASSERT_EQUAL_PTR(&value, reflected);
  TEST_ASSERT_TRUE(Inspection_MutableRecord_refl_descriptor.struct_def.is_mutable);
  const BebopReflection_UnionBranchDescriptor* branch =
      Inspection_ReflectChoice_refl_descriptor.union_def.branches;
  TEST_ASSERT_EQUAL_STRING("A reflected value.", branch[0].metadata.documentation);
  TEST_ASSERT_EQUAL_STRING("inspection.Values", branch[0].type_fqn);
}

void test_service_metadata(void)
{
  const BebopReflection_DefinitionDescriptor* svc = &Inspection_Inspector_refl_descriptor;
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_DEF_SERVICE, svc->kind);
  TEST_ASSERT_EQUAL_STRING("Service metadata exposed through reflection.", svc->metadata.documentation);
  TEST_ASSERT_EQUAL_UINT32(1, svc->metadata.n_decorators);
  const BebopReflection_Decorator* decorator = svc->metadata.decorators[0];
  TEST_ASSERT_EQUAL_STRING("inspection.service_info", decorator->fqn);
  const BebopReflection_Literal* label =
      find_literal(decorator->arguments, decorator->n_arguments, "label");
  TEST_ASSERT_EQUAL(BEBOP_REFLECTION_LITERAL_STRING, label->kind);
  TEST_ASSERT_EQUAL_UINT64(9, label->string.length);
  TEST_ASSERT_EQUAL_MEMORY("inspector", label->string.data, 9);
}

int main(void)
{
  UNITY_BEGIN();
  RUN_TEST(test_enum_values);
  RUN_TEST(test_decorator_literals);
  RUN_TEST(test_field_metadata);
  RUN_TEST(test_service_metadata);
  return UNITY_END();
}
