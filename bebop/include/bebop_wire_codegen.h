#ifndef BEBOP_WIRE_CODEGEN_H
#define BEBOP_WIRE_CODEGEN_H

#include "bebop_wire.h"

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
BEBOP_API Bebop_Result bebop_view_index_map_key(
    const Bebop_MapView* map,
    Bebop_MapKeyKind key_kind,
    const void* key,
    uint32_t stride,
    uint32_t* index,
    bool* found
);
BEBOP_API int bebop_view_compare_map_key(
    Bebop_MapKeyKind kind, const void* left, const void* right
);

#ifdef __cplusplus
}
#endif

#endif
