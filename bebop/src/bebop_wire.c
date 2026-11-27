#include <ctype.h>
#include <stdlib.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include "bebop_wire_codegen.h"

typedef struct bebop_wire_arena_block_impl {
  struct bebop_wire_arena_block_impl* next;
#ifdef BEBOP_WIRE_SINGLE_THREADED
  size_t used;
#else
  _Atomic size_t used;
#endif
  size_t capacity;
} bebop_wire_arena_block_impl_t;

typedef struct {
#ifdef BEBOP_WIRE_SINGLE_THREADED
  bebop_wire_arena_block_impl_t* current_block;
  size_t total_allocated;
  size_t total_used;
#else
  _Atomic(bebop_wire_arena_block_impl_t*) current_block;
  _Atomic size_t total_allocated;
  _Atomic size_t total_used;
#endif
  Bebop_ArenaOptions options;
  Bebop_AllocFn alloc;
  void* alloc_ctx;
} bebop_wire_arena_impl_t;

struct Bebop_Context {
  bebop_wire_arena_impl_t* arena;
  Bebop_ContextOptions options;
  uint32_t decode_depth;
};

struct Bebop_Writer {
  uint8_t* buffer;
  uint8_t* current;
  uint8_t* end;
  Bebop_Context* context;
};

static uint32_t bebop_wire_popcount32(uint32_t value)
{
#if defined(__GNUC__) || defined(__clang__)
  return (uint32_t)__builtin_popcount(value);
#elif defined(_MSC_VER)
  return (uint32_t)__popcnt(value);
#else
  value -= (value >> 1) & UINT32_C(0x55555555);
  value = (value & UINT32_C(0x33333333)) + ((value >> 2) & UINT32_C(0x33333333));
  value = (value + (value >> 4)) & UINT32_C(0x0f0f0f0f);
  return (value * UINT32_C(0x01010101)) >> 24;
#endif
}

static uint32_t bebop_wire_ctz32(uint32_t value)
{
#if defined(__GNUC__) || defined(__clang__)
  return (uint32_t)__builtin_ctz(value);
#elif defined(_MSC_VER)
  unsigned long index;
  _BitScanForward(&index, value);
  return (uint32_t)index;
#else
  uint32_t count = 0;
  while ((value & 1u) == 0) {
    value >>= 1;
    count++;
  }
  return count;
#endif
}

static uint16_t bebop_wire_load_u16(const uint8_t* data)
{
#if BEBOP_WIRE_ASSUME_LE
  uint16_t value;
  memcpy(&value, data, sizeof(value));
  return value;
#else
  return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
#endif
}

static uint32_t bebop_wire_load_u32(const uint8_t* data)
{
#if BEBOP_WIRE_ASSUME_LE
  uint32_t value;
  memcpy(&value, data, sizeof(value));
  return value;
#else
  return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16)
      | ((uint32_t)data[3] << 24);
#endif
}

static uint64_t bebop_wire_load_u64(const uint8_t* data)
{
#if BEBOP_WIRE_ASSUME_LE
  uint64_t value;
  memcpy(&value, data, sizeof(value));
  return value;
#else
  const uint32_t low = bebop_wire_load_u32(data);
  const uint32_t high = bebop_wire_load_u32(data + sizeof(low));
  return (uint64_t)low | ((uint64_t)high << 32);
#endif
}

static void bebop_wire_store_u32(uint8_t* data, uint32_t value)
{
#if BEBOP_WIRE_ASSUME_LE
  memcpy(data, &value, sizeof(value));
#else
  data[0] = (uint8_t)value;
  data[1] = (uint8_t)(value >> 8);
  data[2] = (uint8_t)(value >> 16);
  data[3] = (uint8_t)(value >> 24);
#endif
}

static uint32_t bebop_boundary_count(uint32_t count)
{
  if (count == 0) {
    return 0;
  }
  return count - 1;
}

Bebop_Result bebop_reader_read_boundaries(
    Bebop_Reader* reader, uint32_t count, Bebop_BoundaryTable* out
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  const uint8_t* start = reader->current;
  const size_t available = bebop_reader_remaining(reader);
  const uint32_t offsets = bebop_boundary_count(count);
  if (available < sizeof(uint32_t) || offsets > (available - sizeof(uint32_t)) / sizeof(uint32_t)) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t header = sizeof(uint32_t) + (size_t)offsets * sizeof(uint32_t);
  const uint32_t length = bebop_wire_load_u32(start);
  if (length > available - header || header > UINT32_MAX - length || (count == 0 && length != 0)) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint8_t* payload = start + header;
  *out = (Bebop_BoundaryTable) {
      .payload = {payload, length},
      .end_offsets = start + sizeof(uint32_t),
      .count = count,
  };
  reader->current = payload + length;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_boundary_table_validate(const Bebop_BoundaryTable* table)
{
  if (!table) {
    return BEBOP_RESULT_NULL;
  }
  const uint32_t offsets = bebop_boundary_count(table->count);
  uint32_t previous = 0;
  for (uint32_t i = 0; i < offsets; ++i) {
    const uint32_t end = bebop_wire_load_u32(table->end_offsets + (size_t)i * sizeof(uint32_t));
    if (end < previous || end > table->payload.length) {
      return BEBOP_RESULT_MALFORMED;
    }
    previous = end;
  }
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_boundary_table_at(
    const Bebop_BoundaryTable* table, uint32_t index, Bebop_View* out
)
{
  if (!table || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (index >= table->count) {
    return BEBOP_RESULT_INVALID;
  }
  uint32_t start = 0;
  if (index != 0) {
    start = bebop_wire_load_u32(table->end_offsets + (size_t)(index - 1) * sizeof(uint32_t));
  }
  size_t end = table->payload.length;
  if (index + 1 != table->count) {
    end = bebop_wire_load_u32(table->end_offsets + (size_t)index * sizeof(uint32_t));
  }
  if (end < start || end > table->payload.length) {
    return BEBOP_RESULT_MALFORMED;
  }
  *out = (Bebop_View) {table->payload.data + start, end - start};
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_column(
    Bebop_Reader* reader,
    uint32_t count,
    uint32_t stride,
    bool has_boundaries,
    Bebop_SequenceView* out
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (has_boundaries && count != 0) {
    Bebop_BoundaryTable table;
    const Bebop_Result result = bebop_reader_read_boundaries(reader, count, &table);
    if (result == BEBOP_RESULT_OK) {
      *out = (Bebop_SequenceView) {table.payload, table.end_offsets, count};
    }
    return result;
  }
  const uint64_t bytes = (uint64_t)count * stride;
  if (bytes > UINT32_MAX || bytes > bebop_reader_remaining(reader)) {
    return BEBOP_RESULT_MALFORMED;
  }
  *out = (Bebop_SequenceView) {{reader->current, (size_t)bytes}, NULL, count};
  reader->current += (size_t)bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_column_at(
    const Bebop_SequenceView* column, uint32_t index, uint32_t stride, Bebop_View* out
)
{
  if (!column || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (index >= column->count) {
    return BEBOP_RESULT_INVALID;
  }
  if (column->end_offsets) {
    const Bebop_BoundaryTable table = {column->elements, column->end_offsets, column->count};
    return bebop_boundary_table_at(&table, index, out);
  }
  const uint64_t start = (uint64_t)index * stride;
  if (!column->elements.data || start > column->elements.length
      || stride > column->elements.length - start)
  {
    return BEBOP_RESULT_MALFORMED;
  }
  *out = (Bebop_View) {column->elements.data + (size_t)start, stride};
  return BEBOP_RESULT_OK;
}

static bool bebop_message_masks(
    const uint8_t* tags, uint8_t count, uint32_t masks[8], uint8_t* block_mask
)
{
  *block_mask = 0;
  uint8_t previous = 0;
  for (uint16_t i = 0; i < count; ++i) {
    const uint8_t tag = tags[i];
    if (tag <= previous) {
      return false;
    }
    const uint8_t block = (tag - 1u) >> 5;
    *block_mask |= (uint8_t)(1u << block);
    if (masks) {
      masks[block] |= UINT32_C(1) << ((tag - 1u) & 31u);
    }
    previous = tag;
  }
  return true;
}

static int bebop_wire_compare_strings(Bebop_String a, Bebop_String b)
{
  size_t prefix = a.length;
  if (b.length < prefix) {
    prefix = b.length;
  }
  if (prefix != 0) {
    const int order = memcmp(a.data, b.data, prefix);
    if (order != 0) {
      return order;
    }
  }
  return (a.length > b.length) - (a.length < b.length);
}

int bebop_wire_compare_map_key(Bebop_MapKeyKind kind, const void* left, const void* right)
{
#define BEBOP_COMPARE_KEY(key_kind, type) \
  case key_kind: { \
    const type a = *(const type*)left; \
    const type b = *(const type*)right; \
    return (a > b) - (a < b); \
  }
  switch (kind) {
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_BOOL, bool)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_I8, int8_t)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_U8, uint8_t)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_I16, int16_t)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_U16, uint16_t)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_I32, int32_t)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_U32, uint32_t)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_I64, int64_t)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_U64, uint64_t)
#if BEBOP_WIRE_HAS_I128
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_I128, Bebop_Int128)
    BEBOP_COMPARE_KEY(BEBOP_MAP_KEY_U128, Bebop_UInt128)
#else
    case BEBOP_MAP_KEY_I128: {
      const Bebop_Int128 a = *(const Bebop_Int128*)left;
      const Bebop_Int128 b = *(const Bebop_Int128*)right;
      if (a.high != b.high) {
        return (a.high > b.high) - (a.high < b.high);
      }
      return (a.low > b.low) - (a.low < b.low);
    }
    case BEBOP_MAP_KEY_U128: {
      const Bebop_UInt128 a = *(const Bebop_UInt128*)left;
      const Bebop_UInt128 b = *(const Bebop_UInt128*)right;
      if (a.high != b.high) {
        return (a.high > b.high) - (a.high < b.high);
      }
      return (a.low > b.low) - (a.low < b.low);
    }
#endif
    case BEBOP_MAP_KEY_UUID: {
      const Bebop_UUID* a = left;
      const Bebop_UUID* b = right;
      return memcmp(a->bytes, b->bytes, sizeof(a->bytes));
    }
    case BEBOP_MAP_KEY_STRING:
      return bebop_wire_compare_strings(*(const Bebop_String*)left, *(const Bebop_String*)right);
  }
  return 0;
#undef BEBOP_COMPARE_KEY
}

static bool bebop_wire_find_string_key(
    const Bebop_SequenceView* column, Bebop_String key, uint32_t* index
)
{
  if ((column->count > 1 && !column->end_offsets) || (!key.data && key.length != 0)) {
    return false;
  }
  const Bebop_BoundaryTable table = {column->elements, column->end_offsets, column->count};
  uint32_t lower = 0;
  uint32_t upper = table.count;
  while (lower < upper) {
    const uint32_t middle = lower + (upper - lower) / 2;
    Bebop_View slot;
    if (bebop_boundary_table_at(&table, middle, &slot) != BEBOP_RESULT_OK || slot.length == 0
        || slot.data[slot.length - 1] != 0)
    {
      return false;
    }
    const Bebop_String candidate = {(const char*)slot.data, slot.length - 1};
    const int order = bebop_wire_compare_strings(candidate, key);
    if (order < 0) {
      lower = middle + 1;
    } else if (order > 0) {
      upper = middle;
    } else {
      *index = middle;
      return true;
    }
  }
  return false;
}

static int bebop_wire_compare_wide_key(
    Bebop_MapKeyKind kind, const uint8_t* slot, const void* key
)
{
  if (kind == BEBOP_MAP_KEY_UUID) {
    return memcmp(slot, ((const Bebop_UUID*)key)->bytes, 16);
  }

  const uint64_t low = bebop_wire_load_u64(slot);
  const uint64_t high = bebop_wire_load_u64(slot + sizeof(low));
  if (kind == BEBOP_MAP_KEY_I128) {
#if BEBOP_WIRE_HAS_I128
    const Bebop_Int128 candidate = (Bebop_Int128)((Bebop_UInt128)low | ((Bebop_UInt128)high << 64));
#else
    const Bebop_Int128 candidate = {low, (int64_t)high};
#endif
    return bebop_wire_compare_map_key(kind, &candidate, key);
  }
#if BEBOP_WIRE_HAS_I128
  const Bebop_UInt128 candidate = (Bebop_UInt128)low | ((Bebop_UInt128)high << 64);
#else
  const Bebop_UInt128 candidate = {low, high};
#endif
  return bebop_wire_compare_map_key(kind, &candidate, key);
}

