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
  Bebop_ViewMapLookups* preparing_view_maps;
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

static uint32_t bebop_wire_load_le(const uint8_t* data, uint8_t width)
{
  uint32_t value = data[0];
  if (width > 1) {
    value |= (uint32_t)data[1] << 8;
    if (width > 2) {
      value |= (uint32_t)data[2] << 16;
      value |= (uint32_t)data[3] << 24;
    }
  }
  return value;
}

static void bebop_wire_store_le(uint8_t** destination, uint32_t value, uint8_t width)
{
  uint8_t* out = *destination;
  *out++ = (uint8_t)value;
  if (width > 1) {
    *out++ = (uint8_t)(value >> 8);
    if (width > 2) {
      *out++ = (uint8_t)(value >> 16);
      *out++ = (uint8_t)(value >> 24);
    }
  }
  *destination = out;
}

typedef struct {
  uint8_t kind;
  uint8_t size;
  uint8_t block_mask;
} bebop_message_directory_layout_t;

static bool bebop_message_tags_valid(const uint8_t* tags, uint8_t count)
{
  if (count == 0) {
    return true;
  }
  if (!tags || tags[0] == 0) {
    return false;
  }
  for (uint16_t i = 1; i < count; i++) {
    if (tags[i] <= tags[i - 1]) {
      return false;
    }
  }
  return true;
}

