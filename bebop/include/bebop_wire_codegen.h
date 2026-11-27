#ifndef BEBOP_WIRE_CODEGEN_H
#define BEBOP_WIRE_CODEGEN_H

#include "bebop_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  Bebop_View payload;
  const uint8_t* end_offsets;
  uint32_t count;
} Bebop_BoundaryTable;

typedef struct {
  size_t length_position;
  size_t payload_position;
  uint32_t count;
} Bebop_BoundaryWriter;

BEBOP_API Bebop_Result bebop_reader_read_boundaries(
    Bebop_Reader* reader, uint32_t count, Bebop_BoundaryTable* out
);
BEBOP_API Bebop_Result bebop_boundary_table_validate(const Bebop_BoundaryTable* table);
BEBOP_API Bebop_Result bebop_boundary_table_at(
    const Bebop_BoundaryTable* table, uint32_t index, Bebop_View* out
);
BEBOP_API Bebop_Result bebop_reader_read_column(
    Bebop_Reader* reader,
    uint32_t count,
    uint32_t stride,
    bool has_boundaries,
    Bebop_SequenceView* out
);
BEBOP_API Bebop_Result bebop_column_at(
    const Bebop_SequenceView* column, uint32_t index, uint32_t stride, Bebop_View* out
);

static inline Bebop_Result bebop_packed_column_slice(
    const Bebop_SequenceView* column, uint32_t index, uint32_t stride, Bebop_View* out
)
{
  if (!column || !out) {
    return BEBOP_RESULT_NULL;
  }
  if (index >= column->count) {
    return BEBOP_RESULT_INVALID;
  }
  const uint64_t start = (uint64_t)index * stride;
  if (column->end_offsets || !column->elements.data || start > column->elements.length
      || stride > column->elements.length - start)
  {
    return BEBOP_RESULT_MALFORMED;
  }
  out->data = column->elements.data + (size_t)start;
  out->length = stride;
  return BEBOP_RESULT_OK;
}

BEBOP_API Bebop_Result bebop_writer_begin_boundaries(
    Bebop_Writer* writer, uint32_t count, Bebop_BoundaryWriter* table
);
BEBOP_API Bebop_Result bebop_writer_mark_boundary(
    Bebop_Writer* writer, const Bebop_BoundaryWriter* table, uint32_t index
);
BEBOP_API Bebop_Result bebop_writer_end_boundaries(
    Bebop_Writer* writer, const Bebop_BoundaryWriter* table
);
BEBOP_API Bebop_Result bebop_reader_read_string_body(Bebop_Reader* reader, Bebop_String* out);
BEBOP_API Bebop_Result bebop_writer_write_string_body(Bebop_Writer* writer, Bebop_String value);
BEBOP_API int bebop_wire_compare_map_key(
    Bebop_MapKeyKind kind, const void* left, const void* right
);
BEBOP_API bool bebop_wire_find_map_key(
    const Bebop_MapView* map, Bebop_MapKeyKind kind, const void* key, uint32_t* index
);

static inline uint16_t bebop_wire_load_u16(const uint8_t* data)
{
#if BEBOP_WIRE_ASSUME_LE
  uint16_t value;
  memcpy(&value, data, sizeof(value));
  return value;
#else
  return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
#endif
}

static inline uint32_t bebop_wire_load_u32(const uint8_t* data)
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

static inline uint64_t bebop_wire_load_u64(const uint8_t* data)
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

static inline Bebop_Result bebop_packed_column_read(
    const Bebop_SequenceView* column, uint32_t index, uint32_t width, void* out
)
{
  if (!out) {
    return BEBOP_RESULT_NULL;
  }
  Bebop_View value;
  const Bebop_Result result = bebop_packed_column_slice(column, index, width, &value);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, value.data, width);
#else
  switch (width) {
    case 1:
      memcpy(out, value.data, 1);
      break;
    case 2: {
      const uint16_t bits = bebop_wire_load_u16(value.data);
      memcpy(out, &bits, sizeof(bits));
      break;
    }
    case 4: {
      const uint32_t bits = bebop_wire_load_u32(value.data);
      memcpy(out, &bits, sizeof(bits));
      break;
    }
    case 8: {
      const uint64_t bits = bebop_wire_load_u64(value.data);
      memcpy(out, &bits, sizeof(bits));
      break;
    }
    default:
      return BEBOP_RESULT_INVALID;
  }