bool bebop_wire_find_map_key(
    const Bebop_MapView* map, Bebop_MapKeyKind kind, const void* key, uint32_t* index
)
{
  if (!map || !key || !index || map->count == 0 || map->count != map->keys.count
      || !map->keys.elements.data)
  {
    return false;
  }
  if (kind == BEBOP_MAP_KEY_STRING) {
    return bebop_wire_find_string_key(&map->keys, *(const Bebop_String*)key, index);
  }
  if (map->keys.end_offsets) {
    return false;
  }
  const uint8_t* keys = map->keys.elements.data;
  const uint32_t count = map->count;

#define BEBOP_FIND_PACKED_KEY(key_kind, type, width, load) \
  case key_kind: { \
    if (count > map->keys.elements.length / width) { \
      return false; \
    } \
    const type target = *(const type*)key; \
    uint32_t rank = 0; \
    uint32_t length = count; \
    while (length > 1) { \
      const uint32_t half = length / 2; \
      const uint32_t middle = rank + half; \
      if ((type)load(keys + (size_t)middle * width) <= target) { \
        rank = middle; \
      } \
      length -= half; \
    } \
    if ((type)load(keys + (size_t)rank * width) != target) { \
      return false; \
    } \
    *index = rank; \
    return true; \
  }
#define BEBOP_LOAD_KEY_BYTE(data) (*(data))
  switch (kind) {
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_BOOL, bool, 1, BEBOP_LOAD_KEY_BYTE)
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_I8, int8_t, 1, BEBOP_LOAD_KEY_BYTE)
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_U8, uint8_t, 1, BEBOP_LOAD_KEY_BYTE)
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_I16, int16_t, 2, bebop_wire_load_u16)
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_U16, uint16_t, 2, bebop_wire_load_u16)
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_I32, int32_t, 4, bebop_wire_load_u32)
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_U32, uint32_t, 4, bebop_wire_load_u32)
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_I64, int64_t, 8, bebop_wire_load_u64)
    BEBOP_FIND_PACKED_KEY(BEBOP_MAP_KEY_U64, uint64_t, 8, bebop_wire_load_u64)
    case BEBOP_MAP_KEY_I128:
    case BEBOP_MAP_KEY_U128:
    case BEBOP_MAP_KEY_UUID:
      break;
    default:
      return false;
  }
#undef BEBOP_LOAD_KEY_BYTE
#undef BEBOP_FIND_PACKED_KEY

  if (count > map->keys.elements.length / 16) {
    return false;
  }
  uint32_t lower = 0;
  uint32_t upper = count;
  while (lower < upper) {
    const uint32_t middle = lower + (upper - lower) / 2;
    const uint8_t* slot = keys + (size_t)middle * 16;
    const int order = bebop_wire_compare_wide_key(kind, slot, key);
    if (order < 0) {
      lower = middle + 1;
    } else if (order > 0) {
      upper = middle;
    } else {
      *index = middle;
      return true;
    }
  }
  return false;
}

#define BEBOP_MAP_SORT_COMPARE(name, kind) \
  static int bebop_map_sort_##name(const void* left, const void* right) \
  { \
    const Bebop_MapSlot* a = left; \
    const Bebop_MapSlot* b = right; \
    return bebop_wire_compare_map_key(kind, a->key, b->key); \
  }
BEBOP_MAP_SORT_COMPARE(boolean, BEBOP_MAP_KEY_BOOL)
BEBOP_MAP_SORT_COMPARE(i8, BEBOP_MAP_KEY_I8)
BEBOP_MAP_SORT_COMPARE(u8, BEBOP_MAP_KEY_U8)
BEBOP_MAP_SORT_COMPARE(i16, BEBOP_MAP_KEY_I16)
BEBOP_MAP_SORT_COMPARE(u16, BEBOP_MAP_KEY_U16)
BEBOP_MAP_SORT_COMPARE(i32, BEBOP_MAP_KEY_I32)
BEBOP_MAP_SORT_COMPARE(u32, BEBOP_MAP_KEY_U32)
BEBOP_MAP_SORT_COMPARE(i64, BEBOP_MAP_KEY_I64)
BEBOP_MAP_SORT_COMPARE(u64, BEBOP_MAP_KEY_U64)
BEBOP_MAP_SORT_COMPARE(i128, BEBOP_MAP_KEY_I128)
BEBOP_MAP_SORT_COMPARE(u128, BEBOP_MAP_KEY_U128)
BEBOP_MAP_SORT_COMPARE(string, BEBOP_MAP_KEY_STRING)
BEBOP_MAP_SORT_COMPARE(uuid, BEBOP_MAP_KEY_UUID)
#undef BEBOP_MAP_SORT_COMPARE

void bebop_writer_release_map_order(Bebop_Writer* writer, Bebop_MapSort* order)
{
  if (order->entries != order->local) {
    bebop_wire_arena_impl_t* arena = writer->context->arena;
    arena->alloc(order->entries, order->count * sizeof(Bebop_MapSlot), 0, arena->alloc_ctx);
  }
}

Bebop_Result bebop_writer_sort_map(
    Bebop_Writer* writer, const Bebop_Map* map, Bebop_MapKeyKind kind, Bebop_MapSort* out
)
{
  static int (*const compare[])(const void*, const void*) = {
      [BEBOP_MAP_KEY_BOOL] = bebop_map_sort_boolean,
      [BEBOP_MAP_KEY_I8] = bebop_map_sort_i8,
      [BEBOP_MAP_KEY_U8] = bebop_map_sort_u8,
      [BEBOP_MAP_KEY_I16] = bebop_map_sort_i16,
      [BEBOP_MAP_KEY_U16] = bebop_map_sort_u16,
      [BEBOP_MAP_KEY_I32] = bebop_map_sort_i32,
      [BEBOP_MAP_KEY_U32] = bebop_map_sort_u32,
      [BEBOP_MAP_KEY_I64] = bebop_map_sort_i64,
      [BEBOP_MAP_KEY_U64] = bebop_map_sort_u64,
      [BEBOP_MAP_KEY_I128] = bebop_map_sort_i128,
      [BEBOP_MAP_KEY_U128] = bebop_map_sort_u128,
      [BEBOP_MAP_KEY_STRING] = bebop_map_sort_string,
      [BEBOP_MAP_KEY_UUID] = bebop_map_sort_uuid,
  };
  if (!writer || !map || !out) {
    return BEBOP_RESULT_NULL;
  }
  if ((unsigned)kind >= BEBOP_ARRAY_COUNT(compare)) {
    return BEBOP_RESULT_INVALID;
  }
  if (map->length > UINT32_MAX || map->length > SIZE_MAX / sizeof(Bebop_MapSlot)) {
    return BEBOP_RESULT_OVERFLOW;
  }
  out->count = map->length;
  out->entries = out->local;
  if (out->count > BEBOP_ARRAY_COUNT(out->local)) {
    bebop_wire_arena_impl_t* arena = writer->context->arena;
    out->entries = arena->alloc(NULL, 0, out->count * sizeof(Bebop_MapSlot), arena->alloc_ctx);
    if (!out->entries) {
      return BEBOP_RESULT_OOM;
    }
  }

  Bebop_MapIter iter;
  bebop_map_iter_init(&iter, map);
  bool ordered = true;
  for (size_t i = 0; i < out->count; ++i) {
    Bebop_MapSlot* slot = &out->entries[i];
    if (!bebop_map_iter_next(&iter, &slot->key, &slot->value)) {
      bebop_writer_release_map_order(writer, out);
      return BEBOP_RESULT_INVALID;
    }
    if (ordered && i != 0 && compare[kind](slot - 1, slot) >= 0) {
      ordered = false;
    }
  }
  if (!ordered) {
    qsort(out->entries, out->count, sizeof(*out->entries), compare[kind]);
    for (size_t i = 1; i < out->count; ++i) {
      if (compare[kind](&out->entries[i - 1], &out->entries[i]) == 0) {
        bebop_writer_release_map_order(writer, out);
        return BEBOP_RESULT_INVALID;
      }
    }
  }
  return BEBOP_RESULT_OK;
}

static inline size_t bebop_wire_arena_alignment(void)
{
#if defined(_MSC_VER)
  const size_t fundamental = __alignof(max_align_t);
  const size_t integer = __alignof(Bebop_UInt128);
#else
  const size_t fundamental = _Alignof(max_align_t);
  const size_t integer = _Alignof(Bebop_UInt128);
#endif
  if (integer > fundamental) {
    return integer;
  }
  return fundamental;
}

static inline size_t bebop_wire_arena_overhead(void)
{
  return sizeof(bebop_wire_arena_block_impl_t) + bebop_wire_arena_alignment() - 1;
}

static uint8_t* bebop_wire_arena_data(bebop_wire_arena_block_impl_t* block)
{
  const uintptr_t start = (uintptr_t)(block + 1);
  return (uint8_t*)((start + bebop_wire_arena_alignment() - 1)
                    & ~(uintptr_t)(bebop_wire_arena_alignment() - 1));
}

static size_t bebop_wire_align_size(size_t size, size_t alignment)
{
  return (size + alignment - 1) & ~(alignment - 1);
}

static bebop_wire_arena_block_impl_t* bebop_wire_arena_allocate_block(
    const bebop_wire_arena_impl_t* arena, size_t min_size
)
{
  size_t capacity = arena->options.initial_block_size;
  const size_t required = bebop_wire_align_size(min_size, bebop_wire_arena_alignment());

  if (required > arena->options.max_block_size) {
    return NULL;
  }
  if (capacity < required) {
    capacity = required;
  }
  if (capacity > arena->options.max_block_size) {
    capacity = arena->options.max_block_size;
  }

  if (capacity > SIZE_MAX - bebop_wire_arena_overhead()) {
    return NULL;
  }
  const size_t total_size = bebop_wire_arena_overhead() + capacity;

  bebop_wire_arena_block_impl_t* block =
      (bebop_wire_arena_block_impl_t*)arena->alloc(NULL, 0, total_size, arena->alloc_ctx);
  if (!block) {
    return NULL;
  }

  block->next = NULL;
  BEBOP_WIRE_ATOMIC_INIT(&block->used, 0);
  block->capacity = capacity;
  return block;
}

static bebop_wire_arena_impl_t* bebop_wire_arena_create(const Bebop_ArenaOptions* options)
{
  if (!options) {
    return NULL;
  }
  assert(options->allocator.alloc);

  void* alloc_ctx = options->allocator.ctx;
  bebop_wire_arena_impl_t* arena = (bebop_wire_arena_impl_t*)options->allocator.alloc(
      NULL, 0, sizeof(bebop_wire_arena_impl_t), alloc_ctx
  );
  if (!arena) {
    return NULL;
  }

  arena->options = *options;
  arena->alloc = options->allocator.alloc;
  arena->alloc_ctx = alloc_ctx;
  BEBOP_WIRE_ATOMIC_INIT(&arena->current_block, NULL);
  BEBOP_WIRE_ATOMIC_INIT(&arena->total_allocated, 0);
  BEBOP_WIRE_ATOMIC_INIT(&arena->total_used, 0);

  return arena;
}

static void bebop_wire_arena_destroy(bebop_wire_arena_impl_t* arena)
{
  if (!arena) {
    return;
  }

  const Bebop_AllocFn alloc = arena->alloc;
  void* ctx = arena->alloc_ctx;

  bebop_wire_arena_block_impl_t* block = BEBOP_WIRE_ATOMIC_LOAD(&arena->current_block);
  while (block) {
    bebop_wire_arena_block_impl_t* next = block->next;
    alloc(block, bebop_wire_arena_overhead() + block->capacity, 0, ctx);
    block = next;
  }

  alloc(arena, sizeof(bebop_wire_arena_impl_t), 0, ctx);
}

static void bebop_wire_arena_reset(bebop_wire_arena_impl_t* arena)
{
  if (!arena) {
    return;
  }

  bebop_wire_arena_block_impl_t* block = BEBOP_WIRE_ATOMIC_LOAD(&arena->current_block);
  while (block) {
    bebop_wire_arena_block_impl_t* next = block->next;
    arena->alloc(block, bebop_wire_arena_overhead() + block->capacity, 0, arena->alloc_ctx);
    block = next;
  }

  BEBOP_WIRE_ATOMIC_STORE(&arena->current_block, NULL);
  BEBOP_WIRE_ATOMIC_STORE(&arena->total_allocated, 0);
  BEBOP_WIRE_ATOMIC_STORE(&arena->total_used, 0);
}