static bebop_message_directory_layout_t bebop_message_directory_layout(
    const uint8_t* tags, uint8_t count
)
{
  bebop_message_directory_layout_t layout = {BEBOP_MESSAGE_DIRECTORY_EMPTY, 0, 0};
  if (count == 0) {
    return layout;
  }

  uint8_t block_mask = 0;
  for (uint16_t i = 0; i < count; i++) {
    block_mask |= (uint8_t)(1u << ((tags[i] - 1u) >> 5));
  }
  const uint8_t block_size = (uint8_t)(1u + 5u * bebop_wire_popcount32(block_mask));
  layout =
      (bebop_message_directory_layout_t) {BEBOP_MESSAGE_DIRECTORY_BLOCKS, block_size, block_mask};

  const uint8_t max_tag = tags[count - 1];
  if (max_tag <= 8 && 1 <= layout.size) {
    layout.kind = BEBOP_MESSAGE_DIRECTORY_MASK8;
    layout.size = 1;
  } else if (max_tag <= 16 && 2 <= layout.size) {
    layout.kind = BEBOP_MESSAGE_DIRECTORY_MASK16;
    layout.size = 2;
  } else if (max_tag <= 32 && 4 <= layout.size) {
    layout.kind = BEBOP_MESSAGE_DIRECTORY_MASK32;
    layout.size = 4;
  }

  if (count <= 3 && count < layout.size) {
    layout.kind = count;
    layout.size = count;
  }
  return layout;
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
  context->preparing_view_maps = NULL;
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
  context->preparing_view_maps = NULL;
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

static const uint8_t bebop__empty_byte = 0;

Bebop_Reader* bebop_context_reader(Bebop_Context* context, Bebop_View source)
{
  if (!context || (!source.data && source.length != 0)) {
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
  if (!reader || (!source.data && source.length != 0)) {
    return BEBOP_RESULT_NULL;
  }
  const uint8_t* data = source.data ? source.data : &bebop__empty_byte;
  reader->start = data;
  reader->current = data;
  reader->end = data + source.length;
  reader->context = context;
  return BEBOP_RESULT_OK;
}

void bebop_reader_reset(Bebop_Reader* reader, Bebop_View source)
{
  if (!reader || (!source.data && source.length != 0)) {
    return;
  }
  const uint8_t* data = source.data ? source.data : &bebop__empty_byte;
  reader->start = data;
  reader->current = data;
  reader->end = data + source.length;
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

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, sizeof(uint16_t));
  reader->current += sizeof(uint16_t);
#else
  const uint16_t b0 = *reader->current++;
  const uint16_t b1 = *reader->current++;
  *out = (b1 << 8) | b0;
#endif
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

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, sizeof(uint32_t));
  reader->current += sizeof(uint32_t);
#else
  const uint32_t b0 = *reader->current++;
  const uint32_t b1 = *reader->current++;
  const uint32_t b2 = *reader->current++;
  const uint32_t b3 = *reader->current++;
  *out = (b3 << 24) | (b2 << 16) | (b1 << 8) | b0;
#endif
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

#if BEBOP_WIRE_ASSUME_LE
  memcpy(out, reader->current, sizeof(uint64_t));
  reader->current += sizeof(uint64_t);
#else
  const uint64_t b0 = *reader->current++;
  const uint64_t b1 = *reader->current++;
  const uint64_t b2 = *reader->current++;
  const uint64_t b3 = *reader->current++;
  const uint64_t b4 = *reader->current++;
  const uint64_t b5 = *reader->current++;
  const uint64_t b6 = *reader->current++;
  const uint64_t b7 = *reader->current++;
  *out = (b7 << 0x38) | (b6 << 0x30) | (b5 << 0x28) | (b4 << 0x20) | (b3 << 0x18) | (b2 << 0x10)
      | (b1 << 0x08) | b0;
#endif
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

static Bebop_Result bebop_message_index_parse(Bebop_MessageIndex* out, Bebop_View encoded)
{
  if (!out || !encoded.data) {
    return BEBOP_RESULT_NULL;
  }
  if (encoded.length < BEBOP_WIRE_SIZE_LEN + 1) {
    return BEBOP_RESULT_MALFORMED;
  }

  const uint32_t body_length = bebop_wire_load_le(encoded.data, 4);
  if ((size_t)body_length != encoded.length - BEBOP_WIRE_SIZE_LEN || body_length == 0) {
    return BEBOP_RESULT_MALFORMED;
  }

  const uint8_t* body = encoded.data + BEBOP_WIRE_SIZE_LEN;
  const uint8_t* end = encoded.data + encoded.length;
  const uint8_t control = end[-1];
  const uint8_t width_code = control & 3u;
  const uint8_t kind = (control >> 2) & 7u;
  if ((control & 0xe0u) != 0 || width_code == 3) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint8_t width = (uint8_t)(1u << width_code);

  size_t directory_size;
  uint16_t field_count = 0;
  switch (kind) {
    case BEBOP_MESSAGE_DIRECTORY_EMPTY:
      directory_size = 0;
      break;
    case BEBOP_MESSAGE_DIRECTORY_TINY1:
    case BEBOP_MESSAGE_DIRECTORY_TINY2:
    case BEBOP_MESSAGE_DIRECTORY_TINY3:
      directory_size = kind;
      field_count = kind;
      break;
    case BEBOP_MESSAGE_DIRECTORY_MASK8:
      directory_size = 1;
      break;
    case BEBOP_MESSAGE_DIRECTORY_MASK16:
      directory_size = 2;
      break;
    case BEBOP_MESSAGE_DIRECTORY_MASK32:
      directory_size = 4;
      break;
    case BEBOP_MESSAGE_DIRECTORY_BLOCKS:
      if (body_length < 2) {
        return BEBOP_RESULT_MALFORMED;
      }
      directory_size = 1u + 5u * bebop_wire_popcount32(end[-2]);
      break;
    default:
      return BEBOP_RESULT_MALFORMED;
  }
  if (directory_size + 1 > body_length) {
    return BEBOP_RESULT_MALFORMED;
  }

  const uint8_t* directory = end - 1 - directory_size;
  if (kind >= BEBOP_MESSAGE_DIRECTORY_MASK8 && kind <= BEBOP_MESSAGE_DIRECTORY_MASK32) {
    field_count =
        (uint16_t)bebop_wire_popcount32(bebop_wire_load_le(directory, (uint8_t)directory_size));
  } else if (kind == BEBOP_MESSAGE_DIRECTORY_BLOCKS) {
    const uint8_t block_mask = directory[directory_size - 1];
    if (block_mask == 0) {
      return BEBOP_RESULT_MALFORMED;
    }
    const uint8_t* entry = directory;
    uint16_t rank = 0;
    for (uint8_t block = 0; block < 8; block++) {
      if ((block_mask & (uint8_t)(1u << block)) == 0) {
        continue;
      }
      if (entry[0] != rank) {
        return BEBOP_RESULT_MALFORMED;
      }
      const uint32_t mask = bebop_wire_load_le(entry + 1, 4);
      if (mask == 0 || (block == 7 && (mask & UINT32_C(0x80000000)) != 0)) {
        return BEBOP_RESULT_MALFORMED;
      }
      rank += (uint16_t)bebop_wire_popcount32(mask);
      entry += 5;
    }
    field_count = rank;
  }

  if (field_count == 0 && kind != BEBOP_MESSAGE_DIRECTORY_EMPTY) {
    return BEBOP_RESULT_MALFORMED;
  }
  if (field_count != 0 && kind == BEBOP_MESSAGE_DIRECTORY_EMPTY) {
    return BEBOP_RESULT_MALFORMED;
  }

  if (kind >= BEBOP_MESSAGE_DIRECTORY_TINY1 && kind <= BEBOP_MESSAGE_DIRECTORY_TINY3) {
    if (directory[0] == 0) {
      return BEBOP_RESULT_MALFORMED;
    }
    for (uint16_t i = 1; i < field_count; i++) {
      if (directory[i] <= directory[i - 1]) {
        return BEBOP_RESULT_MALFORMED;
      }
    }
  }

  const size_t boundary_count = field_count == 0 ? 0 : field_count - 1;
  if (boundary_count > (SIZE_MAX - directory_size - 1) / width) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t boundary_size = boundary_count * width;
  if (boundary_size + directory_size + 1 > body_length) {
    return BEBOP_RESULT_MALFORMED;
  }

  const uint8_t* boundaries = directory - boundary_size;
  const size_t payload_size = (size_t)(boundaries - body);
  uint32_t previous = 0;
  for (size_t i = 0; i < boundary_count; i++) {
    const uint32_t boundary = bebop_wire_load_le(boundaries + i * width, width);
    if (boundary < previous || boundary > payload_size) {
      return BEBOP_RESULT_MALFORMED;
    }
    previous = boundary;
  }
  if (field_count == 0 && payload_size != 0) {
    return BEBOP_RESULT_MALFORMED;
  }

  *out = (Bebop_MessageIndex) {.encoded = encoded,
                               .boundaries = boundaries,
                               .directory = directory,
                               .field_count = (uint8_t)field_count,
                               .offset_width = width,
                               .directory_kind = kind};
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_message_index_init(Bebop_MessageIndex* out, Bebop_View encoded)
{
  return bebop_message_index_parse(out, encoded);
}

Bebop_Result bebop_message_index_validate(const Bebop_MessageIndex* index)
{
  if (!index) {
    return BEBOP_RESULT_NULL;
  }
  Bebop_MessageIndex validated;
  return bebop_message_index_parse(&validated, index->encoded);
}

Bebop_Result bebop_message_index_begin(Bebop_MessageIndex* out, Bebop_View encoded)
{
  if (!out || !encoded.data) {
    return BEBOP_RESULT_NULL;
  }
  if (encoded.length < BEBOP_WIRE_SIZE_LEN + 1) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint32_t body_length = bebop_wire_load_le(encoded.data, 4);
  if ((size_t)body_length != encoded.length - BEBOP_WIRE_SIZE_LEN || body_length == 0) {
    return BEBOP_RESULT_MALFORMED;
  }

  const uint8_t* end = encoded.data + encoded.length;
  const uint8_t control = end[-1];
  const uint8_t width_code = control & 3u;
  const uint8_t kind = (control >> 2) & 7u;
  if ((control & 0xe0u) != 0 || width_code == 3) {
    return BEBOP_RESULT_MALFORMED;
  }

  const uint8_t width = (uint8_t)(1u << width_code);
  size_t directory_size;
  uint16_t field_count = 0;
  switch (kind) {
    case BEBOP_MESSAGE_DIRECTORY_EMPTY:
      directory_size = 0;
      break;
    case BEBOP_MESSAGE_DIRECTORY_TINY1:
    case BEBOP_MESSAGE_DIRECTORY_TINY2:
    case BEBOP_MESSAGE_DIRECTORY_TINY3:
      directory_size = kind;
      field_count = kind;
      break;
    case BEBOP_MESSAGE_DIRECTORY_MASK8:
      directory_size = 1;
      break;
    case BEBOP_MESSAGE_DIRECTORY_MASK16:
      directory_size = 2;
      break;
    case BEBOP_MESSAGE_DIRECTORY_MASK32:
      directory_size = 4;
      break;
    case BEBOP_MESSAGE_DIRECTORY_BLOCKS:
      if (body_length < 2 || end[-2] == 0) {
        return BEBOP_RESULT_MALFORMED;
      }
      directory_size = 1u + 5u * bebop_wire_popcount32(end[-2]);
      break;
    default:
      return BEBOP_RESULT_MALFORMED;
  }
  if ((size_t)directory_size + 1u > body_length) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint8_t* directory = end - 1 - directory_size;
  if (kind >= BEBOP_MESSAGE_DIRECTORY_MASK8 && kind <= BEBOP_MESSAGE_DIRECTORY_MASK32) {
    field_count =
        (uint16_t)bebop_wire_popcount32(bebop_wire_load_le(directory, (uint8_t)directory_size));
  } else if (kind == BEBOP_MESSAGE_DIRECTORY_BLOCKS) {
    const uint8_t block_mask = directory[directory_size - 1u];
    const uint8_t* entry = directory;
    uint16_t rank = 0;
    for (uint8_t block = 0; block < 8; block++) {
      if ((block_mask & (uint8_t)(1u << block)) == 0) {
        continue;
      }
      const uint32_t mask = bebop_wire_load_le(entry + 1, 4);
      if (entry[0] != rank || mask == 0 || (block == 7 && (mask & UINT32_C(0x80000000)) != 0)) {
        return BEBOP_RESULT_MALFORMED;
      }
      rank += (uint16_t)bebop_wire_popcount32(mask);
      entry += 5;
    }
    field_count = rank;
  }
  if (field_count == 0 && kind != BEBOP_MESSAGE_DIRECTORY_EMPTY) {
    return BEBOP_RESULT_MALFORMED;
  }
  if (kind >= BEBOP_MESSAGE_DIRECTORY_TINY1 && kind <= BEBOP_MESSAGE_DIRECTORY_TINY3) {
    if (directory[0] == 0) {
      return BEBOP_RESULT_MALFORMED;
    }
    for (uint16_t i = 1; i < field_count; i++) {
      if (directory[i] <= directory[i - 1]) {
        return BEBOP_RESULT_MALFORMED;
      }
    }
  }
  const size_t boundary_size = field_count == 0 ? 0 : ((size_t)field_count - 1u) * width;
  if (field_count == 0) {
    if (body_length != 1) {
      return BEBOP_RESULT_MALFORMED;
    }
  } else if (boundary_size + directory_size + 1u > body_length) {
    return BEBOP_RESULT_MALFORMED;
  }

  *out = (Bebop_MessageIndex) {.encoded = encoded,
                               .boundaries = directory - boundary_size,
                               .directory = directory,
                               .field_count = (uint8_t)field_count,
                               .offset_width = width,
                               .directory_kind = kind};
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_reader_read_message_index(Bebop_Reader* reader, Bebop_MessageIndex* out)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  const uint8_t* start = reader->current;
  uint32_t body_length;
  Bebop_Result result = bebop_reader_read_length(reader, &body_length);
  if (result != BEBOP_RESULT_OK) {
    reader->current = start;
    return result;
  }
  if ((size_t)body_length > bebop_reader_remaining(reader)) {
    reader->current = start;
    return BEBOP_RESULT_MALFORMED;
  }
  const Bebop_View encoded = {start, (size_t)body_length + BEBOP_WIRE_SIZE_LEN};
  result = bebop_message_index_parse(out, encoded);
  if (result == BEBOP_RESULT_OK) {
    reader->current = start + encoded.length;
  }
  return result;
}

Bebop_Result bebop_reader_begin_message_index(Bebop_Reader* reader, Bebop_MessageIndex* out)
{
  if (!reader || !out) {
    return BEBOP_RESULT_NULL;
  }
  const uint8_t* start = reader->current;
  uint32_t body_length;
  Bebop_Result result = bebop_reader_read_length(reader, &body_length);
  if (result != BEBOP_RESULT_OK) {
    reader->current = start;
    return result;
  }
  if ((size_t)body_length > bebop_reader_remaining(reader)) {
    reader->current = start;
    return BEBOP_RESULT_MALFORMED;
  }
  const Bebop_View encoded = {start, (size_t)body_length + BEBOP_WIRE_SIZE_LEN};
  result = bebop_message_index_begin(out, encoded);
  if (result == BEBOP_RESULT_OK) {
    reader->current = start + encoded.length;
  }
  return result;
}

static Bebop_Result bebop_message_field_at_rank(
    const Bebop_MessageIndex* index, uint8_t rank, Bebop_View* field
)
{
  if (rank >= index->field_count) {
    return BEBOP_RESULT_INVALID;
  }
  const uint8_t* body = index->encoded.data + BEBOP_WIRE_SIZE_LEN;
  const uint32_t start = rank == 0
      ? 0
      : bebop_wire_load_le(
            index->boundaries + ((size_t)rank - 1u) * index->offset_width, index->offset_width
        );
  const uint32_t end = (uint16_t)rank + 1u == index->field_count
      ? (uint32_t)(index->boundaries - body)
      : bebop_wire_load_le(
            index->boundaries + (size_t)rank * index->offset_width, index->offset_width
        );
  if (end < start || end > (size_t)(index->boundaries - body)) {
    return BEBOP_RESULT_MALFORMED;
  }
  *field = (Bebop_View) {body + start, end - start};
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_message_index_field_at(
    const Bebop_MessageIndex* index, uint8_t rank, Bebop_View* field
)
{
  if (!index || !field) {
    return BEBOP_RESULT_NULL;
  }
  return bebop_message_field_at_rank(index, rank, field);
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
  if (tag == 0 || index->field_count == 0) {
    return BEBOP_RESULT_OK;
  }

  uint32_t rank;
  switch (index->directory_kind) {
    case BEBOP_MESSAGE_DIRECTORY_TINY1:
    case BEBOP_MESSAGE_DIRECTORY_TINY2:
    case BEBOP_MESSAGE_DIRECTORY_TINY3:
      for (rank = 0; rank < index->field_count; rank++) {
        if (index->directory[rank] == tag) {
          break;
        }
        if (index->directory[rank] > tag) {
          return BEBOP_RESULT_OK;
        }
      }
      if (rank == index->field_count) {
        return BEBOP_RESULT_OK;
      }
      break;
    case BEBOP_MESSAGE_DIRECTORY_MASK8:
    case BEBOP_MESSAGE_DIRECTORY_MASK16:
    case BEBOP_MESSAGE_DIRECTORY_MASK32: {
      const uint8_t mask_width =
          (uint8_t)(1u << (index->directory_kind - BEBOP_MESSAGE_DIRECTORY_MASK8));
      if (tag > mask_width * 8u) {
        return BEBOP_RESULT_OK;
      }
      const uint32_t mask = bebop_wire_load_le(index->directory, mask_width);
      const uint32_t bit = UINT32_C(1) << (tag - 1u);
      if ((mask & bit) == 0) {
        return BEBOP_RESULT_OK;
      }
      rank = bebop_wire_popcount32(mask & (bit - 1u));
      break;
    }
    case BEBOP_MESSAGE_DIRECTORY_BLOCKS: {
      const uint8_t block = (uint8_t)((tag - 1u) >> 5);
      const uint8_t block_bit = (uint8_t)(1u << block);
      const uint8_t top_mask = index->encoded.data[index->encoded.length - 2];
      if ((top_mask & block_bit) == 0) {
        return BEBOP_RESULT_OK;
      }
      const uint8_t* entry =
          index->directory + 5u * bebop_wire_popcount32(top_mask & (block_bit - 1u));
      const uint32_t mask = bebop_wire_load_le(entry + 1, 4);
      const uint32_t bit = UINT32_C(1) << ((tag - 1u) & 31u);
      if ((mask & bit) == 0) {
        return BEBOP_RESULT_OK;
      }
      rank = entry[0] + bebop_wire_popcount32(mask & (bit - 1u));
      break;
    }
    default:
      return BEBOP_RESULT_MALFORMED;
  }

  Bebop_Result result = bebop_message_field_at_rank(index, (uint8_t)rank, field);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  *present = true;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_message_index_block_masks(const Bebop_MessageIndex* index, uint32_t masks[8])
{
  if (!index || !masks) {
    return BEBOP_RESULT_NULL;
  }
  if (index->directory_kind != BEBOP_MESSAGE_DIRECTORY_BLOCKS) {
    return BEBOP_RESULT_INVALID;
  }
  memset(masks, 0, 8u * sizeof(*masks));
  const uint8_t top_mask = index->encoded.data[index->encoded.length - 2u];
  const uint8_t* entry = index->directory;
  for (uint8_t block = 0; block < 8; block++) {
    if ((top_mask & (uint8_t)(1u << block)) != 0) {
      masks[block] = bebop_wire_load_le(entry + 1, 4);
      entry += 5;
    }
  }
  return BEBOP_RESULT_OK;
}

void bebop_message_field_iterator_init(
    Bebop_MessageFieldIterator* iterator, const Bebop_MessageIndex* index
)
{
  if (!iterator) {
    return;
  }
  *iterator = (Bebop_MessageFieldIterator) {.index = index,
                                            .block_entry = index ? index->directory : NULL,
                                            .pending_tags = 0,
                                            .rank = 0,
                                            .block = 0,
                                            .tag_base = 0};
  if (!index) {
    return;
  }
  if (index->directory_kind >= BEBOP_MESSAGE_DIRECTORY_MASK8
      && index->directory_kind <= BEBOP_MESSAGE_DIRECTORY_MASK32)
  {
    const uint8_t width = (uint8_t)(1u << (index->directory_kind - BEBOP_MESSAGE_DIRECTORY_MASK8));
    iterator->pending_tags = bebop_wire_load_le(index->directory, width);
  }
}

Bebop_Result bebop_message_field_iterator_next_tag(
    Bebop_MessageFieldIterator* iterator, uint8_t* tag, bool* present
)
{
  if (!iterator || !iterator->index || !tag || !present) {
    return BEBOP_RESULT_NULL;
  }
  const Bebop_MessageIndex* index = iterator->index;
  *present = false;
  if (iterator->rank == index->field_count) {
    return BEBOP_RESULT_OK;
  }

  if (index->directory_kind >= BEBOP_MESSAGE_DIRECTORY_TINY1
      && index->directory_kind <= BEBOP_MESSAGE_DIRECTORY_TINY3)
  {
    *tag = index->directory[iterator->rank];
  } else if (index->directory_kind >= BEBOP_MESSAGE_DIRECTORY_MASK8
             && index->directory_kind <= BEBOP_MESSAGE_DIRECTORY_MASK32)
  {
    const uint32_t bit = bebop_wire_ctz32(iterator->pending_tags);
    *tag = (uint8_t)(bit + 1u);
    iterator->pending_tags &= iterator->pending_tags - 1u;
  } else if (index->directory_kind == BEBOP_MESSAGE_DIRECTORY_BLOCKS) {
    while (iterator->pending_tags == 0) {
      const uint8_t top_mask = index->encoded.data[index->encoded.length - 2];
      while (iterator->block < 8 && (top_mask & (uint8_t)(1u << iterator->block)) == 0) {
        iterator->block++;
      }
      if (iterator->block == 8) {
        return BEBOP_RESULT_MALFORMED;
      }
      iterator->tag_base = (uint8_t)(iterator->block * 32u);
      iterator->pending_tags = bebop_wire_load_le(iterator->block_entry + 1, 4);
      iterator->block_entry += 5;
      iterator->block++;
    }
    const uint32_t bit = bebop_wire_ctz32(iterator->pending_tags);
    *tag = (uint8_t)(iterator->tag_base + bit + 1u);
    iterator->pending_tags &= iterator->pending_tags - 1u;
  } else {
    return BEBOP_RESULT_MALFORMED;
  }

  iterator->rank++;
  *present = true;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_message_field_iterator_next(
    Bebop_MessageFieldIterator* iterator, uint8_t* tag, Bebop_View* field, bool* present
)
{
  if (!iterator || !tag || !field || !present) {
    return BEBOP_RESULT_NULL;
  }
  *field = (Bebop_View) {NULL, 0};
  Bebop_Result result = bebop_message_field_iterator_next_tag(iterator, tag, present);
  if (result != BEBOP_RESULT_OK || !*present) {
    return result;
  }
  return bebop_message_field_at_rank(iterator->index, (uint8_t)(iterator->rank - 1u), field);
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
  if (BEBOP_WIRE_UNLIKELY(additional_bytes > SIZE_MAX - used_size)) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t target_size = used_size + additional_bytes;
  size_t new_size = current_size > 0 ? current_size : 16;

  while (new_size < target_size) {
    if (BEBOP_WIRE_UNLIKELY(new_size > SIZE_MAX / 2)) {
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

static inline void bebop_wire_copy_string(uint8_t* out, const char* text, size_t length)
{
  if (length > 32) {
    memcpy(out, text, length);
  } else if (length >= 16) {
    memcpy(out, text, 16);
    memcpy(out + length - 16, text + length - 16, 16);
  } else if (length >= 8) {
    memcpy(out, text, 8);
    memcpy(out + length - 8, text + length - 8, 8);
  } else if (length >= 4) {
    memcpy(out, text, 4);
    memcpy(out + length - 4, text + length - 4, 4);
  } else if (length != 0) {
    out[0] = (uint8_t)text[0];
    out[length / 2] = (uint8_t)text[length / 2];
    out[length - 1] = (uint8_t)text[length - 1];
  }
}

Bebop_Result bebop_writer_write_string(Bebop_Writer* restrict writer, Bebop_String value)
{
  if (!writer || !value.data) {
    return BEBOP_RESULT_NULL;
  }

  if (BEBOP_WIRE_UNLIKELY(value.length >= UINT32_MAX || value.length > SIZE_MAX - 5)) {
    return BEBOP_RESULT_OVERFLOW;
  }

  uint8_t* destination;
  const Bebop_Result result = bebop_wire_writer_take(writer, value.length + 5, &destination);
  if (BEBOP_WIRE_UNLIKELY(result != BEBOP_RESULT_OK)) {
    return result;
  }

  bebop_wire_store_le(&destination, (uint32_t)value.length, 4);
  bebop_wire_copy_string(destination, value.data, value.length);
  destination[value.length] = '\0';
  return BEBOP_RESULT_OK;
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

enum {
  BEBOP_VIEW_INDEX_HEADER_BYTES = 28,
  BEBOP_VIEW_INDEX_COUNT_POSITION = 24,
  BEBOP_VIEW_INDEX_ROOT_POSITION = 20,
  BEBOP_VIEW_INDEX_SIZE_POSITION = 16
};

static uint8_t bebop_view_index_width(Bebop_ViewIndexKind kind)
{
  switch (kind) {
    case BEBOP_VIEW_INDEX_OFFSETS:
    case BEBOP_VIEW_INDEX_FENCES:
      return 4;
    case BEBOP_VIEW_INDEX_RECORDS:
      return 8;
    case BEBOP_VIEW_INDEX_MAP_ENTRIES:
      return 12;
    default:
      return 0;
  }
}

static void bebop_view_index_store(uint8_t* data, uint32_t value)
{
#if BEBOP_WIRE_ASSUME_LE
  memcpy(data, &value, sizeof(value));
#else
  for (size_t i = 0; i < sizeof(value); ++i) {
    data[i] = (uint8_t)(value >> (i * 8));
  }
#endif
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

int bebop_view_compare_map_key(Bebop_MapKeyKind kind, const void* left, const void* right)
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

#define BEBOP_MAP_SORT_COMPARE(name, kind) \
  static int bebop_map_sort_##name(const void* left, const void* right) \
  { \
    const Bebop_MapSlot* a = left; \
    const Bebop_MapSlot* b = right; \
    return bebop_view_compare_map_key(kind, a->key, b->key); \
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

struct Bebop_ViewIndexScratch {
  Bebop_ViewIndexScratch* previous;
  size_t size;
  Bebop_MapSlot entries[];
};

static void bebop_view_index_free_scratch(Bebop_ViewIndexBuilder* builder)
{
  Bebop_ViewIndexScratch* scratch = builder->scratch;
  builder->scratch = scratch->previous;
  bebop_wire_arena_impl_t* arena = builder->index->context->arena;
  arena->alloc(scratch, scratch->size, 0, arena->alloc_ctx);
}

void bebop_view_index_release_map(
    Bebop_ViewIndexBuilder* builder, const Bebop_ViewIndexMapOrder* order
)
{
  if (order->entries != order->local) {
    bebop_view_index_free_scratch(builder);
  }
}

static Bebop_Result bebop_view_index_order_u32(
    Bebop_ViewIndexBuilder* builder, Bebop_ViewIndexMapOrder* order, uint32_t sign
)
{
  uint32_t buckets[4][256] = {0};
  for (size_t row = 0; row < order->count; ++row) {
    uint32_t key;
    memcpy(&key, order->entries[row].key, sizeof(key));
    key ^= sign;
    for (unsigned pass = 0; pass < BEBOP_ARRAY_COUNT(buckets); ++pass) {
      ++buckets[pass][key & UINT32_C(0xff)];
      key >>= 8;
    }
  }
  bebop_wire_arena_impl_t* arena = builder->index->context->arena;
  const size_t size = order->count * sizeof(Bebop_MapSlot);
  Bebop_MapSlot* scratch = arena->alloc(NULL, 0, size, arena->alloc_ctx);
  if (!scratch) {
    return BEBOP_RESULT_OOM;
  }
  Bebop_MapSlot* source = order->entries;
  Bebop_MapSlot* target = scratch;
  for (unsigned pass = 0; pass < BEBOP_ARRAY_COUNT(buckets); ++pass) {
    uint32_t* offsets = buckets[pass];
    uint32_t end = 0;
    bool uniform = false;
    for (unsigned digit = 0; digit < BEBOP_ARRAY_COUNT(buckets[pass]); ++digit) {
      const uint32_t count = offsets[digit];
      if (count == order->count) {
        uniform = true;
        break;
      }
      offsets[digit] = end;
      end += count;
    }
    if (uniform) {
      continue;
    }
    for (size_t row = 0; row < order->count; ++row) {
      uint32_t key;
      memcpy(&key, source[row].key, sizeof(key));
      const uint32_t digit = ((key ^ sign) >> (pass * 8)) & UINT32_C(0xff);
      target[offsets[digit]++] = source[row];
    }
    Bebop_MapSlot* prior = source;
    source = target;
    target = prior;
  }
  if (source != order->entries) {
    memcpy(order->entries, source, size);
  }
  arena->alloc(scratch, size, 0, arena->alloc_ctx);
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_sort_map(
    Bebop_ViewIndexBuilder* builder, const Bebop_Map* map, Bebop_MapKeyKind kind,
    Bebop_ViewIndexMapOrder* out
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
  if (!builder || !map || !out) {
    return BEBOP_RESULT_NULL;
  }
  if ((unsigned)kind >= BEBOP_ARRAY_COUNT(compare)) {
    return BEBOP_RESULT_INVALID;
  }
  if (map->length > UINT32_MAX || map->length > (SIZE_MAX - sizeof(Bebop_ViewIndexScratch)) / sizeof(Bebop_MapSlot)) {
    return BEBOP_RESULT_OVERFLOW;
  }
  out->count = map->length;
  out->entries = out->local;
  if (out->count > BEBOP_ARRAY_COUNT(out->local)) {
    bebop_wire_arena_impl_t* arena = builder->index->context->arena;
    const size_t size = sizeof(Bebop_ViewIndexScratch) + out->count * sizeof(Bebop_MapSlot);
    Bebop_ViewIndexScratch* scratch = arena->alloc(NULL, 0, size, arena->alloc_ctx);
    if (!scratch) {
      return BEBOP_RESULT_OOM;
    }
    scratch->size = size;
    scratch->previous = builder->scratch;
    builder->scratch = scratch;
    out->entries = scratch->entries;
  }

  Bebop_MapIter iter;
  bebop_map_iter_init(&iter, map);
  bool ordered = true;
  for (size_t i = 0; i < out->count; ++i) {
    Bebop_MapSlot* slot = &out->entries[i];
    if (!bebop_map_iter_next(&iter, &slot->key, &slot->value)) {
      bebop_view_index_release_map(builder, out);
      return BEBOP_RESULT_INVALID;
    }
    if (ordered && i != 0 && compare[kind](slot - 1, slot) >= 0) {
      ordered = false;
    }
  }
  if (!ordered) {
    if (out->entries == out->local) {
      for (size_t i = 1; i < out->count; ++i) {
        const Bebop_MapSlot entry = out->entries[i];
        size_t position = i;
        while (position != 0 && compare[kind](&entry, &out->entries[position - 1]) < 0) {
          out->entries[position] = out->entries[position - 1];
          --position;
        }
        out->entries[position] = entry;
      }
    } else if (out->count >= 256 && (kind == BEBOP_MAP_KEY_I32 || kind == BEBOP_MAP_KEY_U32)) {
      uint32_t sign = 0;
      if (kind == BEBOP_MAP_KEY_I32) {
        sign = UINT32_C(0x80000000);
      }
      const Bebop_Result result = bebop_view_index_order_u32(builder, out, sign);
      if (result != BEBOP_RESULT_OK) {
        bebop_view_index_release_map(builder, out);
        return result;
      }
    } else {
      qsort(out->entries, out->count, sizeof(*out->entries), compare[kind]);
    }
    for (size_t i = 1; i < out->count; ++i) {
      if (compare[kind](&out->entries[i - 1], &out->entries[i]) == 0) {
        bebop_view_index_release_map(builder, out);
        return BEBOP_RESULT_INVALID;
      }
    }
  }
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_begin(
    Bebop_ViewIndexBuilder* builder,
    Bebop_Writer* payload,
    Bebop_Writer* index,
    Bebop_UInt128 id
)
{
  if (!builder || !payload || !index) {
    return BEBOP_RESULT_NULL;
  }
  if (payload == index) {
    return BEBOP_RESULT_INVALID;
  }
  const Bebop_Result result = bebop_writer_reserve(index, BEBOP_VIEW_INDEX_HEADER_BYTES);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  *builder = (Bebop_ViewIndexBuilder) {
      .payload = payload,
      .index = index,
      .payload_start = bebop_writer_length(payload),
      .index_start = bebop_writer_length(index),
  };
  const Bebop_Result written = bebop_writer_write_u128(index, id);
  if (written != BEBOP_RESULT_OK) {
    return written;
  }
  memset(index->current, 0, BEBOP_VIEW_INDEX_HEADER_BYTES - sizeof(id));
  index->current += BEBOP_VIEW_INDEX_HEADER_BYTES - sizeof(id);
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_reserve(
    Bebop_ViewIndexBuilder* builder,
    Bebop_ViewIndexKind kind,
    size_t count,
    Bebop_ViewIndexReservation* block
)
{
  if (!builder || !block) {
    return BEBOP_RESULT_NULL;
  }
  const uint8_t width = bebop_view_index_width(kind);
  if (width == 0) {
    return BEBOP_RESULT_INVALID;
  }
  const size_t overhead = BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES;
  Bebop_Writer* index = builder->index;
  const size_t start = bebop_writer_length(index);
  if (start < builder->index_start) {
    return BEBOP_RESULT_INVALID;
  }
  const size_t offset = start - builder->index_start;
  if (offset > UINT32_MAX - overhead || count > (UINT32_MAX - offset - overhead) / width) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t length = overhead + count * width;
  const Bebop_Result result = bebop_writer_reserve(index, length);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  uint8_t* bytes = index->current;
  bebop_view_index_store(bytes, (uint32_t)(length - 4));
  bytes[4] = (uint8_t)kind;
  bebop_view_index_store(bytes + 5, (uint32_t)count);
  if (kind != BEBOP_VIEW_INDEX_OFFSETS && kind != BEBOP_VIEW_INDEX_FENCES) {
    memset(bytes + BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES, 0xff, count * width);
  }
  index->current += length;
  ++builder->block_count;
  *block = (Bebop_ViewIndexReservation) {
      .entries_position = start + BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES,
      .offset = (uint32_t)offset,
      .count = (uint32_t)count,
      .width = width,
  };
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_set(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_ViewIndexReservation* block,
    size_t entry,
    unsigned member,
    uint32_t value
)
{
  if (!builder || !block) {
    return BEBOP_RESULT_NULL;
  }
  if (entry >= block->count || member >= block->width / sizeof(uint32_t)) {
    return BEBOP_RESULT_INVALID;
  }
  return bebop_writer_end_length(
      builder->index, block->entries_position + entry * block->width + member * sizeof(uint32_t), value
  );
}

Bebop_Result bebop_view_index_write_map_u32(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_ViewIndexMapOrder* order,
    const Bebop_ViewIndexReservation* block,
    uint32_t sign
)
{
  if (order->count > SIZE_MAX / 8) {
    return BEBOP_RESULT_OVERFLOW;
  }
  const size_t size = order->count * 8;
  Bebop_Writer* payload = builder->payload;
  const Bebop_Result result = bebop_writer_reserve(payload, size);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  uint8_t* entry = payload->current;
  uint8_t* fence = builder->index->buffer + block->entries_position;
  for (size_t row = 0; row < order->count; ++row, entry += 8) {
    uint32_t key;
    uint32_t value;
    memcpy(&key, order->entries[row].key, sizeof(key));
    memcpy(&value, order->entries[row].value, sizeof(value));
    bebop_view_index_store(entry, key);
    bebop_view_index_store(entry + 4, value);
    if (row % 8 == 0) {
      bebop_view_index_store(fence, key ^ sign);
      fence += 4;
    }
  }
  payload->current += size;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_position(const Bebop_ViewIndexBuilder* builder, uint32_t* position)
{
  if (!builder || !position) {
    return BEBOP_RESULT_NULL;
  }
  const size_t length = bebop_writer_length(builder->payload);
  if (length < builder->payload_start || length - builder->payload_start >= BEBOP_VIEW_INDEX_NONE) {
    return BEBOP_RESULT_OVERFLOW;
  }
  *position = (uint32_t)(length - builder->payload_start);
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_set_entry(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_ViewIndexReservation* block,
    size_t entry,
    uint32_t offset,
    uint32_t child
)
{
  if (block->width == 4) {
    return bebop_view_index_set(builder, block, entry, 0, offset);
  }
  Bebop_Result result = bebop_view_index_set(builder, block, entry, 0, offset);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  return bebop_view_index_set_child(builder, block, entry, 1, child);
}

Bebop_Result bebop_view_index_set_child(
    Bebop_ViewIndexBuilder* builder,
    const Bebop_ViewIndexReservation* block,
    size_t entry,
    unsigned member,
    uint32_t child
)
{
  if (!builder || !block) {
    return BEBOP_RESULT_NULL;
  }
  if (entry >= block->count || member >= block->width / sizeof(uint32_t)) {
    return BEBOP_RESULT_INVALID;
  }
  if (child != BEBOP_VIEW_INDEX_NONE) {
    const size_t word = block->entries_position - builder->index_start
                      + entry * block->width + member * sizeof(uint32_t);
    if (child <= word) {
      return BEBOP_RESULT_INVALID;
    }
    child -= (uint32_t)word;
  }
  return bebop_view_index_set(builder, block, entry, member, child);
}

Bebop_Result bebop_view_index_finish(Bebop_ViewIndexBuilder* builder, uint32_t root_offset)
{
  uint32_t payload_size;
  Bebop_Result result = bebop_view_index_position(builder, &payload_size);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  Bebop_Writer* index = builder->index;
  const size_t start = builder->index_start;
  const size_t length = bebop_writer_length(index);
  if (length < start || length - start < BEBOP_VIEW_INDEX_HEADER_BYTES
      || (root_offset != BEBOP_VIEW_INDEX_NONE
          && (root_offset < BEBOP_VIEW_INDEX_HEADER_BYTES || root_offset >= length - start))) {
    return BEBOP_RESULT_INVALID;
  }
  result = bebop_writer_end_length(index, start + BEBOP_VIEW_INDEX_SIZE_POSITION, payload_size);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  result = bebop_writer_end_length(index, start + BEBOP_VIEW_INDEX_ROOT_POSITION, root_offset);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  return bebop_writer_end_length(index, start + BEBOP_VIEW_INDEX_COUNT_POSITION, builder->block_count);
}

void bebop_view_index_abort(Bebop_ViewIndexBuilder* builder)
{
  while (builder->scratch) {
    bebop_view_index_free_scratch(builder);
  }
  Bebop_Writer* payload = builder->payload;
  payload->current = payload->buffer;
  if (builder->payload_start != 0) {
    payload->current += builder->payload_start;
  }
  builder->index->current = builder->index->buffer + builder->index_start;
}

Bebop_Result bebop_view_index_open(
    Bebop_ViewIndexReader* out, Bebop_ViewIndexInput input, Bebop_View payload, Bebop_UInt128 id
)
{
  if (!out) {
    return BEBOP_RESULT_NULL;
  }
  const Bebop_View metadata = input.bytes;
  if (metadata.length < BEBOP_VIEW_INDEX_HEADER_BYTES || !metadata.data
      || (payload.length != 0 && !payload.data)
      || metadata.length > UINT32_MAX) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint8_t* bytes = metadata.data;
#if BEBOP_WIRE_ASSUME_LE
  const bool schema_matches = memcmp(bytes, &id, sizeof(id)) == 0;
#else
  Bebop_Reader reader = {bytes, bytes, bytes + sizeof(id), NULL};
  Bebop_UInt128 schema;
  const bool schema_matches =
      bebop_reader_read_u128(&reader, &schema) == BEBOP_RESULT_OK
      && memcmp(&schema, &id, sizeof(id)) == 0;
#endif
  const uint32_t payload_size = bebop_view_index_word(bytes + sizeof(id));
  const uint32_t root = bebop_view_index_word(bytes + BEBOP_VIEW_INDEX_ROOT_POSITION);
  const uint32_t count = bebop_view_index_word(bytes + BEBOP_VIEW_INDEX_COUNT_POSITION);
  if (!schema_matches || payload_size == BEBOP_VIEW_INDEX_NONE || payload_size != payload.length
      || count > (metadata.length - BEBOP_VIEW_INDEX_HEADER_BYTES) / BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES
      || (root == BEBOP_VIEW_INDEX_NONE
          && (count != 0 || metadata.length != BEBOP_VIEW_INDEX_HEADER_BYTES))
      || (root != BEBOP_VIEW_INDEX_NONE && (count == 0 || root != BEBOP_VIEW_INDEX_HEADER_BYTES))) {
    return BEBOP_RESULT_MALFORMED;
  }
  if (!payload.data) {
    payload.data = &bebop__empty_byte;
  }
  Bebop_ViewIndexReader view = {.encoded = metadata, .payload = payload, .root_offset = root};
  if (root != BEBOP_VIEW_INDEX_NONE) {
    size_t offset = root;
    uint32_t blocks = count;
    if (input.trusted) {
      blocks = 1;
    }
    for (uint32_t i = 0; i < blocks; ++i) {
      Bebop_ViewIndexTable block;
      const Bebop_Result result = bebop_view_index_read_block(&view, (uint32_t)offset, &block);
      if (result != BEBOP_RESULT_OK) {
        return result;
      }
      offset += BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES + block.entries.length;
    }
    if (!input.trusted && offset != metadata.length) {
      return BEBOP_RESULT_MALFORMED;
    }
  }
  *out = view;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_read_block(
    const Bebop_ViewIndexReader* index, uint32_t offset, Bebop_ViewIndexTable* block
)
{
  if (!index || !block) {
    return BEBOP_RESULT_NULL;
  }
  const Bebop_View encoded = index->encoded;
  if (!encoded.data || offset < BEBOP_VIEW_INDEX_HEADER_BYTES || offset > encoded.length
      || encoded.length - offset < BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint8_t* bytes = encoded.data + offset;
  const uint32_t length = bebop_view_index_word(bytes);
  if (length < 5 || length > encoded.length - offset - sizeof(uint32_t)) {
    return BEBOP_RESULT_MALFORMED;
  }
  const Bebop_ViewIndexKind kind = (Bebop_ViewIndexKind)bytes[4];
  const uint8_t width = bebop_view_index_width(kind);
  const uint32_t count = bebop_view_index_word(bytes + 5);
  const uint32_t entries_size = length - 5;
  if (width == 0 || (uint64_t)count * width != entries_size) {
    return BEBOP_RESULT_MALFORMED;
  }
  *block = (Bebop_ViewIndexTable) {
      .entries = bebop_view(bytes + BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES, entries_size),
      .count = count, .kind = kind,
  };
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_check_block(
    Bebop_ViewIndexCheck* check, Bebop_ViewIndexKind kind, size_t count, Bebop_ViewIndexTable* out
)
{
  if (bebop_view_index_read_block(check->reader, check->next, out) != BEBOP_RESULT_OK
      || out->kind != kind || out->count != count) {
    return BEBOP_RESULT_MALFORMED;
  }
  check->next += (uint32_t)(BEBOP_VIEW_INDEX_BLOCK_HEADER_BYTES + out->entries.length);
  check->count++;
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_check_finish(const Bebop_ViewIndexCheck* check)
{
  const Bebop_View encoded = check->reader->encoded;
  if (check->next != encoded.length
      || check->count != bebop_view_index_word(encoded.data + BEBOP_VIEW_INDEX_COUNT_POSITION)) {
    return BEBOP_RESULT_MALFORMED;
  }
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_get(
    const Bebop_ViewIndexTable* block, size_t entry, unsigned member, uint32_t* value
)
{
  if (!block || !value) {
    return BEBOP_RESULT_NULL;
  }
  const uint8_t width = bebop_view_index_width(block->kind);
  if (width == 0 || !block->entries.data || entry >= block->count
      || member >= width / sizeof(uint32_t)
      || block->count > block->entries.length / width) {
    return BEBOP_RESULT_INVALID;
  }
  const uint8_t* bytes = block->entries.data + entry * width + member * sizeof(uint32_t);
  *value = bebop_view_index_word(bytes);
  return BEBOP_RESULT_OK;
}

static bool bebop_view_index_relative(Bebop_View payload, Bebop_View range, uint32_t* start)
{
  const uintptr_t payload_start = (uintptr_t)payload.data;
  const uintptr_t range_start = (uintptr_t)range.data;
  if (range_start < payload_start || range_start - payload_start > payload.length
      || range.length > payload.length - (range_start - payload_start)) {
    return false;
  }
  *start = (uint32_t)(range_start - payload_start);
  return true;
}

static Bebop_Result bebop_view_index_child(
    Bebop_ViewIndexCursor cursor,
    const Bebop_ViewIndexTable* table,
    size_t row,
    unsigned member,
    Bebop_ViewIndexCursor* child
)
{
  *child = (Bebop_ViewIndexCursor) {0};
  if (table->kind == BEBOP_VIEW_INDEX_OFFSETS) {
    return BEBOP_RESULT_OK;
  }
  uint32_t delta;
  if (bebop_view_index_get(table, row, member, &delta) != BEBOP_RESULT_OK) {
    return BEBOP_RESULT_MALFORMED;
  }
  if (delta != BEBOP_VIEW_INDEX_NONE) {
    const size_t word = (size_t)(table->entries.data - cursor.reader->encoded.data)
                      + row * bebop_view_index_width(table->kind) + member * sizeof(uint32_t);
    if (delta == 0 || delta >= cursor.reader->encoded.length - word) {
      return BEBOP_RESULT_MALFORMED;
    }
    *child = (Bebop_ViewIndexCursor) {.reader = cursor.reader, .block = (uint32_t)(word + delta)};
  }
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_range(
    Bebop_ViewIndexCursor cursor,
    Bebop_View parent,
    size_t row,
    Bebop_View* range,
    Bebop_ViewIndexCursor* child
)
{
  Bebop_ViewIndexTable table;
  uint32_t relative;
  if (!cursor.reader || !bebop_view_index_relative(cursor.reader->payload, parent, &relative)
      || bebop_view_index_read_block(cursor.reader, cursor.block, &table) != BEBOP_RESULT_OK
      || table.kind == BEBOP_VIEW_INDEX_FENCES || row >= table.count || row + 1 >= table.count) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint8_t width = bebop_view_index_width(table.kind);
  const uint8_t* entry = table.entries.data + row * width;
  const uint32_t start = bebop_view_index_word(entry);
  const uint32_t end = bebop_view_index_word(entry + width);
  if (start < relative || end < start || end - relative > parent.length) {
    return BEBOP_RESULT_MALFORMED;
  }
  const unsigned link = table.kind == BEBOP_VIEW_INDEX_MAP_ENTRIES ? 2 : 1;
  Bebop_Result result = bebop_view_index_child(cursor, &table, row, link, child);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  *range = bebop_view(parent.data + (start - relative), end - start);
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_message_field(
    Bebop_ViewIndexCursor cursor, Bebop_View field, size_t row, Bebop_ViewIndexCursor* child
)
{
  Bebop_ViewIndexTable table;
  uint32_t relative, start;
  if (!cursor.reader || !bebop_view_index_relative(cursor.reader->payload, field, &relative)
      || bebop_view_index_read_block(cursor.reader, cursor.block, &table) != BEBOP_RESULT_OK
      || table.kind != BEBOP_VIEW_INDEX_RECORDS
      || bebop_view_index_get(&table, row, 0, &start) != BEBOP_RESULT_OK || start != relative) {
    return BEBOP_RESULT_MALFORMED;
  }
  return bebop_view_index_child(cursor, &table, row, 1, child);
}

Bebop_Result bebop_view_index_sequence(
    Bebop_ViewIndexCursor* cursor, Bebop_View elements, uint32_t count, bool map, uint32_t stride
)
{
  Bebop_ViewIndexTable table;
  uint32_t relative, start, end;
  if (!cursor->reader || !bebop_view_index_relative(cursor->reader->payload, elements, &relative)
      || bebop_view_index_read_block(cursor->reader, cursor->block, &table) != BEBOP_RESULT_OK) {
    return BEBOP_RESULT_MALFORMED;
  }
  if (map && stride != 0) {
    if (table.kind != BEBOP_VIEW_INDEX_FENCES || table.count != ((uint64_t)count + 7) / 8
        || count > elements.length / stride || count * (size_t)stride != elements.length) {
      return BEBOP_RESULT_MALFORMED;
    }
    cursor->kind = (uint8_t)table.kind;
    return BEBOP_RESULT_OK;
  }
  if (count == UINT32_MAX || table.count != count + 1
      || bebop_view_index_get(&table, 0, 0, &start) != BEBOP_RESULT_OK
      || bebop_view_index_get(&table, count, 0, &end) != BEBOP_RESULT_OK
      || start != relative || end < start || end - start != elements.length) {
    return BEBOP_RESULT_MALFORMED;
  }
  if (map) {
    if (table.kind == BEBOP_VIEW_INDEX_OFFSETS || table.kind == BEBOP_VIEW_INDEX_MAP_ENTRIES) {
      cursor->kind = (uint8_t)table.kind;
      return BEBOP_RESULT_OK;
    }
    return BEBOP_RESULT_MALFORMED;
  }
  if (table.kind == BEBOP_VIEW_INDEX_OFFSETS || table.kind == BEBOP_VIEW_INDEX_RECORDS) {
    cursor->kind = (uint8_t)table.kind;
    return BEBOP_RESULT_OK;
  }
  return BEBOP_RESULT_MALFORMED;
}

Bebop_Result bebop_view_index_union(
    Bebop_ViewIndexCursor cursor, Bebop_View branch, Bebop_ViewIndexCursor* child
)
{
  Bebop_View region;
  Bebop_Result result = bebop_view_index_range(cursor, branch, 0, &region, child);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  if (region.data != branch.data || region.length != branch.length) {
    return BEBOP_RESULT_MALFORMED;
  }
  return BEBOP_RESULT_OK;
}

typedef struct {
  Bebop_ViewMapKey key;
  uint32_t row;
} Bebop_ViewMapEntry;

struct Bebop_ViewMapTable {
  union {
    Bebop_Map rows;
    struct {
      uint64_t* slots;
      size_t mask;
      unsigned shift;
    } packed;
  };
  uint64_t offset;
  Bebop_MapKeyKind kind;
  bool is_packed;
  Bebop_ViewMapEntry* entries;
  const uint8_t* start;
  uint32_t* offsets;
  uint32_t count;
  uint32_t stride;
};

struct Bebop_ViewMapLookups {
  Bebop_Map maps;
  const uint8_t* payload;
  bool local;
};

static bool bebop__map_reserve(Bebop_Map* map, size_t count);

#define BEBOP_VIEW_MAP_KEYS(visit) \
  visit(BOOL, boolean, bool) \
  visit(I8, i8, i8) \
  visit(U8, u8, byte) \
  visit(I16, i16, i16) \
  visit(U16, u16, u16) \
  visit(I32, i32, i32) \
  visit(U32, u32, u32) \
  visit(I64, i64, i64) \
  visit(U64, u64, u64) \
  visit(I128, i128, i128) \
  visit(U128, u128, u128) \
  visit(STRING, string, string) \
  visit(UUID, uuid, uuid)

static Bebop_Result bebop_view_read_map_key(
    Bebop_Reader* reader, Bebop_MapKeyKind kind, Bebop_ViewMapKey* key
)
{
#define BEBOP_READ_WIRE_KEY(name, member, read) \
  case BEBOP_MAP_KEY_##name: \
    return bebop_reader_read_##read(reader, &key->member);
  switch (kind) {
    BEBOP_VIEW_MAP_KEYS(BEBOP_READ_WIRE_KEY)
  }
#undef BEBOP_READ_WIRE_KEY
  return BEBOP_RESULT_INVALID;
}

static Bebop_Result bebop_view_index_compare_key(
    Bebop_Reader* reader, Bebop_MapKeyKind kind, const void* key, bool exact, int* order
)
{
#define BEBOP_COMPARE_WIRE_KEY(name, member, read) \
  case BEBOP_MAP_KEY_##name: { \
    Bebop_ViewMapKey candidate; \
    const Bebop_Result result = bebop_reader_read_##read(reader, &candidate.member); \
    if (result != BEBOP_RESULT_OK || (exact && bebop_reader_remaining(reader) != 0)) { \
      return BEBOP_RESULT_MALFORMED; \
    } \
    *order = bebop_view_compare_map_key(BEBOP_MAP_KEY_##name, &candidate.member, key); \
    return BEBOP_RESULT_OK; \
  }
  switch (kind) {
    BEBOP_VIEW_MAP_KEYS(BEBOP_COMPARE_WIRE_KEY)
  }
#undef BEBOP_COMPARE_WIRE_KEY
  return BEBOP_RESULT_MALFORMED;
}
#undef BEBOP_VIEW_MAP_KEYS

Bebop_Result bebop_view_prepare_maps(
    Bebop_ViewIndexReader* index, Bebop_Reader* reader, Bebop_Context* context
)
{
  if (context->preparing_view_maps) {
    return BEBOP_RESULT_INVALID;
  }
  Bebop_ViewMapLookups* lookup = bebop_context_alloc(context, sizeof(*lookup));
  if (!lookup) {
    return BEBOP_RESULT_OOM;
  }
  bebop_map_init(&lookup->maps, context, BEBOP_MAP_KEY_U64);
  lookup->payload = reader->start;
  lookup->local = index->encoded.data == NULL;
  context->preparing_view_maps = lookup;
  index->map_lookups = lookup;
  reader->context = context;
  return BEBOP_RESULT_OK;
}

void bebop_view_finish_maps(Bebop_Reader* reader)
{
  reader->context->preparing_view_maps = NULL;
}

Bebop_Result bebop_view_prepare_map(
    Bebop_Reader* reader,
    uint32_t count,
    Bebop_MapKeyKind kind,
    uint32_t stride,
    Bebop_ViewMapTable** out
)
{
  *out = NULL;
  Bebop_Context* context = reader->context;
  if (!context || !context->preparing_view_maps || count == 0) {
    return BEBOP_RESULT_OK;
  }
  const size_t remaining = bebop_reader_remaining(reader);
  if (stride != 0 ? (count > remaining / stride) : (count > remaining)) {
    return BEBOP_RESULT_MALFORMED;
  }
  Bebop_ViewMapLookups* lookup = context->preparing_view_maps;
  Bebop_ViewMapTable* table = bebop_context_alloc(context, sizeof(*table));
  if (!table) {
    return BEBOP_RESULT_OOM;
  }
  table->offset = (uint64_t)(reader->current - lookup->payload);
  table->kind = kind;
  table->is_packed = false;
  table->start = reader->current;
  table->count = count;
  table->stride = stride;
  table->offsets = NULL;
  if (lookup->local && stride == 0) {
    if (count == UINT32_MAX) {
      return BEBOP_RESULT_OVERFLOW;
    }
    table->offsets = bebop_context_alloc_array(context, (size_t)count + 1, sizeof(uint32_t));
    if (!table->offsets) {
      return BEBOP_RESULT_OOM;
    }
  }
  table->entries = bebop_context_alloc_array(context, count, sizeof(*table->entries));
  bebop_map_init(&table->rows, context, kind);
  if (!table->entries || !bebop__map_reserve(&table->rows, count)
      || !bebop_map_set(&lookup->maps, &table->offset, table))
  {
    return BEBOP_RESULT_OOM;
  }
  *out = table;
  return BEBOP_RESULT_OK;
}

static size_t bebop_view_map_bucket_u32(uint32_t key, unsigned shift)
{
  return (size_t)((key * UINT64_C(0x9e3779b97f4a7c15)) >> shift);
}

Bebop_Result bebop_view_read_map_u32(
    Bebop_Reader* reader, uint32_t count, Bebop_MapKeyKind kind, uint32_t stride,
    const Bebop_ViewIndexTable* fences
)
{
  if (stride < sizeof(uint32_t) || count > bebop_reader_remaining(reader) / stride) {
    return BEBOP_RESULT_MALFORMED;
  }
  const size_t size = (size_t)count * stride;
  Bebop_Context* context = reader->context;
  const bool prepare = context && context->preparing_view_maps && count != 0;
  if ((!prepare && !fences) || count == 0) {
    bebop_reader_skip(reader, size);
    return BEBOP_RESULT_OK;
  }
  if (kind != BEBOP_MAP_KEY_U32 && kind != BEBOP_MAP_KEY_I32) {
    return BEBOP_RESULT_INVALID;
  }
  size_t capacity = 2;
  unsigned shift = 63;
  Bebop_ViewMapTable* table = NULL;
  uint64_t* slots = NULL;
  if (prepare) {
    while (count > capacity / 2) {
      if (capacity > SIZE_MAX / (2 * sizeof(uint64_t))) {
        return BEBOP_RESULT_OVERFLOW;
      }
      capacity *= 2;
      --shift;
    }
    table = bebop_context_alloc(context, sizeof(*table));
    slots = bebop_context_alloc_array(context, capacity, sizeof(*slots));
    if (!table || !slots) {
      return BEBOP_RESULT_OOM;
    }
    memset(slots, 0, capacity * sizeof(*slots));
  }

  uint32_t sign = 0;
  if (kind == BEBOP_MAP_KEY_I32) {
    sign = UINT32_C(0x80000000);
  }
  const size_t mask = capacity - 1;
  const uint8_t* entry = reader->current;
  uint32_t previous = 0;
  for (uint32_t row = 0; row < count; ++row, entry += stride) {
    const uint32_t key = bebop_view_index_word(entry);
    if (fences) {
      const uint32_t ordered = key ^ sign;
      if ((row != 0 && ordered <= previous)
          || (row % 8 == 0
              && ordered != bebop_view_index_word(fences->entries.data + (size_t)(row / 8) * 4))) {
        return BEBOP_RESULT_MALFORMED;
      }
      previous = ordered;
    }
    if (slots) {
      size_t pos = bebop_view_map_bucket_u32(key, shift);
      while (slots[pos] != 0) {
        if ((uint32_t)slots[pos] == key) {
          return BEBOP_RESULT_MALFORMED;
        }
        pos = (pos + 1) & mask;
      }
      slots[pos] = ((uint64_t)(row + 1u) << 32) | key;
    }
  }
  if (!prepare) {
    bebop_reader_skip(reader, size);
    return BEBOP_RESULT_OK;
  }
  Bebop_ViewMapLookups* lookup = context->preparing_view_maps;
  *table = (Bebop_ViewMapTable){
      .packed = {slots, mask, shift},
      .offset = (uint64_t)(reader->current - lookup->payload),
      .kind = kind,
      .is_packed = true,
      .start = reader->current,
      .count = count,
      .stride = stride,
  };
  if (!bebop_map_set(&lookup->maps, &table->offset, table)) {
    return BEBOP_RESULT_OOM;
  }
  reader->current += size;
  return BEBOP_RESULT_OK;
}

const Bebop_ViewMapTable* bebop_view_map_lookup(Bebop_ViewIndexCursor cursor, Bebop_View entries)
{
  if (!cursor.reader || !cursor.reader->map_lookups) {
    return NULL;
  }
  const uintptr_t payload = (uintptr_t)cursor.reader->payload.data;
  const uintptr_t start = (uintptr_t)entries.data;
  if (start < payload || start - payload > cursor.reader->payload.length
      || entries.length > cursor.reader->payload.length - (start - payload))
  {
    return NULL;
  }
  const uint64_t position = start - payload;
  return bebop_map_get(&cursor.reader->map_lookups->maps, &position);
}

bool bebop_view_read_prepared_map(
    Bebop_Reader* reader, Bebop_ViewIndexCursor cursor, Bebop_MapView* map
)
{
  Bebop_Reader scan = *reader;
  uint32_t count;
  if (bebop_reader_read_u32(&scan, &count) != BEBOP_RESULT_OK || count == 0) {
    return false;
  }
  const Bebop_ViewMapTable* table =
      bebop_view_map_lookup(cursor, bebop_view(scan.current, 0));
  if (!table || table->count != count || (!table->offsets && !table->stride)) {
    return false;
  }
  size_t size;
  if (table->stride) {
    if (count > SIZE_MAX / table->stride) {
      return false;
    }
    size = (size_t)count * table->stride;
  } else {
    size = table->offsets[count];
  }
  if (size > bebop_reader_remaining(&scan)) {
    return false;
  }
  map->entries = bebop_view(scan.current, size);
  map->count = count;
  map->offsets = NULL;
  map->map_lookup = table;
  map->index = cursor;
  reader->current = scan.current + size;
  return true;
}

static Bebop_Result bebop_view_read_map_entry(
    Bebop_Reader* reader, Bebop_ViewMapTable* table, Bebop_MapKeyKind kind,
    uint32_t row, Bebop_ViewMapKey* previous
)
{
  if (table && table->offsets) {
    const size_t offset = (size_t)(reader->current - table->start);
    if (offset > UINT32_MAX) {
      return BEBOP_RESULT_OVERFLOW;
    }
    table->offsets[row] = (uint32_t)offset;
  }
  Bebop_ViewMapEntry local;
  Bebop_ViewMapEntry* entry = &local;
  if (table) {
    entry = &table->entries[row];
  }
  Bebop_Result result = bebop_view_read_map_key(reader, kind, &entry->key);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  if (previous) {
    if (row != 0 && bebop_view_compare_map_key(kind, previous, &entry->key) >= 0) {
      return BEBOP_RESULT_MALFORMED;
    }
    *previous = entry->key;
  }
  if (!table) {
    return BEBOP_RESULT_OK;
  }
  entry->row = row;
  if (!bebop_map_set(&table->rows, &entry->key, &entry->row)) {
    return BEBOP_RESULT_OOM;
  }
  if (table->rows.length != (size_t)row + 1) {
    return BEBOP_RESULT_MALFORMED;
  }
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_prepare_map_key(
    Bebop_Reader* reader, Bebop_ViewMapTable* table, uint32_t row
)
{
  return bebop_view_read_map_entry(reader, table, table->kind, row, NULL);
}

Bebop_Result bebop_view_index_read_ordered_key(
    Bebop_Reader* reader, Bebop_ViewMapTable* lookup, Bebop_MapKeyKind kind,
    uint32_t row, Bebop_ViewMapKey* previous
)
{
  return bebop_view_read_map_entry(reader, lookup, kind, row, previous);
}

Bebop_Result bebop_view_finish_map(Bebop_Reader* reader, Bebop_ViewMapTable* table)
{
  if (table && table->offsets) {
    const size_t length = (size_t)(reader->current - table->start);
    if (length > UINT32_MAX) {
      return BEBOP_RESULT_OVERFLOW;
    }
    table->offsets[table->count] = (uint32_t)length;
  }
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_map_range(const Bebop_MapView* map, uint32_t row, Bebop_View* range)
{
  const Bebop_ViewMapTable* table = map->map_lookup;
  if (!table || row >= table->count) {
    return BEBOP_RESULT_MALFORMED;
  }
  if (table->stride != 0) {
    if (row >= map->entries.length / table->stride) {
      return BEBOP_RESULT_MALFORMED;
    }
    *range = bebop_view(map->entries.data + (size_t)row * table->stride, table->stride);
    return BEBOP_RESULT_OK;
  }
  if (!table->offsets) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint32_t start = table->offsets[row];
  const uint32_t end = table->offsets[(size_t)row + 1];
  if (start > end || end > map->entries.length) {
    return BEBOP_RESULT_MALFORMED;
  }
  *range = bebop_view(map->entries.data + start, end - start);
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_map_value(
    const Bebop_MapView* map,
    Bebop_MapKeyKind key_kind,
    const void* key,
    uint32_t stride,
    uint32_t* index,
    bool* found,
    Bebop_View* value,
    Bebop_ViewIndexCursor* child
)
{
  if (!map || !key || !index || !found) {
    return BEBOP_RESULT_NULL;
  }
  const Bebop_ViewIndexCursor cursor = map->index;
  if (map->count == 0) {
    *found = false;
    if (value) {
      *value = (Bebop_View) {0};
    }
    if (child) {
      *child = (Bebop_ViewIndexCursor) {0};
    }
    return BEBOP_RESULT_OK;
  }
  if (map->map_lookup) {
    const Bebop_ViewMapTable* table = map->map_lookup;
    if (table->kind != key_kind) {
      return BEBOP_RESULT_MALFORMED;
    }
    if (table->is_packed) {
      uint32_t target;
      memcpy(&target, key, sizeof(target));
      size_t pos = bebop_view_map_bucket_u32(target, table->packed.shift);
      uint64_t slot = table->packed.slots[pos];
      bool matched = false;
      uint32_t matched_index = 0;
      while (slot != 0) {
        if ((uint32_t)slot == target) {
          matched_index = (uint32_t)(slot >> 32) - 1u;
          matched = true;
          break;
        }
        pos = (pos + 1) & table->packed.mask;
        slot = table->packed.slots[pos];
      }
      if (matched) {
        *index = matched_index;
      }
      *found = matched;
      if (value) {
        *value = (Bebop_View) {0};
      }
      if (child) {
        *child = (Bebop_ViewIndexCursor) {0};
      }
      return BEBOP_RESULT_OK;
    }
    const uint32_t* row = bebop_map_get(&table->rows, key);
    if (!row) {
      *found = false;
      if (value) {
        *value = (Bebop_View) {0};
      }
      if (child) {
        *child = (Bebop_ViewIndexCursor) {0};
      }
      return BEBOP_RESULT_OK;
    }
    Bebop_View resolved_value = {0};
    Bebop_ViewIndexCursor resolved_child = {0};
    if ((value || child) && bebop_view_has_portable_index(cursor)
        && cursor.kind == BEBOP_VIEW_INDEX_MAP_ENTRIES)
    {
      Bebop_ViewIndexTable block;
      uint32_t relative;
      if (!bebop_view_index_relative(cursor.reader->payload, map->entries, &relative)
          || bebop_view_index_read_block(cursor.reader, cursor.block, &block) != BEBOP_RESULT_OK
          || block.kind != BEBOP_VIEW_INDEX_MAP_ENTRIES || *row >= map->count
          || map->count == UINT32_MAX || block.count != map->count + 1)
      {
        return BEBOP_RESULT_MALFORMED;
      }
      const uint8_t* entry = block.entries.data + (size_t)(*row) * 12;
      const uint32_t key_start = bebop_view_index_word(entry);
      const uint32_t val_start = bebop_view_index_word(entry + sizeof(uint32_t));
      const uint32_t next_start = bebop_view_index_word(entry + 12);
      if (key_start < relative || val_start < key_start || next_start < val_start
          || next_start - relative > map->entries.length)
      {
        return BEBOP_RESULT_MALFORMED;
      }
      if (value) {
        resolved_value =
            bebop_view(map->entries.data + (val_start - relative), next_start - val_start);
      }
      if (child) {
        const Bebop_Result child_result =
            bebop_view_index_child(cursor, &block, *row, 2, &resolved_child);
        if (child_result != BEBOP_RESULT_OK) {
          return child_result;
        }
      }
    }
    *index = *row;
    *found = true;
    if (value) {
      *value = resolved_value;
    }
    if (child) {
      *child = resolved_child;
    }
    return BEBOP_RESULT_OK;
  }
  if (cursor.reader && cursor.kind == BEBOP_VIEW_INDEX_FENCES) {
    uint32_t sign_bit = 0;
    if (key_kind == BEBOP_MAP_KEY_I32) {
      sign_bit = UINT32_C(0x80000000);
    } else if (key_kind != BEBOP_MAP_KEY_U32) {
      return BEBOP_RESULT_MALFORMED;
    }
    uint32_t target;
    memcpy(&target, key, sizeof(target));
    uint32_t matched_index = 0;
    bool matched = false;
    const Bebop_Result fence_result =
        bebop_view_index_search_fences(map, target, sign_bit, stride, &matched_index, &matched);
    if (fence_result != BEBOP_RESULT_OK) {
      return fence_result;
    }
    if (matched) {
      *index = matched_index;
    }
    *found = matched;
    if (value) {
      *value = (Bebop_View) {0};
    }
    if (child) {
      *child = (Bebop_ViewIndexCursor) {0};
    }
    return BEBOP_RESULT_OK;
  }
  Bebop_ViewIndexTable table;
  uint32_t relative;
  if (!cursor.reader || !bebop_view_index_relative(cursor.reader->payload, map->entries, &relative)
      || bebop_view_index_read_block(cursor.reader, cursor.block, &table) != BEBOP_RESULT_OK) {
    return BEBOP_RESULT_MALFORMED;
  }
  const bool key_bounds = table.kind == BEBOP_VIEW_INDEX_MAP_ENTRIES;
  if ((!key_bounds && table.kind != BEBOP_VIEW_INDEX_OFFSETS) || map->count == UINT32_MAX
      || table.count != map->count + 1) {
    return BEBOP_RESULT_MALFORMED;
  }
  const uint32_t width = bebop_view_index_width(table.kind);
  uint32_t low = 0;
  uint32_t high = map->count;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint8_t* row = table.entries.data + (size_t)middle * width;
    const uint32_t start = bebop_view_index_word(row);
    const uint32_t end = bebop_view_index_word(row + sizeof(uint32_t));
    if (start < relative || end < start || end - relative > map->entries.length) {
      return BEBOP_RESULT_MALFORMED;
    }
    const uint8_t* bytes = map->entries.data + (start - relative);
    const uint32_t available = end - start;
    uint32_t key_size;
    int order;
    if (key_kind == BEBOP_MAP_KEY_STRING) {
      if (available < BEBOP_WIRE_SIZE_LEN + BEBOP_WIRE_SIZE_NUL) {
        return BEBOP_RESULT_MALFORMED;
      }
      const uint32_t length = bebop_view_index_word(bytes);
      const uint32_t capacity = available - BEBOP_WIRE_SIZE_LEN - BEBOP_WIRE_SIZE_NUL;
      const uint8_t* string = bytes + BEBOP_WIRE_SIZE_LEN;
      if (length > capacity || (key_bounds && length != capacity) || string[length] != 0) {
        return BEBOP_RESULT_MALFORMED;
      }
      key_size = BEBOP_WIRE_SIZE_LEN + length + BEBOP_WIRE_SIZE_NUL;
      order = bebop_wire_compare_strings(
          bebop_string_view((const char*)string, length), *(const Bebop_String*)key
      );
    } else {
      Bebop_Reader reader = {bytes, bytes, bytes + available, NULL};
      const Bebop_Result result =
          bebop_view_index_compare_key(&reader, key_kind, key, key_bounds, &order);
      if (result != BEBOP_RESULT_OK) {
        return result;
      }
      key_size = (uint32_t)(reader.current - bytes);
    }
    if (order < 0) {
      low = middle + 1;
    } else if (order > 0) {
      high = middle;
    } else {
      Bebop_View resolved_value = {0};
      Bebop_ViewIndexCursor resolved_child = {0};
      if (key_bounds) {
        const uint32_t next_start = bebop_view_index_word(row + width);
        if (next_start < end || next_start - relative > map->entries.length) {
          return BEBOP_RESULT_MALFORMED;
        }
        if (value) {
          resolved_value = bebop_view(map->entries.data + (end - relative), next_start - end);
        }
        if (child) {
          const Bebop_Result child_result =
              bebop_view_index_child(cursor, &table, middle, 2, &resolved_child);
          if (child_result != BEBOP_RESULT_OK) {
            return child_result;
          }
        }
      } else if (value) {
        resolved_value = bebop_view(bytes + key_size, available - key_size);
      }
      if (value) {
        *value = resolved_value;
      }
      if (child) {
        *child = resolved_child;
      }
      *index = middle;
      *found = true;
      return BEBOP_RESULT_OK;
    }
  }
  *found = false;
  if (value) {
    *value = (Bebop_View) {0};
  }
  if (child) {
    *child = (Bebop_ViewIndexCursor) {0};
  }
  return BEBOP_RESULT_OK;
}

Bebop_Result bebop_view_index_map_key(
    const Bebop_MapView* map, Bebop_MapKeyKind key_kind, const void* key,
    uint32_t stride, uint32_t* index, bool* found
)
{
  return bebop_view_index_map_value(map, key_kind, key, stride, index, found, NULL, NULL);
}

size_t bebop_indexed_message_size(
    size_t payload_size, const uint8_t* sorted_tags, uint8_t field_count
)
{
  if (!bebop_message_tags_valid(sorted_tags, field_count) || payload_size > UINT32_MAX) {
    return SIZE_MAX;
  }
  const uint8_t width = payload_size <= UINT8_MAX ? 1 : payload_size <= UINT16_MAX ? 2 : 4;
  const bebop_message_directory_layout_t directory =
      bebop_message_directory_layout(sorted_tags, field_count);
  const size_t boundary_count = field_count == 0 ? 0 : (size_t)field_count - 1;
  const size_t metadata_size = 1u + directory.size + boundary_count * width;
  if (payload_size > UINT32_MAX - metadata_size
      || payload_size > SIZE_MAX - BEBOP_WIRE_SIZE_LEN - metadata_size)
  {
    return SIZE_MAX;
  }
  return BEBOP_WIRE_SIZE_LEN + payload_size + metadata_size;
}

Bebop_Result bebop_writer_end_indexed_message(
    Bebop_Writer* restrict writer,
    size_t length_position,
    size_t payload_start,
    const uint8_t* sorted_tags,
    const uint32_t* payload_offsets,
    uint8_t field_count
)
{
  if (!writer || (field_count != 0 && (!sorted_tags || !payload_offsets))) {
    return BEBOP_RESULT_NULL;
  }
  if (!bebop_message_tags_valid(sorted_tags, field_count)) {
    return BEBOP_RESULT_INVALID;
  }

  const size_t written = bebop_writer_length(writer);
  if (length_position > SIZE_MAX - BEBOP_WIRE_SIZE_LEN
      || length_position + BEBOP_WIRE_SIZE_LEN != payload_start || payload_start > written)
  {
    return BEBOP_RESULT_INVALID;
  }
  const size_t payload_size = written - payload_start;
  if (payload_size > UINT32_MAX) {
    return BEBOP_RESULT_OVERFLOW;
  }
  if (field_count == 0 && payload_size != 0) {
    return BEBOP_RESULT_INVALID;
  }
  if (field_count != 0 && payload_offsets[0] != 0) {
    return BEBOP_RESULT_INVALID;
  }
  for (uint16_t i = 0; i < field_count; i++) {
    if (payload_offsets[i] > payload_size
        || (i != 0 && payload_offsets[i] < payload_offsets[i - 1]))
    {
      return BEBOP_RESULT_INVALID;
    }
  }

  const uint8_t width = payload_size <= UINT8_MAX ? 1 : payload_size <= UINT16_MAX ? 2 : 4;
  const uint8_t width_code = width == 1 ? 0 : width == 2 ? 1 : 2;
  const bebop_message_directory_layout_t directory =
      bebop_message_directory_layout(sorted_tags, field_count);
  const size_t boundary_count = field_count == 0 ? 0 : (size_t)field_count - 1;
  const size_t metadata_size = 1u + directory.size + boundary_count * width;
  if (payload_size > UINT32_MAX - metadata_size) {
    return BEBOP_RESULT_OVERFLOW;
  }

  Bebop_Result result = bebop_writer_reserve(writer, metadata_size);
  if (result != BEBOP_RESULT_OK) {
    return result;
  }
  uint8_t* output = writer->current;
  for (uint16_t i = 1; i < field_count; i++) {
    bebop_wire_store_le(&output, payload_offsets[i], width);
  }

  switch (directory.kind) {
    case BEBOP_MESSAGE_DIRECTORY_EMPTY:
      break;
    case BEBOP_MESSAGE_DIRECTORY_TINY1:
    case BEBOP_MESSAGE_DIRECTORY_TINY2:
    case BEBOP_MESSAGE_DIRECTORY_TINY3:
      memcpy(output, sorted_tags, field_count);
      output += field_count;
      break;
    case BEBOP_MESSAGE_DIRECTORY_MASK8:
    case BEBOP_MESSAGE_DIRECTORY_MASK16:
    case BEBOP_MESSAGE_DIRECTORY_MASK32: {
      uint32_t mask = 0;
      for (uint16_t i = 0; i < field_count; i++) {
        mask |= UINT32_C(1) << (sorted_tags[i] - 1u);
      }
      bebop_wire_store_le(&output, mask, directory.size);
      break;
    }
    case BEBOP_MESSAGE_DIRECTORY_BLOCKS: {
      uint16_t next = 0;
      uint8_t rank = 0;
      for (uint8_t block = 0; block < 8; block++) {
        if ((directory.block_mask & (uint8_t)(1u << block)) == 0) {
          continue;
        }
        uint32_t mask = 0;
        const uint8_t first_tag = (uint8_t)(block * 32u + 1u);
        const uint16_t block_limit = (uint16_t)first_tag + 32u;
        while (next < field_count && sorted_tags[next] < block_limit) {
          mask |= UINT32_C(1) << (sorted_tags[next] - first_tag);
          next++;
        }
        *output++ = rank;
        bebop_wire_store_le(&output, mask, 4);
        rank = (uint8_t)(rank + bebop_wire_popcount32(mask));
      }
      *output++ = directory.block_mask;
      break;
    }
    default:
      return BEBOP_RESULT_INVALID;
  }
  *output++ = (uint8_t)((directory.kind << 2) | width_code);
  writer->current = output;
  return bebop_writer_end_length(writer, length_position, (uint32_t)(payload_size + metadata_size));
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

// Triangular offsets in groups of control bytes.
static inline size_t bebop__map_probe_offset(size_t i)
{
  return ((i * (i + 1)) / 2) * BEBOP_MAP_GROUP_SIZE;
}

static bool bebop__map_grow(Bebop_Map* m);

void* bebop_map_get(const Bebop_Map* m, const void* key)
{
  if (!m || !m->ctrl || m->length == 0) {
    return NULL;
  }

  const uint64_t h = m->hash(key);
  const int8_t h2 = H2(h);
  const size_t mask = (m->capacity - 1) & ~(size_t)(BEBOP_MAP_GROUP_SIZE - 1);
  const size_t start = (size_t)H1(h);
  const size_t max_probes = m->capacity / BEBOP_MAP_GROUP_SIZE;

  for (size_t probe = 0; probe < max_probes; probe++) {
    const size_t group_start = (start + bebop__map_probe_offset(probe)) & mask;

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
      match &= match - 1;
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
  const size_t mask = (m->capacity - 1) & ~(size_t)(BEBOP_MAP_GROUP_SIZE - 1);
  const size_t start = (size_t)H1(h);
  const size_t max_probes = m->capacity / BEBOP_MAP_GROUP_SIZE;

  size_t insert_idx = SIZE_MAX;

  for (size_t probe = 0; probe < max_probes; probe++) {
    const size_t group_start = (start + bebop__map_probe_offset(probe)) & mask;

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
      match &= match - 1;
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
  const size_t mask = (m->capacity - 1) & ~(size_t)(BEBOP_MAP_GROUP_SIZE - 1);
  const size_t start = (size_t)H1(h);
  const size_t max_probes = m->capacity / BEBOP_MAP_GROUP_SIZE;

  for (size_t probe = 0; probe < max_probes; probe++) {
    const size_t group_start = (start + bebop__map_probe_offset(probe)) & mask;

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
      match &= match - 1;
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

static bool bebop__map_resize(Bebop_Map* m, size_t new_cap)
{
  static_assert(BEBOP_MAP_GROUP_SIZE % alignof(Bebop_MapSlot) == 0);
  const size_t ctrl_size = new_cap + BEBOP_MAP_GROUP_SIZE;
  if (new_cap > (SIZE_MAX - ctrl_size) / sizeof(Bebop_MapSlot)) {
    return false;
  }
  const size_t slots_size = new_cap * sizeof(Bebop_MapSlot);
  int8_t* new_ctrl = bebop_context_alloc(m->ctx, ctrl_size + slots_size);
  if (!new_ctrl) {
    return false;
  }
  memset(new_ctrl, CTRL_EMPTY, ctrl_size);
  Bebop_MapSlot* new_slots = BEBOP_WIRE_CASTPTR(Bebop_MapSlot*, new_ctrl + ctrl_size);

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

static bool bebop__map_reserve(Bebop_Map* map, size_t count)
{
  size_t capacity = BEBOP_MAP_INITIAL_CAPACITY;
  while (count > (capacity / 8) * BEBOP_MAP_LOAD_FACTOR) {
    if (capacity > SIZE_MAX / (2 * sizeof(Bebop_MapSlot))) {
      return false;
    }
    capacity *= 2;
  }
  return bebop__map_resize(map, capacity);
}

bool bebop_wire_reserve_map(Bebop_Map* map, size_t count)
{
  if (count <= BEBOP_MAP_LOAD_FACTOR) {
    return true;
  }
  return bebop__map_reserve(map, count);
}

static bool bebop__map_grow(Bebop_Map* map)
{
  if (map->capacity == 0) {
    return bebop__map_resize(map, BEBOP_MAP_INITIAL_CAPACITY);
  }
  if (map->capacity > SIZE_MAX / (2 * sizeof(Bebop_MapSlot))) {
    return false;
  }
  return bebop__map_resize(map, map->capacity * 2);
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
  return sa->length == sb->length
      && (sa->length == 0 || memcmp(sa->data, sb->data, sa->length) == 0);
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
