#ifndef BEBOP_WIRE_CODEGEN_H
#define BEBOP_WIRE_CODEGEN_H

#include "bebop_wire.h"

#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  BEBOP_MESSAGE_DIRECTORY_EMPTY = 0,
  BEBOP_MESSAGE_DIRECTORY_TINY1 = 1,
  BEBOP_MESSAGE_DIRECTORY_TINY2 = 2,
  BEBOP_MESSAGE_DIRECTORY_TINY3 = 3,
  BEBOP_MESSAGE_DIRECTORY_MASK8 = 4,
  BEBOP_MESSAGE_DIRECTORY_MASK16 = 5,
  BEBOP_MESSAGE_DIRECTORY_MASK32 = 6,
  BEBOP_MESSAGE_DIRECTORY_BLOCKS = 7
} Bebop_MessageDirectoryKind;

typedef struct {
  Bebop_View encoded;
  const uint8_t* boundaries;
  const uint8_t* directory;
  uint8_t field_count;
  uint8_t offset_width;
  uint8_t directory_kind;
} Bebop_MessageIndex;

typedef struct {
  const Bebop_MessageIndex* index;
  const uint8_t* block_entry;
  uint32_t pending_tags;
  uint8_t rank;
  uint8_t block;
  uint8_t tag_base;
} Bebop_MessageFieldIterator;

struct Bebop_Reader {
  const uint8_t* start;
  const uint8_t* current;
  const uint8_t* end;
  Bebop_Context* context;
};

struct Bebop_Writer {
  uint8_t* buffer;
  uint8_t* current;
  uint8_t* end;
  Bebop_Context* context;
};

static inline const uint8_t* bebop_wire_reader_data(const Bebop_Reader* reader)
{
  return reader->current;
}

static inline size_t bebop_wire_reader_remaining(const Bebop_Reader* reader)
{
  return (size_t)(reader->end - reader->current);
}

static inline size_t bebop_wire_reader_position(const Bebop_Reader* reader)
{
  return (size_t)(reader->current - reader->start);
}

static inline void bebop_wire_reader_skip(Bebop_Reader* reader, size_t amount)
{
  if (amount <= (size_t)(reader->end - reader->current)) {
    reader->current += amount;
  }
}

static inline void bebop_wire_reader_seek(Bebop_Reader* reader, const uint8_t* position)
{
  if (position >= reader->start && position <= reader->end) {
    reader->current = position;
  }
}

static inline uint16_t bebop_wire_load_u16(const uint8_t* bytes)
{
#if BEBOP_WIRE_ASSUME_LE
  uint16_t value;
  memcpy(&value, bytes, sizeof(value));
  return value;
#else
  return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
#endif
}

static inline uint32_t bebop_wire_load_u32(const uint8_t* bytes)
{
#if BEBOP_WIRE_ASSUME_LE
  uint32_t value;
  memcpy(&value, bytes, sizeof(value));
  return value;
#else
  return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16)
      | ((uint32_t)bytes[3] << 24);
#endif
}

static inline uint64_t bebop_wire_load_u64(const uint8_t* bytes)
{
#if BEBOP_WIRE_ASSUME_LE
  uint64_t value;
  memcpy(&value, bytes, sizeof(value));
  return value;
#else
  return (uint64_t)bytes[0] | ((uint64_t)bytes[1] << 8) | ((uint64_t)bytes[2] << 16)
      | ((uint64_t)bytes[3] << 24) | ((uint64_t)bytes[4] << 32) | ((uint64_t)bytes[5] << 40)
      | ((uint64_t)bytes[6] << 48) | ((uint64_t)bytes[7] << 56);
#endif
}