static void* bebop_wire_arena_alloc(bebop_wire_arena_impl_t* arena, size_t size)
{
  if (!arena || size == 0) {
    return NULL;
  }

  if (size > SIZE_MAX - (bebop_wire_arena_alignment() - 1)) {
    return NULL;
  }
  size_t aligned_size = bebop_wire_align_size(size, bebop_wire_arena_alignment());

  while (true) {
    bebop_wire_arena_block_impl_t* current = BEBOP_WIRE_ATOMIC_LOAD(&arena->current_block);

    if (!current || aligned_size > current->capacity - BEBOP_WIRE_ATOMIC_LOAD(&current->used)) {
      bebop_wire_arena_block_impl_t* new_block =
          bebop_wire_arena_allocate_block(arena, aligned_size);
      if (!new_block) {
        return NULL;
      }

      new_block->next = current;

      if (BEBOP_WIRE_ATOMIC_CAS_WEAK(&arena->current_block, &current, new_block)) {
        current = new_block;
        BEBOP_WIRE_ATOMIC_FETCH_ADD(
            &arena->total_allocated, bebop_wire_arena_overhead() + new_block->capacity
        );
      } else {
        arena->alloc(
            new_block, bebop_wire_arena_overhead() + new_block->capacity, 0, arena->alloc_ctx
        );
        continue;
      }
    }

    size_t old_used = BEBOP_WIRE_ATOMIC_LOAD(&current->used);
    if (aligned_size <= current->capacity - old_used) {
      if (BEBOP_WIRE_ATOMIC_CAS_WEAK(&current->used, &old_used, old_used + aligned_size)) {
        BEBOP_WIRE_ATOMIC_FETCH_ADD(&arena->total_used, aligned_size);
        return bebop_wire_arena_data(current) + old_used;
      }
    } else {
      continue;
    }
  }
}

static void* bebop_wire_arena_realloc(
    bebop_wire_arena_impl_t* arena, void* ptr, size_t old_size, size_t new_size
)
{
  if (!ptr) {
    return bebop_wire_arena_alloc(arena, new_size);
  }
  if (new_size == 0) {
    return NULL;
  }
  if (new_size <= old_size) {
    return ptr;
  }
  if (new_size > SIZE_MAX - (bebop_wire_arena_alignment() - 1)) {
    return NULL;
  }

  const size_t aligned_old = bebop_wire_align_size(old_size, bebop_wire_arena_alignment());
  const size_t aligned_new = bebop_wire_align_size(new_size, bebop_wire_arena_alignment());

  bebop_wire_arena_block_impl_t* current = BEBOP_WIRE_ATOMIC_LOAD(&arena->current_block);
  if (current) {
    const uint8_t* block_data = bebop_wire_arena_data(current);
    size_t used = BEBOP_WIRE_ATOMIC_LOAD(&current->used);

    // Check if ptr is the topmost allocation - can extend in place
    if ((uint8_t*)ptr + aligned_old == block_data + used) {
      const size_t extra = aligned_new - aligned_old;
      if (extra <= current->capacity - used) {
        size_t new_used = used + extra;
        if (BEBOP_WIRE_ATOMIC_CAS_WEAK(&current->used, &used, new_used)) {
          BEBOP_WIRE_ATOMIC_FETCH_ADD(&arena->total_used, (ptrdiff_t)extra);
          return ptr;
        }
      }
    }
  }

  // Not topmost or doesn't fit - alloc new and copy
  void* new_ptr = bebop_wire_arena_alloc(arena, new_size);
  if (new_ptr) {
    memcpy(new_ptr, ptr, old_size);
  }
  return new_ptr;
}

static void* bebop_default_alloc(void* ptr, size_t old_size, size_t new_size, void* context)
{
  (void)old_size;
  (void)context;
  if (new_size == 0) {
    free(ptr);
    return NULL;
  }
  return realloc(ptr, new_size);
}

Bebop_Context* bebop_context_new(const Bebop_ContextOptions* options)
{
  Bebop_ContextOptions resolved = options ? *options : bebop_context_options();
  if (!resolved.arena_options.allocator.alloc) {
    resolved.arena_options.allocator.alloc = bebop_default_alloc;
  }

  const Bebop_AllocFn alloc_fn = resolved.arena_options.allocator.alloc;
  void* alloc_ctx = resolved.arena_options.allocator.ctx;

  Bebop_Context* context = (Bebop_Context*)alloc_fn(NULL, 0, sizeof(Bebop_Context), alloc_ctx);
  if (!context) {
    return NULL;
  }

  context->arena = bebop_wire_arena_create(&resolved.arena_options);
  if (!context->arena) {
    alloc_fn(context, sizeof(Bebop_Context), 0, alloc_ctx);
    return NULL;
  }

  context->options = resolved;
  context->decode_depth = 0;
  return context;
}

void bebop_context_free(Bebop_Context* context)
{
  if (!context) {
    return;
  }

  const Bebop_AllocFn alloc_fn = context->arena->alloc;
  void* alloc_ctx = context->arena->alloc_ctx;
  bebop_wire_arena_destroy(context->arena);
  alloc_fn(context, sizeof(Bebop_Context), 0, alloc_ctx);
}

void bebop_context_reset(Bebop_Context* context)
{
  if (!context) {
    return;
  }
  bebop_wire_arena_reset(context->arena);
  context->decode_depth = 0;
}

Bebop_Result bebop_context_enter_decode(Bebop_Context* context)
{
  if (BEBOP_WIRE_UNLIKELY(!context)) {
    return BEBOP_RESULT_NULL;
  }
  uint32_t max_depth = context->options.max_decode_depth;
  if (max_depth == 0) {
    max_depth = BEBOP_WIRE_DEFAULT_MAX_DECODE_DEPTH;
  }
  if (BEBOP_WIRE_UNLIKELY(context->decode_depth >= max_depth)) {
    return BEBOP_RESULT_MALFORMED;
  }
  context->decode_depth++;
  return BEBOP_RESULT_OK;
}

void bebop_context_leave_decode(Bebop_Context* context)
{
  if (context && context->decode_depth > 0) {
    context->decode_depth--;
  }
}

size_t bebop_context_allocated(const Bebop_Context* context)
{
  return context ? BEBOP_WIRE_ATOMIC_LOAD(&context->arena->total_allocated) : 0;
}

size_t bebop_context_used(const Bebop_Context* context)
{
  return context ? BEBOP_WIRE_ATOMIC_LOAD(&context->arena->total_used) : 0;
}

Bebop_Reader* bebop_context_reader(Bebop_Context* context, Bebop_View source)
{
  if (!context || !source.data) {
    return NULL;
  }

  Bebop_Reader* reader =
      (Bebop_Reader*)bebop_wire_arena_alloc(context->arena, sizeof(Bebop_Reader));
  if (!reader) {
    return NULL;
  }

  if (bebop_reader_init(reader, context, source) != BEBOP_RESULT_OK) {
    return NULL;
  }
  return reader;
}

Bebop_Result bebop_reader_init(Bebop_Reader* reader, Bebop_Context* context, Bebop_View source)
{
  if (!reader || !source.data) {
    return BEBOP_RESULT_NULL;
  }
  if (source.length > UINT32_MAX) {
    return BEBOP_RESULT_OVERFLOW;
  }
  reader->start = source.data;
  reader->current = source.data;
  reader->end = source.data + source.length;
  reader->context = context;
  return BEBOP_RESULT_OK;
}

void bebop_reader_reset(Bebop_Reader* reader, Bebop_View source)
{
  if (!reader || !source.data || source.length > UINT32_MAX) {
    return;
  }
  reader->start = source.data;
  reader->current = source.data;
  reader->end = source.data + source.length;
}

void bebop_reader_seek(Bebop_Reader* reader, const uint8_t* position)
{
  if (!reader) {
    return;
  }
  if (position >= reader->start && position <= reader->end) {
    reader->current = position;
  }
}

void bebop_reader_skip(Bebop_Reader* reader, size_t amount)
{
  if (!reader) {
    return;
  }
  if (amount <= (size_t)(reader->end - reader->current)) {
    reader->current += amount;
  }
}

Bebop_Result bebop_reader_read_byte(Bebop_Reader* reader, uint8_t* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint8_t) > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

  *out = *reader->current++;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_u16(Bebop_Reader* reader, uint16_t* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint16_t) > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

  *out = bebop_wire_load_u16(reader->current);
  reader->current += sizeof(uint16_t);
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_u32(Bebop_Reader* reader, uint32_t* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint32_t) > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

  *out = bebop_wire_load_u32(reader->current);
  reader->current += sizeof(uint32_t);
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_u64(Bebop_Reader* reader, uint64_t* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint64_t) > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

  *out = bebop_wire_load_u64(reader->current);
  reader->current += sizeof(uint64_t);
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_i8(Bebop_Reader* reader, int8_t* out)
{
  return bebop_reader_read_byte(reader, (uint8_t*)out);
}

Bebop_Result bebop_reader_read_i16(Bebop_Reader* reader, int16_t* out)
{
  return bebop_reader_read_u16(reader, (uint16_t*)out);
}

Bebop_Result bebop_reader_read_i32(Bebop_Reader* reader, int32_t* out)
{
  return bebop_reader_read_u32(reader, (uint32_t*)out);
}

Bebop_Result bebop_reader_read_i64(Bebop_Reader* reader, int64_t* out)
{
  return bebop_reader_read_u64(reader, (uint64_t*)out);
}

Bebop_Result bebop_reader_read_bool(Bebop_Reader* reader, bool* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }

  uint8_t byte;
  const Bebop_Result result = bebop_reader_read_byte(reader, &byte);
  if (BEBOP_WIRE_LIKELY(result == BEBOP_RESULT_OK)) {
    *out = byte != 0;
  }
  return result;
}

Bebop_Result bebop_reader_read_f16(Bebop_Reader* reader, Bebop_Float16* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint16_t) > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, sizeof(uint16_t));
  reader->current += sizeof(uint16_t);
#else
  uint16_t bits;
  const uint16_t b0 = *reader->current++;
  const uint16_t b1 = *reader->current++;
  bits = (b1 << 8) | b0;
  memcpy(out, &bits, sizeof(uint16_t));
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_bf16(Bebop_Reader* reader, Bebop_BFloat16* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint16_t) > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, sizeof(uint16_t));
  reader->current += sizeof(uint16_t);
#else
  uint16_t bits;
  const uint16_t b0 = *reader->current++;
  const uint16_t b1 = *reader->current++;
  bits = (b1 << 8) | b0;
  memcpy(out, &bits, sizeof(uint16_t));
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_f32(Bebop_Reader* reader, float* out)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }

  uint32_t bits;
  const Bebop_Result result = bebop_reader_read_u32(reader, &bits);
  if (BEBOP_WIRE_LIKELY(result == BEBOP_RESULT_OK)) {
    memcpy(out, &bits, sizeof(float));
  }
  return result;
}

Bebop_Result bebop_reader_read_f64(Bebop_Reader* reader, double* out)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }

  uint64_t bits;
  const Bebop_Result result = bebop_reader_read_u64(reader, &bits);
  if (BEBOP_WIRE_LIKELY(result == BEBOP_RESULT_OK)) {
    memcpy(out, &bits, sizeof(double));
  }
  return result;
}