#endif
  return BEBOP_RESULT_OK;
}

static inline bool bebop_packed_map_key_index(
    const Bebop_MapView* map, Bebop_MapKeyKind kind, const void* key, uint32_t* index
)
{
  if (!map || !key || !index || map->count == 0 || map->count != map->keys.count
      || !map->keys.elements.data)
  {
    return false;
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
    const uint8_t* position = keys; \
    uint32_t length = count; \
    while (length >= 3) { \
      const uint32_t third = length / 3; \
      const size_t step = (size_t)third * width; \
      const type first = (type)load(position + step); \
      const type second = (type)load(position + 2 * step); \
      const unsigned int skipped = (unsigned int)(first <= target) \
          + (unsigned int)(second <= target); \
      position += skipped * step; \
      length -= 2 * third; \
    } \
    if (length == 2 && (type)load(position + width) <= target) { \
      position += width; \
    } \
    if ((type)load(position) != target) { \
      return false; \
    } \
    *index = (uint32_t)((size_t)(position - keys) / width); \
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
    default:
      return false;
  }
#undef BEBOP_LOAD_KEY_BYTE
#undef BEBOP_FIND_PACKED_KEY
}

typedef struct {
  Bebop_MapSlot local[8];
  Bebop_MapSlot* entries;
  size_t count;
} Bebop_MapSort;

BEBOP_API Bebop_Result bebop_writer_sort_map(
    Bebop_Writer* writer, const Bebop_Map* map, Bebop_MapKeyKind kind, Bebop_MapSort* out
);
BEBOP_API void bebop_writer_release_map_order(Bebop_Writer* writer, Bebop_MapSort* order);

typedef struct {
  Bebop_BoundaryTable fields;
  const uint8_t* blocks;
  uint8_t block_mask;
} Bebop_MessageIndex;

typedef struct {
  const Bebop_MessageIndex* index;
  const uint8_t* block_entry;
  uint8_t pending_blocks;
  uint32_t pending_tags;
  uint8_t rank;
  uint8_t tag_base;
} Bebop_MessageFieldIterator;

struct Bebop_Reader {
  const uint8_t* start;
  const uint8_t* current;
  const uint8_t* end;
  Bebop_Context* context;
};

BEBOP_API Bebop_Result bebop_reader_init(Bebop_Reader* rd, Bebop_Context* ctx, Bebop_View source);
BEBOP_API Bebop_Result bebop_reader_read_message_index(Bebop_Reader* rd, Bebop_MessageIndex* out);
BEBOP_API Bebop_Result bebop_message_index_init(Bebop_MessageIndex* out, Bebop_View encoded);
BEBOP_API Bebop_Result bebop_message_index_begin(Bebop_MessageIndex* out, Bebop_View encoded);
BEBOP_API Bebop_Result bebop_message_index_field(
    const Bebop_MessageIndex* index, uint8_t tag, Bebop_View* field, bool* present
);
BEBOP_API Bebop_Result bebop_message_index_field_at(
    const Bebop_MessageIndex* index, uint8_t rank, Bebop_View* field
);
BEBOP_API void bebop_message_field_iterator_init(
    Bebop_MessageFieldIterator* iterator, const Bebop_MessageIndex* index
);
BEBOP_API Bebop_Result bebop_message_field_iterator_next(
    Bebop_MessageFieldIterator* iterator, uint8_t* tag, Bebop_View* field, bool* present
);

BEBOP_API size_t bebop_indexed_message_size(
    size_t payload_size, const uint8_t* sorted_tags, uint8_t field_count
);
BEBOP_API Bebop_Result bebop_writer_begin_message(
    Bebop_Writer* writer, const uint8_t* tags, uint8_t count, Bebop_BoundaryWriter* table
);

#ifdef __cplusplus
}
#endif

#endif
