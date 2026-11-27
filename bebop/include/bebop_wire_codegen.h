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