Bebop_Result bebop_reader_read_i128(Bebop_Reader* reader, Bebop_Int128* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(16 > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

#if BEBOP_WIRE_HAS_I128
  uint64_t low, high;
  memcpy(&low, reader->current, sizeof(uint64_t));
  memcpy(&high, reader->current + 8, sizeof(uint64_t));
  *out = (Bebop_Int128)((Bebop_UInt128)low | ((Bebop_UInt128)high << 64));
  reader->current += 16;
#else
  memcpy(out, reader->current, 16);
  reader->current += 16;
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_u128(Bebop_Reader* reader, Bebop_UInt128* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(16 > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

#if BEBOP_WIRE_HAS_I128
  uint64_t low, high;
  memcpy(&low, reader->current, sizeof(uint64_t));
  memcpy(&high, reader->current + 8, sizeof(uint64_t));
  *out = (Bebop_UInt128)low | ((Bebop_UInt128)high << 64);
  reader->current += 16;
#else
  memcpy(out, reader->current, 16);
  reader->current += 16;
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_uuid(Bebop_Reader* reader, Bebop_UUID* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(16 > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }
  memcpy(out->bytes, reader->current, 16);
  reader->current += 16;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_timestamp(Bebop_Reader* reader, Bebop_Timestamp* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(16 > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

  memcpy(out, reader->current, 16);
  reader->current += 16;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_duration(Bebop_Reader* reader, Bebop_Duration* out)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !out)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(12 > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }

  memcpy(out, reader->current, 12);
  reader->current += 12;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_length(Bebop_Reader* reader, uint32_t* out)
{
  const Bebop_Result result = bebop_reader_read_u32(reader, out);
  if (BEBOP_WIRE_LIKELY(result == BEBOP_RESULT_OK)) {
    if (BEBOP_WIRE_UNLIKELY(*out > (size_t)(reader->end - reader->current))) {
      return BEBOP_RESULT_MALFORMED;
    }
  }
  return result;
}

Bebop_Result bebop_reader_read_string(Bebop_Reader* reader, Bebop_String* out)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }

  uint32_t length;
  const Bebop_Result result = bebop_reader_read_u32(reader, &length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  // length + 1 wraps to 0 on 32-bit size_t when length == UINT32_MAX
  const size_t remaining = (size_t)(reader->end - reader->current);
  if (BEBOP_WIRE_UNLIKELY((size_t)length >= remaining)) {
    return BEBOP_RESULT_MALFORMED;
  }
  if (BEBOP_WIRE_UNLIKELY(reader->current[length] != 0)) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total = (size_t)length + 1;

  out->data = (const char*)reader->current;
  out->length = length;
  reader->current += total;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_string_body(Bebop_Reader* reader, Bebop_String* out)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  const size_t remaining = bebop_reader_remaining(reader);
  if (remaining == 0 || reader->end[-1] != 0) {
    return BEBOP_RESULT_MALFORMED;
  }
  *out = (Bebop_String) {(const char*)reader->current, remaining - 1};
  reader->current = reader->end;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_bytes(Bebop_Reader* reader, Bebop_Bytes* out)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }

  uint32_t length;
  const Bebop_Result result = bebop_reader_read_length(reader, &length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  out->data = reader->current;
  out->length = length;
  reader->current += length;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_bytes(
    Bebop_Reader* reader, size_t byte_count, Bebop_Bytes* out
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(byte_count > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }
  out->data = reader->current;
  out->length = byte_count;
  reader->current += byte_count;
  return BEBOP_RESULT_OK;
}

static Bebop_Result bebop_message_index_read(
    Bebop_Reader* reader, Bebop_MessageIndex* out, bool validate
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  const uint8_t* start = reader->current;
  const size_t length = bebop_reader_remaining(reader);
  if (length < 6) {
    return BEBOP_RESULT_MALFORMED;
  }

  const uint32_t payload_size = bebop_wire_load_u32(start);
  const uint8_t count = start[4];
  const uint8_t block_mask = start[5];
  const size_t block_size = 5u * bebop_wire_popcount32(block_mask);
  const size_t header = 6u + block_size + 4u * bebop_boundary_count(count);
  if (header > length || payload_size > length - header || header > UINT32_MAX - payload_size
      || (count == 0 && (payload_size != 0 || block_mask != 0)) || (count != 0 && block_mask == 0))
  {
    return BEBOP_RESULT_MALFORMED;
  }

  const uint8_t* blocks = start + 6;
  const uint8_t* payload = start + header;
  const Bebop_BoundaryTable fields = {{payload, payload_size}, blocks + block_size, count};
  if (validate) {
    uint32_t rank = 0;
    const uint8_t* block = blocks;
    for (uint32_t pending = block_mask; pending != 0; pending &= pending - 1) {
      const uint32_t bits = bebop_wire_load_u32(block + 1);
      if (block[0] != rank || bits == 0 || (pending == 0x80 && (bits & UINT32_C(0x80000000)) != 0))
      {
        return BEBOP_RESULT_MALFORMED;
      }
      rank += bebop_wire_popcount32(bits);
      block += 5;
    }
    if (rank != count || bebop_boundary_table_validate(&fields) != BEBOP_RESULT_OK) {
      return BEBOP_RESULT_MALFORMED;
    }
  }

  *out = (Bebop_MessageIndex) {.fields = fields, .blocks = blocks, .block_mask = block_mask};
  reader->current = payload + payload_size;
  return BEBOP_RESULT_OK;
}

static Bebop_Result bebop_message_index_open(
    Bebop_MessageIndex* out, Bebop_View encoded, bool validate
)
{
  Bebop_Reader reader;
  Bebop_Result result = bebop_reader_init(&reader, NULL, encoded);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  result = bebop_message_index_read(&reader, out, validate);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  if (reader.current != reader.end) {
    return BEBOP_RESULT_MALFORMED;
  }
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_message_index_init(Bebop_MessageIndex* out, Bebop_View encoded)
{
  return bebop_message_index_open(out, encoded, true);
}

Bebop_Result bebop_message_index_begin(Bebop_MessageIndex* out, Bebop_View encoded)
{
  return bebop_message_index_open(out, encoded, false);
}

Bebop_Result bebop_reader_read_message_index(Bebop_Reader* reader, Bebop_MessageIndex* out)
{
  return bebop_message_index_read(reader, out, true);
}

Bebop_Result bebop_message_index_field_at(
    const Bebop_MessageIndex* index, uint8_t rank, Bebop_View* field
)
{
  if (!index) {
    return BEBOP_RESULT_NULL;
  }
  return bebop_boundary_table_at(&index->fields, rank, field);
}

Bebop_Result bebop_message_index_field(
    const Bebop_MessageIndex* index, uint8_t tag, Bebop_View* field, bool* present
)
{
  if (!index || !field || !present) {
    return BEBOP_RESULT_NULL;
  }
  *field = (Bebop_View) {NULL, 0};
  *present = false;
  if (tag == 0) {
    return BEBOP_RESULT_OK;
  }

  const uint32_t block_bit = UINT32_C(1) << ((tag - 1u) >> 5);
  if ((index->block_mask & block_bit) == 0) {
    return BEBOP_RESULT_OK;
  }
  const uint8_t* block =
      index->blocks + 5u * bebop_wire_popcount32(index->block_mask & (block_bit - 1u));
  const uint32_t mask = bebop_wire_load_u32(block + 1);
  const uint32_t bit = UINT32_C(1) << ((tag - 1u) & 31u);
  if ((mask & bit) == 0) {
    return BEBOP_RESULT_OK;
  }

  const uint32_t rank = block[0] + bebop_wire_popcount32(mask & (bit - 1u));
  const Bebop_Result result = bebop_boundary_table_at(&index->fields, rank, field);
  if (result == BEBOP_RESULT_OK) {
    *present = true;
  }
  return result;
}

void bebop_message_field_iterator_init(
    Bebop_MessageFieldIterator* iterator, const Bebop_MessageIndex* index
)
{
  if (!iterator) {
    return;
  }
  *iterator = (Bebop_MessageFieldIterator) {.index = index};
  if (index) {
    iterator->block_entry = index->blocks;
    iterator->pending_blocks = index->block_mask;
  }
}

Bebop_Result bebop_message_field_iterator_next(
    Bebop_MessageFieldIterator* iterator, uint8_t* tag, Bebop_View* field, bool* present
)
{
  if (!iterator || !iterator->index || !tag || !field || !present) {
    return BEBOP_RESULT_NULL;
  }
  *present = false;
  const Bebop_BoundaryTable* fields = &iterator->index->fields;
  if (iterator->rank == fields->count) {
    return BEBOP_RESULT_OK;
  }
  if (iterator->pending_tags == 0) {
    if (iterator->pending_blocks == 0) {
      return BEBOP_RESULT_MALFORMED;
    }
    iterator->tag_base = (uint8_t)(32u * bebop_wire_ctz32(iterator->pending_blocks));
    iterator->pending_blocks &= iterator->pending_blocks - 1u;
    iterator->pending_tags = bebop_wire_load_u32(iterator->block_entry + 1);
    iterator->block_entry += 5;
    if (iterator->pending_tags == 0) {
      return BEBOP_RESULT_MALFORMED;
    }
  }

  const Bebop_Result result = bebop_boundary_table_at(fields, iterator->rank, field);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  *tag = (uint8_t)(iterator->tag_base + bebop_wire_ctz32(iterator->pending_tags) + 1u);
  iterator->pending_tags &= iterator->pending_tags - 1u;
  ++iterator->rank;
  *present = true;
  return BEBOP_RESULT_OK;
}

Bebop_Writer* bebop_context_writer(Bebop_Context* context, size_t capacity)
{
  if (!context) {
    return NULL;
  }

  Bebop_Writer* restrict writer =
      (Bebop_Writer*)bebop_wire_arena_alloc(context->arena, sizeof(Bebop_Writer));
  if (!writer) {
    return NULL;
  }

  size_t buffer_size = capacity > context->options.initial_writer_size
      ? capacity
      : context->options.initial_writer_size;
  if (buffer_size > UINT32_MAX) {
    return NULL;
  }
  if (buffer_size == 0) {
    buffer_size = 1;
  }
  uint8_t* buffer = (uint8_t*)bebop_wire_arena_alloc(context->arena, buffer_size);
  if (!buffer) {
    return NULL;
  }

  writer->buffer = buffer;
  writer->current = buffer;
  writer->end = buffer + buffer_size;
  writer->context = context;
  return writer;
}

void bebop_writer_reset(Bebop_Writer* restrict writer)
{
  if (!writer) {
    return;
  }
  writer->current = writer->buffer;
}

Bebop_Result bebop_writer_reserve(Bebop_Writer* restrict writer, size_t additional_bytes)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_LIKELY(additional_bytes <= (size_t)(writer->end - writer->current))) {
    return BEBOP_RESULT_OK;
  }

  const size_t current_size = (size_t)(writer->end - writer->buffer);
  const size_t used_size = (size_t)(writer->current - writer->buffer);
  if (BEBOP_WIRE_UNLIKELY(additional_bytes > UINT32_MAX - used_size)) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t target_size = used_size + additional_bytes;
  size_t new_size = current_size > 0 ? current_size : 16;

  while (new_size < target_size) {
    if (BEBOP_WIRE_UNLIKELY(new_size > UINT32_MAX / 2)) {
      new_size = target_size;
      break;
    }
    new_size *= 2;
  }

  uint8_t* new_buffer = (uint8_t*)bebop_wire_arena_alloc(writer->context->arena, new_size);
  if (!new_buffer) {
    return BEBOP_RESULT_OOM;
  }

  memcpy(new_buffer, writer->buffer, used_size);
  writer->buffer = new_buffer;
  writer->current = new_buffer + used_size;
  writer->end = new_buffer + new_size;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_byte(Bebop_Writer* restrict writer, uint8_t value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(1 > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, 1);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  *writer->current++ = value;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_u16(Bebop_Writer* restrict writer, uint16_t value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint16_t) > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, sizeof(uint16_t));
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, &value, sizeof(uint16_t));
  writer->current += sizeof(uint16_t);
#else
  *writer->current++ = value;
  *writer->current++ = value >> 8;
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_u32(Bebop_Writer* restrict writer, uint32_t value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint32_t) > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, sizeof(uint32_t));
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, &value, sizeof(uint32_t));
  writer->current += sizeof(uint32_t);
#else
  *writer->current++ = value;
  *writer->current++ = value >> 8;
  *writer->current++ = value >> 16;
  *writer->current++ = value >> 24;
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_u64(Bebop_Writer* restrict writer, uint64_t value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint64_t) > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, sizeof(uint64_t));
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, &value, sizeof(uint64_t));
  writer->current += sizeof(uint64_t);
#else
  *writer->current++ = value;
  *writer->current++ = value >> 0x08;
  *writer->current++ = value >> 0x10;
  *writer->current++ = value >> 0x18;
  *writer->current++ = value >> 0x20;
  *writer->current++ = value >> 0x28;
  *writer->current++ = value >> 0x30;
  *writer->current++ = value >> 0x38;
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_i8(Bebop_Writer* restrict writer, int8_t value)
{
  return bebop_writer_write_byte(writer, (uint8_t)value);
}

Bebop_Result bebop_writer_write_i16(Bebop_Writer* restrict writer, int16_t value)
{
  return bebop_writer_write_u16(writer, (uint16_t)value);
}

Bebop_Result bebop_writer_write_i32(Bebop_Writer* restrict writer, int32_t value)
{
  return bebop_writer_write_u32(writer, (uint32_t)value);
}

Bebop_Result bebop_writer_write_i64(Bebop_Writer* restrict writer, int64_t value)
{
  return bebop_writer_write_u64(writer, (uint64_t)value);
}

Bebop_Result bebop_writer_write_bool(Bebop_Writer* restrict writer, bool value)
{
  return bebop_writer_write_byte(writer, value ? 1 : 0);
}

Bebop_Result bebop_writer_write_f16(Bebop_Writer* restrict writer, Bebop_Float16 value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint16_t) > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, sizeof(uint16_t));
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, &value, sizeof(uint16_t));
  writer->current += sizeof(uint16_t);
#else
  uint16_t bits;
  memcpy(&bits, &value, sizeof(uint16_t));
  *writer->current++ = (uint8_t)bits;
  *writer->current++ = (uint8_t)(bits >> 8);
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_bf16(Bebop_Writer* restrict writer, Bebop_BFloat16 value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(sizeof(uint16_t) > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, sizeof(uint16_t));
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, &value, sizeof(uint16_t));
  writer->current += sizeof(uint16_t);
#else
  uint16_t bits;
  memcpy(&bits, &value, sizeof(uint16_t));
  *writer->current++ = (uint8_t)bits;
  *writer->current++ = (uint8_t)(bits >> 8);
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_f32(Bebop_Writer* restrict writer, float value)
{
  uint32_t bits;
  memcpy(&bits, &value, sizeof(float));
  return bebop_writer_write_u32(writer, bits);
}

Bebop_Result bebop_writer_write_f64(Bebop_Writer* restrict writer, double value)
{
  uint64_t bits;
  memcpy(&bits, &value, sizeof(double));
  return bebop_writer_write_u64(writer, bits);
}