static inline float bebop_wire_load_f32(const uint8_t* bytes)
{
  const uint32_t bits = bebop_wire_load_u32(bytes);
  float value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

static inline double bebop_wire_load_f64(const uint8_t* bytes)
{
  const uint64_t bits = bebop_wire_load_u64(bytes);
  double value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

static inline Bebop_Result bebop_wire_writer_take(
    Bebop_Writer* writer, size_t size, uint8_t** destination
)
{
  if (!writer) {
    return BEBOP_RESULT_NULL;
  }
  if (BEBOP_WIRE_UNLIKELY(size > (size_t)(writer->end - writer->current))) {
    const Bebop_Result result = bebop_writer_reserve(writer, size);
    if (result != BEBOP_RESULT_OK) {
      return result;
    }
  }
  *destination = writer->current;
  writer->current += size;
  return BEBOP_RESULT_OK;
}

static inline const uint8_t* bebop_wire_message_field_end(
    const Bebop_MessageIndex* index, const uint8_t* payload, uint32_t rank
)
{
  if (rank + 1u >= index->field_count) {
    return index->boundaries;
  }
  const uint8_t* ptr = index->boundaries + (size_t)rank * index->offset_width;
  uint32_t offset = ptr[0];
  if (index->offset_width > 1) {
    offset |= (uint32_t)ptr[1] << 8;
    if (index->offset_width > 2) {
      offset |= (uint32_t)ptr[2] << 16;
      offset |= (uint32_t)ptr[3] << 24;
    }
  }
  return payload + offset;
}

BEBOP_API bool bebop_wire_reserve_map(Bebop_Map* map, size_t count);

BEBOP_API Bebop_Result bebop_reader_init(Bebop_Reader* rd, Bebop_Context* ctx, Bebop_View source);
BEBOP_API Bebop_Result bebop_reader_read_message_index(Bebop_Reader* rd, Bebop_MessageIndex* out);
BEBOP_API Bebop_Result bebop_reader_begin_message_index(Bebop_Reader* rd, Bebop_MessageIndex* out);
BEBOP_API Bebop_Result bebop_message_index_init(Bebop_MessageIndex* out, Bebop_View encoded);
BEBOP_API Bebop_Result bebop_message_index_begin(Bebop_MessageIndex* out, Bebop_View encoded);
BEBOP_API Bebop_Result bebop_message_index_validate(const Bebop_MessageIndex* index);
BEBOP_API Bebop_Result bebop_message_index_field(
    const Bebop_MessageIndex* index, uint8_t tag, Bebop_View* field, bool* present
);
BEBOP_API Bebop_Result bebop_message_index_field_at(
    const Bebop_MessageIndex* index, uint8_t rank, Bebop_View* field
);
BEBOP_API Bebop_Result bebop_message_index_block_masks(
    const Bebop_MessageIndex* index, uint32_t masks[8]
);
BEBOP_API void bebop_message_field_iterator_init(
    Bebop_MessageFieldIterator* iterator, const Bebop_MessageIndex* index
);
BEBOP_API Bebop_Result bebop_message_field_iterator_next_tag(
    Bebop_MessageFieldIterator* iterator, uint8_t* tag, bool* present
);
BEBOP_API Bebop_Result bebop_message_field_iterator_next(
    Bebop_MessageFieldIterator* iterator, uint8_t* tag, Bebop_View* field, bool* present
);

BEBOP_API size_t bebop_indexed_message_size(
    size_t payload_size, const uint8_t* sorted_tags, uint8_t field_count
);
BEBOP_API Bebop_Result bebop_writer_end_indexed_message(
    Bebop_Writer* w,
    size_t length_position,
    size_t payload_start,
    const uint8_t* sorted_tags,
    const uint32_t* payload_offsets,
    uint8_t field_count
);

typedef enum : uint8_t {
  BEBOP_VIEW_INDEX_OFFSETS = 1,
  BEBOP_VIEW_INDEX_RECORDS = 2,
  BEBOP_VIEW_INDEX_MAP_ENTRIES = 3,
  BEBOP_VIEW_INDEX_FENCES = 4
} Bebop_ViewIndexKind;

#define BEBOP_VIEW_INDEX_NONE UINT32_MAX

enum { BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES = 9 };

typedef struct Bebop_ViewIndexScratch Bebop_ViewIndexScratch;

struct Bebop_ViewIndexBuilder {
  Bebop_Writer* payload;
  Bebop_Writer* index;
  size_t payload_start;
  size_t index_start;
  uint32_t block_count;
  Bebop_ViewIndexScratch* scratch;
};

typedef struct {
  size_t entries_position;
  uint32_t offset;
  uint32_t count;
  uint8_t width;
} Bebop_ViewIndexReservation;

typedef struct {
  Bebop_View entries;
  uint32_t count;
  Bebop_ViewIndexKind kind;
} Bebop_ViewIndexTable;

typedef struct {
  const Bebop_ViewIndexReader* reader;
  uint32_t next;
  uint32_t count;
} Bebop_ViewIndexCheck;

typedef union {
  bool boolean;
  int8_t i8;
  uint8_t u8;
  int16_t i16;
  uint16_t u16;
  int32_t i32;
  uint32_t u32;
  int64_t i64;
  uint64_t u64;
  Bebop_Int128 i128;
  Bebop_UInt128 u128;
  Bebop_String string;
  Bebop_UUID uuid;
} Bebop_ViewMapKey;

typedef struct {
  Bebop_MapSlot local[8];
  Bebop_MapSlot* entries;
  size_t count;
} Bebop_ViewIndexMapOrder;

BEBOP_API Bebop_Result bebop_view_index_begin(
    Bebop_ViewIndexBuilder* builder, Bebop_Writer* payload, Bebop_Writer* index, Bebop_UInt128 id
);
BEBOP_API Bebop_Result bebop_view_index_reserve(
    Bebop_ViewIndexBuilder* builder,
    Bebop_ViewIndexKind kind,
    size_t count,
    Bebop_ViewIndexReservation* block
);
BEBOP_API Bebop_Result bebop_view_index_set(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_ViewIndexReservation* block,
    size_t entry,
    unsigned member,
    uint32_t value
);
BEBOP_API Bebop_Result bebop_view_index_position(
    const Bebop_ViewIndexBuilder* builder, uint32_t* position
);
BEBOP_API Bebop_Result bebop_view_index_set_child(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_ViewIndexReservation* block,
    size_t entry,
    unsigned member,
    uint32_t child
);
BEBOP_API Bebop_Result bebop_view_index_set_entry(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_ViewIndexReservation* block,
    size_t entry,
    uint32_t offset,
    uint32_t child
);
BEBOP_API Bebop_Result bebop_view_index_sort_map(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_Map* map,
    Bebop_MapKeyKind kind,
    Bebop_ViewIndexMapOrder* order
);
BEBOP_API void bebop_view_index_release_map(
    Bebop_ViewIndexBuilder* builder, const Bebop_ViewIndexMapOrder* order
);
BEBOP_API Bebop_Result bebop_view_index_write_map_u32(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_ViewIndexMapOrder* order,
    const Bebop_ViewIndexReservation* block,
    uint32_t sign
);
BEBOP_API Bebop_Result bebop_view_index_finish(
    Bebop_ViewIndexBuilder* builder, uint32_t root_offset
);
BEBOP_API void bebop_view_index_abort(Bebop_ViewIndexBuilder* builder);
BEBOP_API Bebop_Result bebop_view_index_open(
    Bebop_ViewIndexReader* index, Bebop_ViewIndexInput input, Bebop_View payload, Bebop_UInt128 id
);
BEBOP_API Bebop_Result bebop_view_index_read_block(
    const Bebop_ViewIndexReader* index, uint32_t offset, Bebop_ViewIndexTable* block
);
BEBOP_API Bebop_Result bebop_view_index_check_block(
    Bebop_ViewIndexCheck* check, Bebop_ViewIndexKind kind, size_t count, Bebop_ViewIndexTable* out
);
BEBOP_API Bebop_Result bebop_view_index_check_finish(const Bebop_ViewIndexCheck* check);
BEBOP_API Bebop_Result bebop_view_index_read_ordered_key(
    Bebop_Reader* reader, Bebop_ViewMapTable* lookup, Bebop_MapKeyKind kind,
    uint32_t row, Bebop_ViewMapKey* previous
);
BEBOP_API Bebop_Result bebop_view_index_get(
    const Bebop_ViewIndexTable* block, size_t entry, unsigned member, uint32_t* value
);
BEBOP_API Bebop_Result bebop_view_index_range(
    Bebop_ViewIndexCursor cursor,
    Bebop_View parent,
    size_t row,
    Bebop_View* range,
    Bebop_ViewIndexCursor* child
);
BEBOP_API Bebop_Result bebop_view_index_message_field(
    Bebop_ViewIndexCursor cursor,
    Bebop_View field,
    size_t row,
    Bebop_ViewIndexCursor* child
);
BEBOP_API Bebop_Result bebop_view_index_sequence(
    Bebop_ViewIndexCursor* cursor, Bebop_View elements, uint32_t count, bool map, uint32_t stride
);
BEBOP_API Bebop_Result bebop_view_index_union(
    Bebop_ViewIndexCursor cursor, Bebop_View branch, Bebop_ViewIndexCursor* child
);
BEBOP_API Bebop_Result bebop_view_prepare_maps(
    Bebop_ViewIndexReader* index, Bebop_Reader* reader, Bebop_Context* context
);
BEBOP_API void bebop_view_finish_maps(Bebop_Reader* reader);
BEBOP_API Bebop_Result bebop_view_prepare_map(
    Bebop_Reader* reader,
    uint32_t count,
    Bebop_MapKeyKind kind,
    uint32_t stride,
    Bebop_ViewMapTable** table
);
BEBOP_API Bebop_Result bebop_view_read_map_u32(
    Bebop_Reader* reader, uint32_t count, Bebop_MapKeyKind kind, uint32_t stride,
    const Bebop_ViewIndexTable* fences
);
BEBOP_API Bebop_Result bebop_view_prepare_map_key(
    Bebop_Reader* reader, Bebop_ViewMapTable* table, uint32_t row
);
BEBOP_API Bebop_Result bebop_view_finish_map(Bebop_Reader* reader, Bebop_ViewMapTable* table);
BEBOP_API const Bebop_ViewMapTable* bebop_view_map_lookup(
    Bebop_ViewIndexCursor cursor, Bebop_View entries
);
BEBOP_API bool bebop_view_read_prepared_map(
    Bebop_Reader* reader, Bebop_ViewIndexCursor cursor, Bebop_MapView* map
);
BEBOP_API Bebop_Result bebop_view_map_range(
    const Bebop_MapView* map, uint32_t row, Bebop_View* range
);

static inline bool bebop_view_has_portable_index(Bebop_ViewIndexCursor cursor)
{
  return cursor.reader && cursor.block != BEBOP_VIEW_INDEX_NONE;
}

static inline uint32_t bebop_view_index_word(const uint8_t* bytes)
{
#if BEBOP_WIRE_ASSUME_LE
  uint32_t value;
  memcpy(&value, bytes, sizeof(value));
  return value;
#else
  return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16)
      | ((uint32_t)bytes[3] << 24);
#endif
}

static inline bool bebop_view_index_check_offset(
    const Bebop_ViewIndexCheck* check, const uint8_t* word, const uint8_t* payload
)
{
  uint32_t expected = BEBOP_VIEW_INDEX_NONE;
  if (payload) {
    expected = (uint32_t)(payload - check->reader->payload.data);
  }
  return bebop_view_index_word(word) == expected;
}

static inline bool bebop_view_index_check_child(
    const Bebop_ViewIndexCheck* check, const uint8_t* word, bool present
)
{
  uint32_t expected = BEBOP_VIEW_INDEX_NONE;
  if (present) {
    const size_t position = (size_t)(word - check->reader->encoded.data);
    if (position >= check->next) {
      return false;
    }
    expected = check->next - (uint32_t)position;
  }
  return bebop_view_index_word(word) == expected;
}


static inline Bebop_Result bebop_view_map_scan_u32(
    const Bebop_MapView* map, uint32_t target, uint32_t stride, uint32_t* index, bool* found
)
{
  *found = false;
  if (!map->entries.data && map->entries.length != 0) {
    return BEBOP_RESULT_NULL;
  }
  if (stride < 4 || map->count > map->entries.length / stride) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint8_t* entry = map->entries.data;
  for (uint32_t row = 0; row < map->count; ++row, entry += stride) {
    if (bebop_view_index_word(entry) == target) {
      *index = row;
      *found = true;
      break;
    }
  }
  return BEBOP_RESULT_OK;
}

static inline Bebop_Result bebop_view_index_search_fences(
    const Bebop_MapView* map, uint32_t target, uint32_t sign_bit, uint32_t stride,
    uint32_t* index, bool* found
)
{
  *found = false;
  if (map->count == 0) {
    return BEBOP_RESULT_OK;
  }
  if (!map->entries.data || stride < 4 || map->count > map->entries.length / stride) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint8_t* fences = map->index.reader->encoded.data + map->index.block
      + BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES;
  uint32_t groups = (uint32_t)(((uint64_t)map->count + 7) / 8);
  target ^= sign_bit;
  uint32_t group = 0;
  while (groups > 1) {
    const uint32_t half = groups / 2;
    if (bebop_view_index_word(fences + (group + half) * 4) <= target) {
      group += half;
    }
    groups -= half;
  }
  uint32_t row = group * 8;
  const uint32_t remaining = map->count - row;
  uint32_t end = map->count;
  if (remaining > 8) {
    end = row + 8;
  }
  const uint8_t* entries = map->entries.data;
  for (uint32_t step = 4; step != 0; step >>= 1) {
    if (row + step < end
        && (bebop_view_index_word(entries + (size_t)(row + step) * stride) ^ sign_bit) <= target) {
      row += step;
    }
  }
  if ((bebop_view_index_word(entries + (size_t)row * stride) ^ sign_bit) == target) {
    *index = row;
    *found = true;
  }
  return BEBOP_RESULT_OK;
}

BEBOP_API Bebop_Result bebop_view_index_map_key(
    const Bebop_MapView* map,
    Bebop_MapKeyKind key_kind,
    const void* key,
    uint32_t stride,
    uint32_t* index,
    bool* found
);
BEBOP_API Bebop_Result bebop_view_index_map_value(
    const Bebop_MapView* map,
    Bebop_MapKeyKind key_kind,
    const void* key,
    uint32_t stride,
    uint32_t* index,
    bool* found,
    Bebop_View* value,
    Bebop_ViewIndexCursor* child
);
BEBOP_API int bebop_view_compare_map_key(
    Bebop_MapKeyKind kind, const void* left, const void* right
);

#ifdef __cplusplus
}
#endif

#endif