Bebop_Result bebop_writer_write_i128(Bebop_Writer* restrict writer, Bebop_Int128 value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(16 > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, 16);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_HAS_I128
  const Bebop_UInt128 uval = (Bebop_UInt128)value;
  const uint64_t low = (uint64_t)uval;
  const uint64_t high = (uint64_t)(uval >> 64);
  memcpy(writer->current, &low, sizeof(uint64_t));
  memcpy(writer->current + 8, &high, sizeof(uint64_t));
#else
  memcpy(writer->current, &value, 16);
#endif
  writer->current += 16;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_u128(Bebop_Writer* restrict writer, Bebop_UInt128 value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(16 > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, 16);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_HAS_I128
  const uint64_t low = (uint64_t)value;
  const uint64_t high = (uint64_t)(value >> 64);
  memcpy(writer->current, &low, sizeof(uint64_t));
  memcpy(writer->current + 8, &high, sizeof(uint64_t));
#else
  memcpy(writer->current, &value, 16);
#endif
  writer->current += 16;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_uuid(Bebop_Writer* restrict writer, Bebop_UUID value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(16 > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, 16);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
  memcpy(writer->current, value.bytes, 16);
  writer->current += 16;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_timestamp(Bebop_Writer* restrict writer, Bebop_Timestamp value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(16 > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, 16);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, &value, 16);
  writer->current += 16;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_duration(Bebop_Writer* restrict writer, Bebop_Duration value)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(12 > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, 12);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, &value, 12);
  writer->current += 12;
  return BEBOP_RESULT_OK;
}

static Bebop_Result bebop_writer_put_string_body(Bebop_Writer* restrict writer, Bebop_String value)
{
  const size_t total = value.length + 1;
  if (BEBOP_WIRE_UNLIKELY(total > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, value.data, value.length);
  writer->current[value.length] = '\0';
  writer->current += total;

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_string_body(Bebop_Writer* restrict writer, Bebop_String value)
{
  if (!writer || !value.data) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(value.length >= UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }
  return bebop_writer_put_string_body(writer, value);
}

Bebop_Result bebop_writer_write_string(Bebop_Writer* restrict writer, Bebop_String value)
{
  if (!writer || !value.data) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(value.length > UINT32_MAX - sizeof(uint32_t) - 1)) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)value.length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }
  return bebop_writer_put_string_body(writer, value);
}

Bebop_Result bebop_writer_write_bytes(Bebop_Writer* restrict writer, Bebop_Bytes value)
{
  if (!writer || !value.data) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(value.length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)value.length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (value.length > 0) {
    if (BEBOP_WIRE_UNLIKELY(value.length > (size_t)(writer->end - writer->current))) {
      result = bebop_writer_reserve(writer, value.length);
      if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
        return result;
      }
    }

    memcpy(writer->current, value.data, value.length);
    writer->current += value.length;
  }

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_bytes(Bebop_Writer* restrict writer, Bebop_Bytes value)
{
  if (!writer || !value.data) {
    return BEBOP_RESULT_NULL;
  }
  if (value.length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(value.length > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, value.length);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, value.data, value.length);
  writer->current += value.length;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_f32_array(
    Bebop_Writer* restrict writer, const float* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(float))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(float);

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_f32(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_f64_array(
    Bebop_Writer* restrict writer, const double* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(double))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(double);

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_f64(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_u16_array(
    Bebop_Writer* restrict writer, const uint16_t* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(uint16_t))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(uint16_t);

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_u16(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_i16_array(
    Bebop_Writer* restrict writer, const int16_t* data, size_t length
)
{
  return bebop_writer_write_u16_array(writer, (const uint16_t*)data, length);
}

Bebop_Result bebop_writer_write_u32_array(
    Bebop_Writer* restrict writer, const uint32_t* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(uint32_t))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(uint32_t);

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_u32(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_i32_array(
    Bebop_Writer* restrict writer, const int32_t* data, size_t length
)
{
  return bebop_writer_write_u32_array(writer, (const uint32_t*)data, length);
}

Bebop_Result bebop_writer_write_u64_array(
    Bebop_Writer* restrict writer, const uint64_t* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(uint64_t))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(uint64_t);

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_u64(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_i64_array(
    Bebop_Writer* restrict writer, const int64_t* data, size_t length
)
{
  return bebop_writer_write_u64_array(writer, (const uint64_t*)data, length);
}

Bebop_Result bebop_writer_write_i8_array(
    Bebop_Writer* restrict writer, const int8_t* data, size_t length
)
{
  return bebop_writer_write_bytes(writer, bebop_bytes(data, length));
}

Bebop_Result bebop_writer_write_u8_array(
    Bebop_Writer* restrict writer, const uint8_t* data, size_t length
)
{
  return bebop_writer_write_bytes(writer, bebop_bytes(data, length));
}

Bebop_Result bebop_writer_write_f16_array(
    Bebop_Writer* restrict writer, const Bebop_Float16* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(Bebop_Float16))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(Bebop_Float16);

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_f16(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_bf16_array(
    Bebop_Writer* restrict writer, const Bebop_BFloat16* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(Bebop_BFloat16))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(Bebop_BFloat16);

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_bf16(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_i128_array(
    Bebop_Writer* restrict writer, const Bebop_Int128* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  const size_t total_bytes = length * 16;

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_i128(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_u128_array(
    Bebop_Writer* restrict writer, const Bebop_UInt128* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  const size_t total_bytes = length * 16;

  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < length; i++) {
    result = bebop_writer_write_u128(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_bool_array(
    Bebop_Writer* restrict writer, const bool* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, length);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  for (size_t i = 0; i < length; i++) {
    *writer->current++ = data[i] ? 1 : 0;
  }

  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_uuid_array(
    Bebop_Writer* restrict writer, const Bebop_UUID* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(Bebop_UUID))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(Bebop_UUID);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_timestamp_array(
    Bebop_Writer* restrict writer, const Bebop_Timestamp* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(Bebop_Timestamp))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(Bebop_Timestamp);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_duration_array(
    Bebop_Writer* restrict writer, const Bebop_Duration* data, size_t length
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(length > UINT32_MAX)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_write_u32(writer, (uint32_t)length);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  if (length == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(length > SIZE_MAX / sizeof(Bebop_Duration))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = length * sizeof(Bebop_Duration);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_u8_array(
    Bebop_Writer* restrict writer, const uint8_t* data, size_t count
)
{
  return bebop_writer_write_fixed_bytes(writer, bebop_bytes(data, count));
}

Bebop_Result bebop_writer_write_fixed_i8_array(
    Bebop_Writer* restrict writer, const int8_t* data, size_t count
)
{
  return bebop_writer_write_fixed_bytes(writer, bebop_bytes(data, count));
}

Bebop_Result bebop_writer_write_fixed_bool_array(
    Bebop_Writer* restrict writer, const bool* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, count);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, data, count);
  writer->current += count;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_u16_array(
    Bebop_Writer* restrict writer, const uint16_t* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(uint16_t))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(uint16_t);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_u16(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_i16_array(
    Bebop_Writer* restrict writer, const int16_t* data, size_t count
)
{
  return bebop_writer_write_fixed_u16_array(writer, (const uint16_t*)data, count);
}

Bebop_Result bebop_writer_write_fixed_u32_array(
    Bebop_Writer* restrict writer, const uint32_t* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(uint32_t))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(uint32_t);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_u32(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_i32_array(
    Bebop_Writer* restrict writer, const int32_t* data, size_t count
)
{
  return bebop_writer_write_fixed_u32_array(writer, (const uint32_t*)data, count);
}

Bebop_Result bebop_writer_write_fixed_u64_array(
    Bebop_Writer* restrict writer, const uint64_t* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(uint64_t))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(uint64_t);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_u64(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_i64_array(
    Bebop_Writer* restrict writer, const int64_t* data, size_t count
)
{
  return bebop_writer_write_fixed_u64_array(writer, (const uint64_t*)data, count);
}

Bebop_Result bebop_writer_write_fixed_f16_array(
    Bebop_Writer* restrict writer, const Bebop_Float16* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(Bebop_Float16))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(Bebop_Float16);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_f16(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_bf16_array(
    Bebop_Writer* restrict writer, const Bebop_BFloat16* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(Bebop_BFloat16))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(Bebop_BFloat16);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_bf16(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_f32_array(
    Bebop_Writer* restrict writer, const float* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(float))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(float);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_f32(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_f64_array(
    Bebop_Writer* restrict writer, const double* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(double))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(double);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_f64(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_i128_array(
    Bebop_Writer* restrict writer, const Bebop_Int128* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(Bebop_Int128))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(Bebop_Int128);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_i128(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_u128_array(
    Bebop_Writer* restrict writer, const Bebop_UInt128* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(Bebop_UInt128))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(Bebop_UInt128);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_writer_write_u128(writer, data[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_uuid_array(
    Bebop_Writer* restrict writer, const Bebop_UUID* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(Bebop_UUID))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(Bebop_UUID);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_timestamp_array(
    Bebop_Writer* restrict writer, const Bebop_Timestamp* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(Bebop_Timestamp))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(Bebop_Timestamp);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_write_fixed_duration_array(
    Bebop_Writer* restrict writer, const Bebop_Duration* data, size_t count
)
{
  if (BEBOP_WIRE_UNLIKELY(!writer || !data)) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }

  if (BEBOP_WIRE_UNLIKELY(count > SIZE_MAX / sizeof(Bebop_Duration))) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t total_bytes = count * sizeof(Bebop_Duration);
  if (BEBOP_WIRE_UNLIKELY(total_bytes > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, total_bytes);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }

  memcpy(writer->current, data, total_bytes);
  writer->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_u8_array(Bebop_Reader* reader, uint8_t* out, size_t count)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }
  memcpy(out, reader->current, count);
  reader->current += count;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_i8_array(Bebop_Reader* reader, int8_t* out, size_t count)
{
  return bebop_reader_read_fixed_u8_array(reader, (uint8_t*)out, count);
}

Bebop_Result bebop_reader_read_fixed_bool_array(Bebop_Reader* reader, bool* out, size_t count)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }
  memcpy(out, reader->current, count);
  reader->current += count;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_u16_array(Bebop_Reader* reader, uint16_t* out, size_t count)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(uint16_t))) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(uint16_t);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_u16(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_i16_array(Bebop_Reader* reader, int16_t* out, size_t count)
{
  return bebop_reader_read_fixed_u16_array(reader, (uint16_t*)out, count);
}

Bebop_Result bebop_reader_read_fixed_u32_array(Bebop_Reader* reader, uint32_t* out, size_t count)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(uint32_t))) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(uint32_t);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_u32(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_i32_array(Bebop_Reader* reader, int32_t* out, size_t count)
{
  return bebop_reader_read_fixed_u32_array(reader, (uint32_t*)out, count);
}

Bebop_Result bebop_reader_read_fixed_u64_array(Bebop_Reader* reader, uint64_t* out, size_t count)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(uint64_t))) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(uint64_t);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_u64(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_i64_array(Bebop_Reader* reader, int64_t* out, size_t count)
{
  return bebop_reader_read_fixed_u64_array(reader, (uint64_t*)out, count);
}

Bebop_Result bebop_reader_read_fixed_f16_array(
    Bebop_Reader* reader, Bebop_Float16* out, size_t count
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(Bebop_Float16)))
  {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(Bebop_Float16);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_f16(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_bf16_array(
    Bebop_Reader* reader, Bebop_BFloat16* out, size_t count
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(Bebop_BFloat16)))
  {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(Bebop_BFloat16);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_bf16(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_f32_array(Bebop_Reader* reader, float* out, size_t count)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(float))) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(float);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_f32(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_f64_array(Bebop_Reader* reader, double* out, size_t count)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(double))) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(double);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_f64(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_i128_array(
    Bebop_Reader* reader, Bebop_Int128* out, size_t count
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(Bebop_Int128))) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(Bebop_Int128);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_i128(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_u128_array(
    Bebop_Reader* reader, Bebop_UInt128* out, size_t count
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(Bebop_UInt128)))
  {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(Bebop_UInt128);

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
#else
  for (size_t i = 0; i < count; i++) {
    Bebop_Result result = bebop_reader_read_u128(reader, &out[i]);
    if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
      return result;
    }
  }
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_uuid_array(Bebop_Reader* reader, Bebop_UUID* out, size_t count)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(Bebop_UUID))) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(Bebop_UUID);
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_timestamp_array(
    Bebop_Reader* reader, Bebop_Timestamp* out, size_t count
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(Bebop_Timestamp)))
  {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(Bebop_Timestamp);
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_fixed_duration_array(
    Bebop_Reader* reader, Bebop_Duration* out, size_t count
)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (BEBOP_WIRE_UNLIKELY(count > (size_t)(reader->end - reader->current) / sizeof(Bebop_Duration)))
  {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t total_bytes = count * sizeof(Bebop_Duration);
  memcpy(out, reader->current, total_bytes);
  reader->current += total_bytes;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_begin_length(Bebop_Writer* restrict writer, size_t* position)
{
  if (!writer || !position) {
    return BEBOP_RESULT_NULL;
  }

  *position = bebop_writer_length(writer);
  return bebop_writer_write_u32(writer, 0);
}

Bebop_Result bebop_writer_end_length(
    Bebop_Writer* restrict writer, size_t position, uint32_t length
)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  const size_t written = bebop_writer_length(writer);
  if (BEBOP_WIRE_UNLIKELY(written < sizeof(uint32_t) || position > written - sizeof(uint32_t))) {
    return BEBOP_RESULT_MALFORMED;
  }

#if BEBOP_WIRE_ASSUME_LE
  memcpy(writer->buffer + position, &length, sizeof(uint32_t));
#else
  writer->buffer[position++] = length;
  writer->buffer[position++] = length >> 8;
  writer->buffer[position++] = length >> 16;
  writer->buffer[position++] = length >> 24;
#endif
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_begin_boundaries(
    Bebop_Writer* writer, uint32_t count, Bebop_BoundaryWriter* table
)
{
  if (!writer || !table) {
    return BEBOP_RESULT_NULL;
  }
  const uint32_t offsets = bebop_boundary_count(count);
  if (offsets > (UINT32_MAX - sizeof(uint32_t)) / sizeof(uint32_t)) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t header = sizeof(uint32_t) + (size_t)offsets * sizeof(uint32_t);
  const Bebop_Result result = bebop_writer_reserve(writer, header);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  const size_t start = bebop_writer_length(writer);
  writer->current += header;
  *table = (Bebop_BoundaryWriter) {
      .length_position = start,
      .payload_position = start + header,
      .count = count,
  };
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_writer_mark_boundary(
    Bebop_Writer* writer, const Bebop_BoundaryWriter* table, uint32_t index
)
{
  if (!writer || !table) {
    return BEBOP_RESULT_NULL;
  }
  const size_t written = bebop_writer_length(writer);
  if (index >= bebop_boundary_count(table->count) || written < table->payload_position) {
    return BEBOP_RESULT_INVALID;
  }
  if (written - table->length_position > UINT32_MAX) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t position =
      table->payload_position - sizeof(uint32_t) * (bebop_boundary_count(table->count) - index);
  return bebop_writer_end_length(writer, position, (uint32_t)(written - table->payload_position));
}

Bebop_Result bebop_writer_end_boundaries(Bebop_Writer* writer, const Bebop_BoundaryWriter* table)
{
  if (!writer || !table) {
    return BEBOP_RESULT_NULL;
  }
  const size_t written = bebop_writer_length(writer);
  if (written < table->payload_position) {
    return BEBOP_RESULT_INVALID;
  }
  const size_t payload = written - table->payload_position;
  if (table->count == 0 && payload != 0) {
    return BEBOP_RESULT_INVALID;
  }
  if (written - table->length_position > UINT32_MAX) {
    return BEBOP_RESULT_OVERFLOW;
  }
  return bebop_writer_end_length(writer, table->length_position, (uint32_t)payload);
}

size_t bebop_indexed_message_size(
    size_t payload_size, const uint8_t* sorted_tags, uint8_t field_count
)
{
  uint8_t block_mask;
  if ((field_count != 0 && !sorted_tags) || (field_count == 0 && payload_size != 0)
      || !bebop_message_masks(sorted_tags, field_count, NULL, &block_mask))
  {
    return SIZE_MAX;
  }
  const size_t header =
      6u + 5u * bebop_wire_popcount32(block_mask) + 4u * bebop_boundary_count(field_count);
  if (payload_size > UINT32_MAX - header) {
    return SIZE_MAX;
  }
  return header + payload_size;
}

Bebop_Result bebop_writer_begin_message(
    Bebop_Writer* writer, const uint8_t* tags, uint8_t count, Bebop_BoundaryWriter* table
)
{
  if (!writer || !table || (count != 0 && !tags)) {
    return BEBOP_RESULT_NULL;
  }
  uint32_t masks[8] = {0};
  uint8_t block_mask;
  if (!bebop_message_masks(tags, count, masks, &block_mask)) {
    return BEBOP_RESULT_INVALID;
  }
  const size_t header =
      6u + 5u * bebop_wire_popcount32(block_mask) + 4u * bebop_boundary_count(count);
  const Bebop_Result result = bebop_writer_reserve(writer, header);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }

  const size_t start = bebop_writer_length(writer);
  uint8_t* output = writer->current + sizeof(uint32_t);
  *output++ = count;
  *output++ = block_mask;
  uint8_t rank = 0;
  for (uint32_t pending = block_mask; pending != 0; pending &= pending - 1) {
    const uint32_t bits = masks[bebop_wire_ctz32(pending)];
    *output++ = rank;
    bebop_wire_store_u32(output, bits);
    output += sizeof(uint32_t);
    rank = (uint8_t)(rank + bebop_wire_popcount32(bits));
  }
  writer->current += header;
  *table = (Bebop_BoundaryWriter) {
      .length_position = start,
      .payload_position = start + header,
      .count = count,
  };
  return BEBOP_RESULT_OK;
}

static const uint8_t bebop__wire_ascii_to_hex[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  2,  3,
    4, 5, 6, 7, 8, 9, 0, 0, 0, 0, 0, 0, 0, 10, 11, 12, 13, 14, 15, 0,  0,  0,  0,  0,  0,  0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  10, 11, 12, 13, 14, 15, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
    /* rest are zeros */
};

static const char bebop__wire_hex_chars[16] = {
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'
};

Bebop_UUID bebop_uuid_parse(const char* str)
{
  Bebop_UUID uuid = {0};
  if (!str) {
    return uuid;
  }

  const char* s = str;
  int byte_idx = 0;

  while (*s && byte_idx < 16) {
    if (*s == '-') {
      s++;
      continue;
    }
    if (!*(s + 1)) {
      return (Bebop_UUID) {0};
    }
    // The lookup table maps invalid characters to 0; reject them instead of
    // silently producing a wrong UUID.
    if (!isxdigit((unsigned char)s[0]) || !isxdigit((unsigned char)s[1])) {
      return (Bebop_UUID) {0};
    }

    const uint8_t high = bebop__wire_ascii_to_hex[(uint8_t)*s++];
    const uint8_t low = bebop__wire_ascii_to_hex[(uint8_t)*s++];
    uuid.bytes[byte_idx++] = (uint8_t)((high << 4) | low);
  }

  if (byte_idx != 16) {
    return (Bebop_UUID) {0};
  }
  return uuid;
}

size_t bebop_uuid_format(Bebop_UUID uuid, char* buf, size_t len)
{
  if (!buf || len < BEBOP_WIRE_UUID_STR_LEN + 1) {
    return 0;
  }

  char* p = buf;
  for (int i = 0; i < 16; i++) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      *p++ = '-';
    }
    *p++ = bebop__wire_hex_chars[(uuid.bytes[i] >> 4) & 0xF];
    *p++ = bebop__wire_hex_chars[uuid.bytes[i] & 0xF];
  }
  *p = '\0';

  return BEBOP_WIRE_UUID_STR_LEN;
}

Bebop_ContextOptions bebop_context_options(void)
{
  const Bebop_ContextOptions options = {
      .arena_options =
          {.initial_block_size = 4096,
           .max_block_size = 1048576,
           .allocator = {.alloc = bebop_default_alloc, .ctx = NULL}},
      .initial_writer_size = 1024,
      .max_decode_depth = BEBOP_WIRE_DEFAULT_MAX_DECODE_DEPTH
  };
  return options;
}

size_t bebop_reader_position(const Bebop_Reader* reader)
{
  return reader ? (size_t)(reader->current - reader->start) : 0;
}

const uint8_t* bebop_reader_data(const Bebop_Reader* reader)
{
  return reader ? reader->current : NULL;
}

size_t bebop_reader_remaining(const Bebop_Reader* reader)
{
  return reader ? (size_t)(reader->end - reader->current) : 0;
}

Bebop_Result bebop_reader_push_limit(Bebop_Reader* reader, uint32_t len, const uint8_t** old_end)
{
  if (BEBOP_WIRE_UNLIKELY(!reader || !old_end)) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY((size_t)len > (size_t)(reader->end - reader->current))) {
    return BEBOP_RESULT_MALFORMED;
  }
  *old_end = reader->end;
  reader->end = reader->current + len;
  return BEBOP_RESULT_OK;
}

void bebop_reader_pop_limit(Bebop_Reader* reader, const uint8_t* old_end)
{
  if (reader && old_end && old_end >= reader->end) {
    reader->end = old_end;
  }
}

size_t bebop_writer_length(const Bebop_Writer* restrict writer)
{
  return writer ? (size_t)(writer->current - writer->buffer) : 0;
}

Bebop_View bebop_writer_view(const Bebop_Writer* restrict writer)
{
  return writer ? (Bebop_View) {writer->buffer, (size_t)(writer->current - writer->buffer)}
                : (Bebop_View) {NULL, 0};
}

size_t bebop_writer_available(const Bebop_Writer* restrict writer)
{
  return writer ? (size_t)(writer->end - writer->current) : 0;
}

Bebop_String bebop_string(const char* str)
{
  const Bebop_String view = {str, str ? strlen(str) : 0};
  return view;
}

bool bebop_string_equal(Bebop_String a, Bebop_String b)
{
  return a.length == b.length && (a.length == 0 || memcmp(a.data, b.data, a.length) == 0);
}

bool bebop_uuid_equal(Bebop_UUID a, Bebop_UUID b)
{
  return memcmp(&a, &b, sizeof(Bebop_UUID)) == 0;
}

void* bebop_context_alloc(Bebop_Context* context, size_t size)
{
  return context ? bebop_wire_arena_alloc(context->arena, size) : NULL;
}

void* bebop_context_realloc(Bebop_Context* context, void* ptr, size_t old_size, size_t new_size)
{
  return context ? bebop_wire_arena_realloc(context->arena, ptr, old_size, new_size) : NULL;
}

void* bebop_context_alloc_array(Bebop_Context* context, size_t count, size_t elem_size)
{
  if (!context || (elem_size != 0 && count > SIZE_MAX / elem_size)) {
    return NULL;
  }
  return bebop_wire_arena_alloc(context->arena, count * elem_size);
}

// #region Map Implementation (SwissTable)
//
// Based on Google's SwissTable / Abseil flat_hash_map
// Reference: CppCon 2017 - Matt Kulukundis
// https://abseil.io/about/design/swisstables

#define BEBOP_MAP_GROUP_SIZE 8
#define BEBOP_MAP_INITIAL_CAPACITY 8
#define BEBOP_MAP_LOAD_FACTOR 7  // 7/8 = 87.5%

// Control byte values
#define CTRL_EMPTY ((int8_t)-128)  // 0b10000000 - slot never used
#define CTRL_DELETED ((int8_t)-2)  // 0b11111110 - tombstone

// Extract H1 (upper 57 bits) and H2 (lower 7 bits) from hash
#define H1(hash) ((hash) >> 7)
#define H2(hash) ((int8_t)((hash) & 0x7F))

// Check if control byte is full (has a key)
#define CTRL_IS_FULL(c) ((c) >= 0)
#define CTRL_IS_EMPTY_OR_DELETED(c) ((c) < 0)

// Portable SWAR (SIMD Within A Register) for 8 bytes at a time
// Find bytes matching h2 in a 64-bit word
static inline uint64_t bebop__map_match_h2(uint64_t ctrl_word, int8_t h2)
{
  const uint64_t broadcast = 0x0101010101010101ULL * (uint8_t)h2;
  const uint64_t diff = ctrl_word ^ broadcast;
  // Find zero bytes using the null-byte detection trick
  return (diff - 0x0101010101010101ULL) & ~diff & 0x8080808080808080ULL;
}

// Find empty slots (0x80) in a 64-bit control word
static inline uint64_t bebop__map_match_empty(uint64_t ctrl_word)
{
  // Empty = 0x80, Deleted = 0xFE, Full = 0x00-0x7F
  // Empty has bit pattern 10000000, only one with bit 7 set and bit 0 clear
  return ctrl_word & ~(ctrl_word << 1) & 0x8080808080808080ULL;
}

// Find empty or deleted slots
static inline uint64_t bebop__map_match_empty_or_deleted(uint64_t ctrl_word)
{
  // Both empty (0x80) and deleted (0xFE) have high bit set
  return ctrl_word & 0x8080808080808080ULL;
}

// Count trailing zeros in match result, divided by 8 to get slot index
static inline size_t bebop__map_match_first(uint64_t match)
{
  if (match == 0) {
    return BEBOP_MAP_GROUP_SIZE;
  }
#if defined(__GNUC__) || defined(__clang__)
  return (size_t)__builtin_ctzll(match) / 8;
#elif defined(_MSC_VER)
  unsigned long idx;
  _BitScanForward64(&idx, match);
  return idx / 8;
#else
  size_t n = 0;
  while (!(match & 0xFF)) {
    match >>= 8;
    n++;
  }
  return n;
#endif
}

// Triangular probing sequence: 0, 1, 3, 6, 10, 15, ...
// probe(i) = i * (i + 1) / 2
static inline size_t bebop__map_probe_offset(size_t i)
{
  return (i * (i + 1)) / 2;
}

static bool bebop__map_grow(Bebop_Map* m);

// Clear bits up to and including the matched position (to advance to next
// match)
static inline uint64_t bebop__map_clear_match(uint64_t match, size_t offset)
{
  const size_t shift = (offset + 1) * 8;
  return (shift < 64) ? (match & ~((1ULL << shift) - 1)) : 0;
}

void* bebop_map_get(const Bebop_Map* m, const void* key)
{
  if (!m || !m->ctrl || m->length == 0) {
    return NULL;
  }

  const uint64_t h = m->hash(key);
  const int8_t h2 = H2(h);
  const size_t mask = m->capacity - 1;
  const size_t start = H1(h) & mask;
  const size_t max_probes = m->capacity / BEBOP_MAP_GROUP_SIZE + 2;

  for (size_t probe = 0; probe < max_probes; probe++) {
    size_t group_start = (start + bebop__map_probe_offset(probe)) & mask;
    // Align to group boundary
    group_start &= ~(size_t)(BEBOP_MAP_GROUP_SIZE - 1);

    uint64_t ctrl_word;
    memcpy(&ctrl_word, m->ctrl + group_start, sizeof(ctrl_word));

    // Find slots matching H2
    uint64_t match = bebop__map_match_h2(ctrl_word, h2);
    while (match) {
      const size_t offset = bebop__map_match_first(match);
      const size_t idx = group_start + offset;
      if (m->eq(m->slots[idx].key, key)) {
        return m->slots[idx].value;
      }
      match &= match - 1;  // clear lowest set bit-group
      match = bebop__map_clear_match(match, offset);
    }

    // If any empty slot found, key doesn't exist
    if (bebop__map_match_empty(ctrl_word)) {
      return NULL;
    }
  }
  return NULL;
}

bool bebop_map_set(Bebop_Map* m, void* key, void* value)
{
  if (!m) {
    return false;
  }

  if (m->growth_left == 0) {
    if (!bebop__map_grow(m)) {
      return false;
    }
  }

  const uint64_t h = m->hash(key);
  const int8_t h2 = H2(h);
  const size_t mask = m->capacity - 1;
  const size_t start = H1(h) & mask;
  const size_t max_probes = m->capacity / BEBOP_MAP_GROUP_SIZE + 2;

  size_t insert_idx = SIZE_MAX;

  for (size_t probe = 0; probe < max_probes; probe++) {
    size_t group_start = (start + bebop__map_probe_offset(probe)) & mask;
    group_start &= ~(size_t)(BEBOP_MAP_GROUP_SIZE - 1);

    uint64_t ctrl_word;
    memcpy(&ctrl_word, m->ctrl + group_start, sizeof(ctrl_word));

    // Check for existing key
    uint64_t match = bebop__map_match_h2(ctrl_word, h2);
    while (match) {
      const size_t offset = bebop__map_match_first(match);
      const size_t idx = group_start + offset;
      if (m->eq(m->slots[idx].key, key)) {
        m->slots[idx].value = value;
        return true;
      }
      match = bebop__map_clear_match(match, offset);
    }

    // Find insertion point (first empty or deleted)
    if (insert_idx == SIZE_MAX) {
      const uint64_t empty_match = bebop__map_match_empty_or_deleted(ctrl_word);
      if (empty_match) {
        const size_t offset = bebop__map_match_first(empty_match);
        insert_idx = group_start + offset;
      }
    }

    // If we found an empty slot, no need to keep searching for duplicates
    if (bebop__map_match_empty(ctrl_word)) {
      break;
    }
  }

  // Insert at found position
  if (insert_idx != SIZE_MAX) {
    if (m->ctrl[insert_idx] == CTRL_EMPTY) {
      m->growth_left--;
    }
    m->ctrl[insert_idx] = h2;
    m->slots[insert_idx].key = key;
    m->slots[insert_idx].value = value;
    m->length++;
    return true;
  }

  return false;
}

bool bebop_map_remove(Bebop_Map* m, const void* key)
{
  if (!m || !m->ctrl || m->length == 0) {
    return false;
  }

  const uint64_t h = m->hash(key);
  const int8_t h2 = H2(h);
  const size_t mask = m->capacity - 1;
  const size_t start = H1(h) & mask;
  const size_t max_probes = m->capacity / BEBOP_MAP_GROUP_SIZE + 2;

  for (size_t probe = 0; probe < max_probes; probe++) {
    size_t group_start = (start + bebop__map_probe_offset(probe)) & mask;
    group_start &= ~(size_t)(BEBOP_MAP_GROUP_SIZE - 1);

    uint64_t ctrl_word;
    memcpy(&ctrl_word, m->ctrl + group_start, sizeof(ctrl_word));

    uint64_t match = bebop__map_match_h2(ctrl_word, h2);
    while (match) {
      const size_t offset = bebop__map_match_first(match);
      const size_t idx = group_start + offset;
      if (m->eq(m->slots[idx].key, key)) {
        m->ctrl[idx] = CTRL_DELETED;
        m->length--;
        return true;
      }
      match = bebop__map_clear_match(match, offset);
    }

    if (bebop__map_match_empty(ctrl_word)) {
      return false;
    }
  }
  return false;
}

void bebop_map_clear(Bebop_Map* m)
{
  if (m && m->ctrl) {
    memset(m->ctrl, CTRL_EMPTY, m->capacity);
    m->length = 0;
    m->growth_left = (m->capacity * BEBOP_MAP_LOAD_FACTOR) / 8;
  }
}

void bebop_map_iter_init(Bebop_MapIter* it, const Bebop_Map* m)
{
  it->map = m;
  it->index = 0;
}

bool bebop_map_iter_next(Bebop_MapIter* it, void** key, void** value)
{
  if (!it || !it->map || !it->map->ctrl) {
    return false;
  }

  while (it->index < it->map->capacity) {
    if (CTRL_IS_FULL(it->map->ctrl[it->index])) {
      if (key) {
        *key = it->map->slots[it->index].key;
      }
      if (value) {
        *value = it->map->slots[it->index].value;
      }
      it->index++;
      return true;
    }
    it->index++;
  }
  return false;
}

static bool bebop__map_grow(Bebop_Map* m)
{
  const size_t new_cap = m->capacity ? m->capacity * 2 : BEBOP_MAP_INITIAL_CAPACITY;

  // Allocate control bytes + sentinel group + slots
  const size_t ctrl_size = new_cap + BEBOP_MAP_GROUP_SIZE;  // extra group for probing wraparound
  const size_t slots_size = new_cap * sizeof(Bebop_MapSlot);

  int8_t* new_ctrl = bebop_context_alloc(m->ctx, ctrl_size);
  if (!new_ctrl) {
    return false;
  }
  memset(new_ctrl, CTRL_EMPTY, ctrl_size);

  Bebop_MapSlot* new_slots = bebop_context_alloc(m->ctx, slots_size);
  if (!new_slots) {
    return false;
  }

  const int8_t* old_ctrl = m->ctrl;
  const Bebop_MapSlot* old_slots = m->slots;
  const size_t old_cap = m->capacity;

  m->ctrl = new_ctrl;
  m->slots = new_slots;
  m->capacity = new_cap;
  m->length = 0;
  m->growth_left = (new_cap * BEBOP_MAP_LOAD_FACTOR) / 8;

  // Rehash all entries
  for (size_t i = 0; i < old_cap; i++) {
    if (old_ctrl && CTRL_IS_FULL(old_ctrl[i])) {
      if (!bebop_map_set(m, old_slots[i].key, old_slots[i].value)) {
        return false;
      }
    }
  }

  return true;
}

// wyhash - fast portable hash (public domain, Wang Yi)
// Standalone implementation for bebop

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#pragma intrinsic(_umul128)
#endif

static inline uint64_t bebop__wyrot(uint64_t x)
{
  return (x >> 32) | (x << 32);
}

static inline void bebop__wymum(uint64_t* a, uint64_t* b)
{
#if defined(__SIZEOF_INT128__)
  const __uint128_t r = (__uint128_t)*a * *b;
  *a = (uint64_t)r;
  *b = (uint64_t)(r >> 64);
#elif defined(_MSC_VER) && defined(_M_X64)
  *a = _umul128(*a, *b, b);
#else
  uint64_t ha = *a >> 32, la = (uint32_t)*a;
  uint64_t hb = *b >> 32, lb = (uint32_t)*b;
  uint64_t rh = ha * hb, rl = la * lb;
  uint64_t rm0 = ha * lb, rm1 = hb * la;
  uint64_t t = rl + (rm0 << 32);
  uint64_t c = t < rl;
  uint64_t lo = t + (rm1 << 32);
  c += lo < t;
  uint64_t hi = rh + (rm0 >> 32) + (rm1 >> 32) + c;
  *a = lo;
  *b = hi;
#endif
}

static inline uint64_t bebop__wymix(uint64_t a, uint64_t b)
{
  bebop__wymum(&a, &b);
  return a ^ b;
}

#if BEBOP_WIRE_ASSUME_LE
static inline uint64_t bebop__wyr8(const uint8_t* p)
{
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}

static inline uint64_t bebop__wyr4(const uint8_t* p)
{
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}
#elif defined(__GNUC__) || defined(__clang__)
static inline uint64_t bebop__wyr8(const uint8_t* p)
{
  uint64_t v;
  memcpy(&v, p, 8);
  return __builtin_bswap64(v);
}

static inline uint64_t bebop__wyr4(const uint8_t* p)
{
  uint32_t v;
  memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
#elif defined(_MSC_VER)
static inline uint64_t bebop__wyr8(const uint8_t* p)
{
  uint64_t v;
  memcpy(&v, p, 8);
  return _byteswap_uint64(v);
}

static inline uint64_t bebop__wyr4(const uint8_t* p)
{
  uint32_t v;
  memcpy(&v, p, 4);
  return _byteswap_ulong(v);
}
#else
static inline uint64_t bebop__wyr8(const uint8_t* p)
{
  uint64_t v;
  memcpy(&v, p, 8);
  return (
      ((v >> 56) & 0xff) | ((v >> 40) & 0xff00) | ((v >> 24) & 0xff0000) | ((v >> 8) & 0xff000000)
      | ((v << 8) & 0xff00000000ull) | ((v << 24) & 0xff0000000000ull)
      | ((v << 40) & 0xff000000000000ull) | ((v << 56) & 0xff00000000000000ull)
  );
}

static inline uint64_t bebop__wyr4(const uint8_t* p)
{
  uint32_t v;
  memcpy(&v, p, 4);
  return (
      ((v >> 24) & 0xff) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | ((v << 24) & 0xff000000)
  );
}
#endif

static inline uint64_t bebop__wyr3(const uint8_t* p, size_t k)
{
  return ((uint64_t)p[0] << 16) | ((uint64_t)p[k >> 1] << 8) | p[k - 1];
}

static const uint64_t bebop__wyp[4] = {
    0x2d358dccaa6c78a5ull, 0x8bb84b93962eacc9ull, 0x4b33a62ed433d4a3ull, 0x4d5a2da51de1aa47ull
};

static inline uint64_t bebop__wyhash(const void* key, size_t len, uint64_t seed)
{
  const uint8_t* p = (const uint8_t*)key;
  seed ^= bebop__wymix(seed ^ bebop__wyp[0], bebop__wyp[1]);
  uint64_t a, b;
  if (BEBOP_WIRE_LIKELY(len <= 16)) {
    if (BEBOP_WIRE_LIKELY(len >= 4)) {
      a = (bebop__wyr4(p) << 32) | bebop__wyr4(p + ((len >> 3) << 2));
      b = (bebop__wyr4(p + len - 4) << 32) | bebop__wyr4(p + len - 4 - ((len >> 3) << 2));
    } else if (BEBOP_WIRE_LIKELY(len > 0)) {
      a = bebop__wyr3(p, len);
      b = 0;
    } else {
      a = b = 0;
    }
  } else {
    size_t i = len;
    if (BEBOP_WIRE_UNLIKELY(i >= 48)) {
      uint64_t see1 = seed, see2 = seed;
      do {
        seed = bebop__wymix(bebop__wyr8(p) ^ bebop__wyp[1], bebop__wyr8(p + 8) ^ seed);
        see1 = bebop__wymix(bebop__wyr8(p + 16) ^ bebop__wyp[2], bebop__wyr8(p + 24) ^ see1);
        see2 = bebop__wymix(bebop__wyr8(p + 32) ^ bebop__wyp[3], bebop__wyr8(p + 40) ^ see2);
        p += 48;
        i -= 48;
      } while (BEBOP_WIRE_LIKELY(i >= 48));
      seed ^= see1 ^ see2;
    }
    while (BEBOP_WIRE_UNLIKELY(i > 16)) {
      seed = bebop__wymix(bebop__wyr8(p) ^ bebop__wyp[1], bebop__wyr8(p + 8) ^ seed);
      i -= 16;
      p += 16;
    }
    a = bebop__wyr8(p + i - 16);
    b = bebop__wyr8(p + i - 8);
  }
  a ^= bebop__wyp[1];
  b ^= seed;
  bebop__wymum(&a, &b);
  return bebop__wymix(a ^ bebop__wyp[0] ^ len, b ^ bebop__wyp[1]);
}

static inline uint64_t bebop__wyhash64(uint64_t a, uint64_t b)
{
  a ^= 0x2d358dccaa6c78a5ull;
  b ^= 0x8bb84b93962eacc9ull;
  bebop__wymum(&a, &b);
  return bebop__wymix(a ^ 0x2d358dccaa6c78a5ull, b ^ 0x8bb84b93962eacc9ull);
}

// Map hash functions for all valid map key types
static uint64_t bebop_map_hash_bool(const void* key)
{
  return bebop__wyhash64(*(const bool*)key, 0);
}

static uint64_t bebop_map_hash_i8(const void* key)
{
  return bebop__wyhash64((uint64_t)*(const int8_t*)key, 0);
}

static uint64_t bebop_map_hash_u8(const void* key)
{
  return bebop__wyhash64(*(const uint8_t*)key, 0);
}

static uint64_t bebop_map_hash_i16(const void* key)
{
  return bebop__wyhash64((uint64_t)*(const int16_t*)key, 0);
}

static uint64_t bebop_map_hash_u16(const void* key)
{
  return bebop__wyhash64(*(const uint16_t*)key, 0);
}

static uint64_t bebop_map_hash_i32(const void* key)
{
  return bebop__wyhash64((uint64_t)*(const int32_t*)key, 0);
}

static uint64_t bebop_map_hash_u32(const void* key)
{
  return bebop__wyhash64(*(const uint32_t*)key, 0);
}

static uint64_t bebop_map_hash_i64(const void* key)
{
  return bebop__wyhash64(*(const uint64_t*)key, 0);
}

static uint64_t bebop_map_hash_u64(const void* key)
{
  return bebop__wyhash64(*(const uint64_t*)key, 0);
}

static uint64_t bebop_map_hash_i128(const void* key)
{
  uint64_t lo, hi;
  memcpy(&lo, key, sizeof(lo));
  memcpy(&hi, (const uint8_t*)key + sizeof(lo), sizeof(hi));
  return bebop__wyhash64(lo, hi);
}

static uint64_t bebop_map_hash_u128(const void* key)
{
  uint64_t lo, hi;
  memcpy(&lo, key, sizeof(lo));
  memcpy(&hi, (const uint8_t*)key + sizeof(lo), sizeof(hi));
  return bebop__wyhash64(lo, hi);
}

static uint64_t bebop_map_hash_uuid(const void* key)
{
  uint64_t lo, hi;
  memcpy(&lo, key, sizeof(lo));
  memcpy(&hi, (const uint8_t*)key + sizeof(lo), sizeof(hi));
  return bebop__wyhash64(lo, hi);
}

static uint64_t bebop_map_hash_string(const void* key)
{
  const Bebop_String* s = (const Bebop_String*)key;
  return bebop__wyhash(s->data, s->length, 0);
}

// Map equality functions for all valid map key types
static bool bebop_map_equal_bool(const void* a, const void* b)
{
  return *(const bool*)a == *(const bool*)b;
}

static bool bebop_map_equal_i8(const void* a, const void* b)
{
  return *(const int8_t*)a == *(const int8_t*)b;
}

static bool bebop_map_equal_u8(const void* a, const void* b)
{
  return *(const uint8_t*)a == *(const uint8_t*)b;
}

static bool bebop_map_equal_i16(const void* a, const void* b)
{
  return *(const int16_t*)a == *(const int16_t*)b;
}

static bool bebop_map_equal_u16(const void* a, const void* b)
{
  return *(const uint16_t*)a == *(const uint16_t*)b;
}

static bool bebop_map_equal_i32(const void* a, const void* b)
{
  return *(const int32_t*)a == *(const int32_t*)b;
}

static bool bebop_map_equal_u32(const void* a, const void* b)
{
  return *(const uint32_t*)a == *(const uint32_t*)b;
}

static bool bebop_map_equal_i64(const void* a, const void* b)
{
  return *(const int64_t*)a == *(const int64_t*)b;
}

static bool bebop_map_equal_u64(const void* a, const void* b)
{
  return *(const uint64_t*)a == *(const uint64_t*)b;
}

static bool bebop_map_equal_i128(const void* a, const void* b)
{
  return memcmp(a, b, 16) == 0;
}

static bool bebop_map_equal_u128(const void* a, const void* b)
{
  return memcmp(a, b, 16) == 0;
}

static bool bebop_map_equal_uuid(const void* a, const void* b)
{
  return memcmp(a, b, 16) == 0;
}

static bool bebop_map_equal_string(const void* a, const void* b)
{
  const Bebop_String* sa = (const Bebop_String*)a;
  const Bebop_String* sb = (const Bebop_String*)b;
  return sa->length == sb->length && memcmp(sa->data, sb->data, sa->length) == 0;
}

void bebop_map_init(Bebop_Map* map, Bebop_Context* context, Bebop_MapKeyKind key_kind)
{
  static const Bebop_MapHashFn hashes[] = {
      bebop_map_hash_bool,
      bebop_map_hash_i8,
      bebop_map_hash_u8,
      bebop_map_hash_i16,
      bebop_map_hash_u16,
      bebop_map_hash_i32,
      bebop_map_hash_u32,
      bebop_map_hash_i64,
      bebop_map_hash_u64,
      bebop_map_hash_i128,
      bebop_map_hash_u128,
      bebop_map_hash_string,
      bebop_map_hash_uuid,
  };
  static const Bebop_MapEqFn equals[] = {
      bebop_map_equal_bool,
      bebop_map_equal_i8,
      bebop_map_equal_u8,
      bebop_map_equal_i16,
      bebop_map_equal_u16,
      bebop_map_equal_i32,
      bebop_map_equal_u32,
      bebop_map_equal_i64,
      bebop_map_equal_u64,
      bebop_map_equal_i128,
      bebop_map_equal_u128,
      bebop_map_equal_string,
      bebop_map_equal_uuid,
  };

  if (!map) {
    return;
  }
  *map = (Bebop_Map) {0};
  if (!context || key_kind < BEBOP_MAP_KEY_BOOL || key_kind > BEBOP_MAP_KEY_UUID) {
    assert(context && key_kind >= BEBOP_MAP_KEY_BOOL && key_kind <= BEBOP_MAP_KEY_UUID);
    return;
  }
  *map = (Bebop_Map) {
      .hash = hashes[key_kind],
      .eq = equals[key_kind],
      .ctx = context,
  };
}

// #endregion

// #region Reflection Type Descriptors

const BebopReflection_TypeDescriptor BebopReflection_Type_Bool = {
    BEBOP_REFLECTION_TYPE_BOOL, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Byte = {
    BEBOP_REFLECTION_TYPE_BYTE, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Int8 = {
    BEBOP_REFLECTION_TYPE_INT8, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Int16 = {
    BEBOP_REFLECTION_TYPE_INT16, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_UInt16 = {
    BEBOP_REFLECTION_TYPE_UINT16, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Int32 = {
    BEBOP_REFLECTION_TYPE_INT32, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_UInt32 = {
    BEBOP_REFLECTION_TYPE_UINT32, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Int64 = {
    BEBOP_REFLECTION_TYPE_INT64, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_UInt64 = {
    BEBOP_REFLECTION_TYPE_UINT64, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Int128 = {
    BEBOP_REFLECTION_TYPE_INT128, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_UInt128 = {
    BEBOP_REFLECTION_TYPE_UINT128, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Float16 = {
    BEBOP_REFLECTION_TYPE_FLOAT16, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Float32 = {
    BEBOP_REFLECTION_TYPE_FLOAT32, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Float64 = {
    BEBOP_REFLECTION_TYPE_FLOAT64, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_BFloat16 = {
    BEBOP_REFLECTION_TYPE_BFLOAT16, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_String = {
    BEBOP_REFLECTION_TYPE_STRING, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_UUID = {
    BEBOP_REFLECTION_TYPE_UUID, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Timestamp = {
    BEBOP_REFLECTION_TYPE_TIMESTAMP, NULL, NULL, NULL, 0, NULL
};
const BebopReflection_TypeDescriptor BebopReflection_Type_Duration = {
    BEBOP_REFLECTION_TYPE_DURATION, NULL, NULL, NULL, 0, NULL
};

// #endregion

// #region Any Type Helpers

#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak))
#endif
const char BEBOP_TYPE_URL_PREFIX[] = "type.bebop.sh/";

typedef struct {
  Bebop_String type_url;
  Bebop_U8_Array value;
} bebop_any_layout;

static size_t bebop__cstrlen(const char* s)
{
  const char* p = s;
  while (*p) {
    p++;
  }
  return (size_t)(p - s);
}

BEBOP_API Bebop_Result bebop_any_pack(
    Bebop_Context* ctx, Bebop_Any* any, const void* record, const Bebop_TypeInfo* type_info
)
{
  if (!ctx || !any || !record || !type_info || !type_info->type_fqn || !type_info->size_fn
      || !type_info->encode_fn)
  {
    return BEBOP_RESULT_NULL;
  }

  bebop_any_layout* a = (bebop_any_layout*)any;

  const char* prefix = type_info->prefix ? type_info->prefix : BEBOP_TYPE_URL_PREFIX;
  const size_t prefix_len = bebop__cstrlen(prefix);
  const size_t fqn_len = bebop__cstrlen(type_info->type_fqn);
  const size_t url_len = prefix_len + fqn_len;

  char* url_buf = (char*)bebop_context_alloc(ctx, url_len + 1);
  if (!url_buf) {
    return BEBOP_RESULT_OOM;
  }
  memcpy(url_buf, prefix, prefix_len);
  memcpy(url_buf + prefix_len, type_info->type_fqn, fqn_len);
  url_buf[url_len] = '\0';

  a->type_url.data = url_buf;
  a->type_url.length = url_len;

  const size_t encoded_size = type_info->size_fn(record);

  Bebop_Writer* w = bebop_context_writer(ctx, encoded_size);
  if (!w) {
    return BEBOP_RESULT_OOM;
  }

  Bebop_Result r = type_info->encode_fn(w, record);
  if (r != BEBOP_RESULT_OK) {
    return r;
  }

  a->value.data = w->buffer;
  a->value.length = bebop_writer_length(w);
  a->value.capacity = 0;

  return BEBOP_RESULT_OK;
}

BEBOP_API bool bebop_any_is(const Bebop_Any* any, const char* type_fqn)
{
  if (!any || !type_fqn) {
    return false;
  }

  const char* name = bebop_any_type_name(any);
  if (!name) {
    return false;
  }

  const bebop_any_layout* a = (const bebop_any_layout*)any;
  const char* url_end = a->type_url.data + a->type_url.length;
  const size_t name_len = (size_t)(url_end - name);
  const size_t fqn_len = bebop__cstrlen(type_fqn);

  if (name_len != fqn_len) {
    return false;
  }

  return memcmp(name, type_fqn, fqn_len) == 0;
}

BEBOP_API const char* bebop_any_type_name(const Bebop_Any* any)
{
  if (!any) {
    return NULL;
  }

  const bebop_any_layout* a = (const bebop_any_layout*)any;

  if (!a->type_url.data || a->type_url.length == 0) {
    return NULL;
  }

  const char* last_slash = NULL;
  for (size_t i = 0; i < a->type_url.length; i++) {
    if (a->type_url.data[i] == '/') {
      last_slash = a->type_url.data + i;
    }
  }

  if (!last_slash) {
    return NULL;
  }

  return last_slash + 1;
}

BEBOP_API Bebop_Result bebop_any_unpack(
    Bebop_Context* ctx, const Bebop_Any* any, void* record, const Bebop_TypeInfo* type_info
)
{
  if (!ctx || !any || !record || !type_info || !type_info->decode_fn) {
    return BEBOP_RESULT_NULL;
  }

  const bebop_any_layout* a = (const bebop_any_layout*)any;

  if (!a->value.data) {
    return BEBOP_RESULT_NULL;
  }

  Bebop_Reader* rd = bebop_context_reader(ctx, bebop_view(a->value.data, a->value.length));
  if (!rd) {
    return BEBOP_RESULT_OOM;
  }

  return type_info->decode_fn(ctx, rd, record);
}

// #endregion
