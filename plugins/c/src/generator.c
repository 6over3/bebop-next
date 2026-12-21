#include <bebop.h>
#include <bebop_wire.h>
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#ifdef __GNUC__
#define GEN_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#if !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif
#else
#define GEN_PRINTF(fmt, args)
#endif

#define GEN_PATH_SIZE 512
#define GEN_STACK_DEPTH 64

typedef struct {
  char* data;
  size_t len;
  size_t cap;
} gen_sb_t;

static void sb_init(gen_sb_t* sb)
{
  sb->data = NULL;
  sb->len = 0;
  sb->cap = 0;
}

static void sb_free(gen_sb_t* sb)
{
  free(sb->data);
  sb->data = NULL;
  sb->len = 0;
  sb->cap = 0;
}

static void gen_oom(size_t bytes)
{
  fprintf(stderr, "bebopc-gen-c: out of memory (%zu bytes)\n", bytes);
  exit(1);
}

// Fail loudly instead of silently dropping types nested deeper than the
// work-stack capacity.
static bool gen_stack_ok(int top, int need)
{
  if (top + need > GEN_STACK_DEPTH) {
    fprintf(stderr, "bebopc-gen-c: schema type nesting exceeds %d levels\n", GEN_STACK_DEPTH);
    exit(1);
  }
  return true;
}

typedef struct {
  const bebop_descriptor_def_t* def;
  uint32_t next_child;
} gen_definition_frame_t;

typedef struct {
  gen_definition_frame_t frames[GEN_STACK_DEPTH];
  int depth;
} gen_definition_iterator_t;

static void gen_definition_iterator_init(
    gen_definition_iterator_t* iterator, const bebop_descriptor_def_t* root
)
{
  iterator->frames[0] = (gen_definition_frame_t) {root, 0};
  iterator->depth = 1;
}

static const bebop_descriptor_def_t* gen_definition_next(gen_definition_iterator_t* iterator)
{
  while (iterator->depth > 0) {
    gen_definition_frame_t* frame = &iterator->frames[iterator->depth - 1];
    const uint32_t count = bebop_descriptor_def_nested_count(frame->def);
    if (frame->next_child < count) {
      const bebop_descriptor_def_t* child =
          bebop_descriptor_def_nested_at(frame->def, frame->next_child++);
      if (gen_stack_ok(iterator->depth, 1)) {
        iterator->frames[iterator->depth++] = (gen_definition_frame_t) {child, 0};
      }
      continue;
    }
    --iterator->depth;
    return frame->def;
  }
  return NULL;
}

static void sb_grow(gen_sb_t* sb, size_t needed)
{
  if (needed <= sb->cap) {
    return;
  }
  size_t new_cap = sb->cap ? sb->cap * 2 : 256;
  while (new_cap < needed) {
    if (new_cap > SIZE_MAX / 2) {
      new_cap = needed;
      break;
    }
    new_cap *= 2;
  }
  char* data = realloc(sb->data, new_cap);
  if (!data) {
    gen_oom(new_cap);
  }
  sb->data = data;
  sb->cap = new_cap;
}

static void sb_putc(gen_sb_t* sb, char c)
{
  sb_grow(sb, sb->len + 2);
  sb->data[sb->len++] = c;
  sb->data[sb->len] = '\0';
}

static void sb_puts(gen_sb_t* sb, const char* s)
{
  if (!s) {
    return;
  }
  size_t len = strlen(s);
  sb_grow(sb, sb->len + len + 1);
  memcpy(sb->data + sb->len, s, len);
  sb->len += len;
  sb->data[sb->len] = '\0';
}

static void sb_puts_screaming_raw(gen_sb_t* sb, const char* s)
{
  if (!s) {
    return;
  }
  bool prev_lower = false;
  bool prev_letter = false;
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c >= 'A' && c <= 'Z') {
      if (prev_lower) {
        sb_putc(sb, '_');
      }
      sb_putc(sb, (char)c);
      prev_lower = false;
      prev_letter = true;
    } else if (c >= 'a' && c <= 'z') {
      sb_putc(sb, (char)(c - 32));
      prev_lower = true;
      prev_letter = true;
    } else if (c >= '0' && c <= '9') {
      if (prev_letter) {
        sb_putc(sb, '_');
      }
      sb_putc(sb, (char)c);
      prev_lower = false;
      prev_letter = false;
    } else {
      sb_putc(sb, (char)c);
      prev_lower = false;
      prev_letter = false;
    }
  }
}

static void sb_puts_screaming(gen_sb_t* sb, const char* s)
{
  gen_sb_t tmp;
  sb_init(&tmp);
  sb_puts_screaming_raw(&tmp, s);

  const char* p = tmp.data;
  const char* prev_word = NULL;
  size_t prev_len = 0;
  bool first_word = true;

  while (p && *p) {
    while (*p == '_') {
      p++;
    }
    if (!*p) {
      break;
    }

    const char* word_start = p;
    while (*p && *p != '_') {
      p++;
    }
    size_t word_len = (size_t)(p - word_start);

    bool is_dup = prev_word && prev_len == word_len && memcmp(prev_word, word_start, word_len) == 0;
    if (!is_dup) {
      if (!first_word) {
        sb_putc(sb, '_');
      }
      for (size_t i = 0; i < word_len; i++) {
        sb_putc(sb, word_start[i]);
      }
      prev_word = word_start;
      prev_len = word_len;
      first_word = false;
    }
  }

  sb_free(&tmp);
}

static void screaming_name(char* buf, size_t buf_size, const char* name)
{
  gen_sb_t sb;
  sb_init(&sb);
  sb_puts_screaming(&sb, name);
  size_t copy_len = sb.len < buf_size - 1 ? sb.len : buf_size - 1;
  memcpy(buf, sb.data, copy_len);
  buf[copy_len] = '\0';
  sb_free(&sb);
}

static bool str_eq_nocase(const char* a, size_t a_len, const char* b, size_t b_len)
{
  if (a_len != b_len) {
    return false;
  }
  for (size_t i = 0; i < a_len; i++) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'a' && ca <= 'z') {
      ca -= 32;
    }
    if (cb >= 'a' && cb <= 'z') {
      cb -= 32;
    }
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

static const char* find_last_word(const char* s, size_t len, size_t* word_len)
{
  if (len == 0) {
    *word_len = 0;
    return s;
  }
  size_t end = len;
  while (end > 0 && s[end - 1] == '_') {
    end--;
  }
  size_t start = end;
  while (start > 0 && s[start - 1] != '_') {
    start--;
  }
  *word_len = end - start;
  return s + start;
}

static const char* find_first_word(const char* s, size_t* word_len)
{
  while (*s == '_') {
    s++;
  }
  const char* start = s;
  while (*s && *s != '_') {
    s++;
  }
  *word_len = (size_t)(s - start);
  return start;
}

static void sb_enum_member(gen_sb_t* sb, const char* type_name, const char* member)
{
  gen_sb_t prefix;
  sb_init(&prefix);
  sb_puts_screaming(&prefix, type_name);

  gen_sb_t suffix;
  sb_init(&suffix);
  sb_puts_screaming(&suffix, member);

  size_t prefix_last_len = 0;
  const char* prefix_last = find_last_word(prefix.data, prefix.len, &prefix_last_len);

  size_t suffix_first_len = 0;
  const char* suffix_first = find_first_word(suffix.data, &suffix_first_len);

  sb_puts(sb, prefix.data);
  sb_putc(sb, '_');

  if (str_eq_nocase(prefix_last, prefix_last_len, suffix_first, suffix_first_len)
      && suffix_first_len > 0)
  {
    const char* skip = suffix_first + suffix_first_len;
    while (*skip == '_') {
      skip++;
    }
    if (*skip != '\0') {
      sb_puts(sb, skip);
    } else {
      sb_puts(sb, suffix.data);
    }
  } else {
    sb_puts(sb, suffix.data);
  }

  sb_free(&prefix);
  sb_free(&suffix);
}

static void sb_union_case(gen_sb_t* sb, const char* type_name, const char* branch)
{
  sb_puts(sb, "case ");
  sb_enum_member(sb, type_name, branch);
  sb_putc(sb, ':');
}

GEN_PRINTF(2, 3)

static void sb_printf(gen_sb_t* sb, const char* fmt, ...)
{
  va_list args, args2;
  va_start(args, fmt);
  va_copy(args2, args);
  int needed = vsnprintf(NULL, 0, fmt, args);
  va_end(args);
  if (needed > 0) {
    sb_grow(sb, sb->len + (size_t)needed + 1);
    vsnprintf(sb->data + sb->len, (size_t)needed + 1, fmt, args2);
    sb->len += (size_t)needed;
  }
  va_end(args2);
}

static void sb_indent(gen_sb_t* sb, int level)
{
  for (int i = 0; i < level; i++) {
    sb_puts(sb, "    ");
  }
}

static char* sb_steal(gen_sb_t* sb)
{
  if (!sb->data) {
    sb_grow(sb, 1);
    sb->data[0] = '\0';
  }
  char* result = sb->data;
  sb->data = NULL;
  sb->len = 0;
  sb->cap = 0;
  return result;
}

static void sb_escape_string_n(gen_sb_t* sb, const char* s, size_t length)
{
  for (size_t i = 0; i < length; ++i) {
    const unsigned char value = (unsigned char)s[i];
    switch (value) {
      case '\\':
        sb_puts(sb, "\\\\");
        break;
      case '"':
        sb_puts(sb, "\\\"");
        break;
      case '\n':
        sb_puts(sb, "\\n");
        break;
      case '\r':
        sb_puts(sb, "\\r");
        break;
      case '\t':
        sb_puts(sb, "\\t");
        break;
      default:
        if (value < 32 || value >= 127) {
          sb_printf(sb, "\\%03o", value);
        } else {
          sb_putc(sb, (char)value);
        }
        break;
    }
  }
}

static void sb_escape_string(gen_sb_t* sb, const char* s)
{
  if (s) {
    sb_escape_string_n(sb, s, strlen(s));
  }
}

typedef struct {
  char** fqns;
  uint32_t* hashes;
  size_t count;
  size_t cap;
} gen_type_set_t;

static uint32_t fnv1a(const char* s)
{
  uint32_t h = 2166136261u;
  while (*s) {
    h ^= (uint8_t)*s++;
    h *= 16777619u;
  }
  return h ? h : 1;
}

static void type_set_init(gen_type_set_t* set)
{
  set->fqns = NULL;
  set->hashes = NULL;
  set->count = 0;
  set->cap = 0;
}

static void type_set_free(gen_type_set_t* set)
{
  for (size_t i = 0; i < set->count; i++) {
    free(set->fqns[i]);
  }
  free(set->fqns);
  free(set->hashes);
  set->fqns = NULL;
  set->hashes = NULL;
  set->count = 0;
  set->cap = 0;
}

static bool type_set_has(const gen_type_set_t* set, const char* name)
{
  uint32_t h = fnv1a(name);
  for (size_t i = 0; i < set->count; i++) {
    if (set->hashes[i] == h && strcmp(set->fqns[i], name) == 0) {
      return true;
    }
  }
  return false;
}

static bool type_set_add(gen_type_set_t* set, const char* name)
{
  if (type_set_has(set, name)) {
    return false;
  }
  if (set->count == set->cap) {
    size_t new_cap = set->cap ? set->cap * 2 : 16;
    if (new_cap < set->cap || new_cap > SIZE_MAX / sizeof(char*)) {
      gen_oom(SIZE_MAX);
    }
    char** new_fqns = realloc(set->fqns, new_cap * sizeof(char*));
    if (!new_fqns) {
      gen_oom(new_cap * sizeof(char*));
    }
    set->fqns = new_fqns;
    uint32_t* new_hashes = realloc(set->hashes, new_cap * sizeof(uint32_t));
    if (!new_hashes) {
      gen_oom(new_cap * sizeof(uint32_t));
    }
    set->hashes = new_hashes;
    set->cap = new_cap;
  }
  size_t len = strlen(name);
  char* copy = malloc(len + 1);
  if (!copy) {
    gen_oom(len + 1);
  }
  memcpy(copy, name, len + 1);
  set->fqns[set->count] = copy;
  set->hashes[set->count++] = fnv1a(name);
  return true;
}

typedef enum {
  GEN_OUT_SPLIT,
  GEN_OUT_UNITY,
  GEN_OUT_SINGLE_HEADER,
} gen_output_mode_t;

typedef enum {
  GEN_EMIT_DECL,
  GEN_EMIT_IMPL,
} gen_emit_mode_t;

typedef struct {
  gen_output_mode_t output_mode;
  const char* prefix;
  bool no_reflection;
} gen_opts_t;

static gen_opts_t opts_parse(const bebop_plugin_request_t* req, const char** error)
{
  gen_opts_t opts = {
      .output_mode = GEN_OUT_SPLIT,
      .prefix = "",
      .no_reflection = false,
  };

  bebop_plugin_option_iterator_t iterator = bebop_plugin_request_host_options(req);
  const char* key;
  const char* val;
  while (bebop_plugin_option_next(&iterator, &key, &val)) {
    if (strcmp(key, "c_standard") == 0) {
      if (strcmp(val, "c23") != 0) {
        *error = "The C generator requires C23; c_standard must be c23";
      }
    } else if (strcmp(key, "output_mode") == 0) {
      if (strcmp(val, "unity") == 0) {
        opts.output_mode = GEN_OUT_UNITY;
      } else if (strcmp(val, "single_header") == 0) {
        opts.output_mode = GEN_OUT_SINGLE_HEADER;
      }
    } else if (strcmp(key, "prefix") == 0) {
      opts.prefix = val;
    } else if (strcmp(key, "no_reflection") == 0) {
      opts.no_reflection = strcmp(val, "true") == 0 || strcmp(val, "1") == 0;
    }
  }
  return opts;
}

static const char* C_KEYWORDS[] = {
    "auto",
    "break",
    "case",
    "char",
    "const",
    "continue",
    "default",
    "do",
    "double",
    "else",
    "enum",
    "extern",
    "float",
    "for",
    "goto",
    "if",
    "int",
    "long",
    "register",
    "return",
    "short",
    "signed",
    "sizeof",
    "static",
    "struct",
    "switch",
    "typedef",
    "union",
    "unsigned",
    "void",
    "volatile",
    "while",
    "inline",
    "restrict",
    "_Bool",
    "_Complex",
    "_Imaginary",
    "_Alignas",
    "_Alignof",
    "_Atomic",
    "_Generic",
    "_Noreturn",
    "_Static_assert",
    "_Thread_local",
    "alignas",
    "alignof",
    "bool",
    "constexpr",
    "false",
    "nullptr",
    "static_assert",
    "thread_local",
    "true",
    "typeof",
    "typeof_unqual",
    "_BitInt",
    "_Decimal32",
    "_Decimal64",
    "_Decimal128",
    "and",
    "and_eq",
    "asm",
    "bitand",
    "bitor",
    "catch",
    "char8_t",
    "char16_t",
    "char32_t",
    "class",
    "compl",
    "concept",
    "const_cast",
    "consteval",
    "constinit",
    "co_await",
    "co_return",
    "co_yield",
    "decltype",
    "delete",
    "dynamic_cast",
    "explicit",
    "export",
    "friend",
    "mutable",
    "namespace",
    "new",
    "noexcept",
    "not",
    "not_eq",
    "operator",
    "or",
    "or_eq",
    "private",
    "protected",
    "public",
    "reinterpret_cast",
    "requires",
    "static_cast",
    "template",
    "this",
    "throw",
    "try",
    "typeid",
    "typename",
    "using",
    "virtual",
    "wchar_t",
    "xor",
    "xor_eq",
    NULL
};

static bool is_keyword(const char* name)
{
  for (const char** kw = C_KEYWORDS; *kw; kw++) {
    if (strcmp(name, *kw) == 0) {
      return true;
    }
  }
  return false;
}

typedef struct {
  bebop_type_kind_t kind;
  const char* ctype;
  const char* wire_get;
  const char* wire_set;
  const char* size_macro;
  uint32_t size;
} type_info_t;

static const type_info_t TYPE_MAP[] = {
    {BEBOP_TYPE_BOOL,
     "bool",
     "bebop_reader_read_bool",
     "bebop_writer_write_bool",
     "BEBOP_WIRE_SIZE_BOOL",
     1},
    {BEBOP_TYPE_BYTE,
     "uint8_t",
     "bebop_reader_read_byte",
     "bebop_writer_write_byte",
     "BEBOP_WIRE_SIZE_BYTE",
     1},
    {BEBOP_TYPE_INT8,
     "int8_t",
     "bebop_reader_read_i8",
     "bebop_writer_write_i8",
     "BEBOP_WIRE_SIZE_INT8",
     1},
    {BEBOP_TYPE_INT16,
     "int16_t",
     "bebop_reader_read_i16",
     "bebop_writer_write_i16",
     "BEBOP_WIRE_SIZE_INT16",
     2},
    {BEBOP_TYPE_UINT16,
     "uint16_t",
     "bebop_reader_read_u16",
     "bebop_writer_write_u16",
     "BEBOP_WIRE_SIZE_UINT16",
     2},
    {BEBOP_TYPE_INT32,
     "int32_t",
     "bebop_reader_read_i32",
     "bebop_writer_write_i32",
     "BEBOP_WIRE_SIZE_INT32",
     4},
    {BEBOP_TYPE_UINT32,
     "uint32_t",
     "bebop_reader_read_u32",
     "bebop_writer_write_u32",
     "BEBOP_WIRE_SIZE_UINT32",
     4},
    {BEBOP_TYPE_INT64,
     "int64_t",
     "bebop_reader_read_i64",
     "bebop_writer_write_i64",
     "BEBOP_WIRE_SIZE_INT64",
     8},
    {BEBOP_TYPE_UINT64,
     "uint64_t",
     "bebop_reader_read_u64",
     "bebop_writer_write_u64",
     "BEBOP_WIRE_SIZE_UINT64",
     8},
    {BEBOP_TYPE_INT128,
     "Bebop_Int128",
     "bebop_reader_read_i128",
     "bebop_writer_write_i128",
     "BEBOP_WIRE_SIZE_INT128",
     16},
    {BEBOP_TYPE_UINT128,
     "Bebop_UInt128",
     "bebop_reader_read_u128",
     "bebop_writer_write_u128",
     "BEBOP_WIRE_SIZE_UINT128",
     16},
    {BEBOP_TYPE_FLOAT16,
     "Bebop_Float16",
     "bebop_reader_read_f16",
     "bebop_writer_write_f16",
     "BEBOP_WIRE_SIZE_FLOAT16",
     2},
    {BEBOP_TYPE_FLOAT32,
     "float",
     "bebop_reader_read_f32",
     "bebop_writer_write_f32",
     "BEBOP_WIRE_SIZE_FLOAT32",
     4},
    {BEBOP_TYPE_FLOAT64,
     "double",
     "bebop_reader_read_f64",
     "bebop_writer_write_f64",
     "BEBOP_WIRE_SIZE_FLOAT64",
     8},
    {BEBOP_TYPE_BFLOAT16,
     "Bebop_BFloat16",
     "bebop_reader_read_bf16",
     "bebop_writer_write_bf16",
     "BEBOP_WIRE_SIZE_BFLOAT16",
     2},
    {BEBOP_TYPE_STRING,
     "Bebop_String",
     "bebop_reader_read_string",
     "bebop_writer_write_string",
     NULL,
     0},
    {BEBOP_TYPE_UUID,
     "Bebop_UUID",
     "bebop_reader_read_uuid",
     "bebop_writer_write_uuid",
     "BEBOP_WIRE_SIZE_UUID",
     16},
    {BEBOP_TYPE_TIMESTAMP,
     "Bebop_Timestamp",
     "bebop_reader_read_timestamp",
     "bebop_writer_write_timestamp",
     "BEBOP_WIRE_SIZE_TIMESTAMP",
     BEBOP_WIRE_SIZE_TIMESTAMP},
    {BEBOP_TYPE_DURATION,
     "Bebop_Duration",
     "bebop_reader_read_duration",
     "bebop_writer_write_duration",
     "BEBOP_WIRE_SIZE_DURATION",
     12},
    {0, NULL, NULL, NULL, NULL, 0}
};

static const type_info_t* type_info(bebop_type_kind_t kind)
{
  for (const type_info_t* t = TYPE_MAP; t->ctype; t++) {
    if (t->kind == kind) {
      return t;
    }
  }
  return NULL;
}

static bool is_primitive(bebop_type_kind_t kind)
{
  const type_info_t* t = type_info(kind);
  return t && t->size > 0;
}

static uint32_t estimate_elem_size(const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  const type_info_t* ti = type_info(kind);
  if (ti && ti->size > 0) {
    return ti->size;
  }
  if (kind == BEBOP_TYPE_STRING) {
    return 16;
  }
  if (kind == BEBOP_TYPE_DEFINED) {
    return 32;
  }
  if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_MAP) {
    return 24;
  }
  if (kind == BEBOP_TYPE_FIXED_ARRAY) {
    uint32_t inner_size = estimate_elem_size(bebop_descriptor_type_element(type));
    return inner_size * bebop_descriptor_type_fixed_size(type);
  }
  return 16;
}

static uint32_t calc_prefetch_dist(const bebop_descriptor_type_t* elem)
{
  uint32_t elem_size = estimate_elem_size(elem);
  uint32_t dist = 128 / (elem_size > 0 ? elem_size : 1);
  return dist < 1 ? 1 : (dist > 16 ? 16 : dist);
}

static uint32_t type_alignment(const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  switch (kind) {
    case BEBOP_TYPE_INT64:
    case BEBOP_TYPE_UINT64:
    case BEBOP_TYPE_FLOAT64:
    case BEBOP_TYPE_STRING:
    case BEBOP_TYPE_ARRAY:
    case BEBOP_TYPE_MAP:
    case BEBOP_TYPE_DEFINED:
      return 8;
    case BEBOP_TYPE_INT32:
    case BEBOP_TYPE_UINT32:
    case BEBOP_TYPE_FLOAT32:
      return 4;
    case BEBOP_TYPE_INT16:
    case BEBOP_TYPE_UINT16:
    case BEBOP_TYPE_FLOAT16:
    case BEBOP_TYPE_BFLOAT16:
      return 2;
    case BEBOP_TYPE_INT128:
    case BEBOP_TYPE_UINT128:
    case BEBOP_TYPE_UUID:
    case BEBOP_TYPE_TIMESTAMP:
    case BEBOP_TYPE_DURATION:
      return 8;
    case BEBOP_TYPE_FIXED_ARRAY:
      return type_alignment(bebop_descriptor_type_element(type));
    default:
      return 1;
  }
}

static uint32_t type_c_size(const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  const type_info_t* ti = type_info(kind);
  if (ti && ti->size > 0) {
    return ti->size;
  }
  if (kind == BEBOP_TYPE_STRING) {
    return sizeof(void*) + sizeof(size_t);
  }
  if (kind == BEBOP_TYPE_ARRAY) {
    return sizeof(void*) + 2 * sizeof(size_t);
  }
  if (kind == BEBOP_TYPE_MAP) {
    return 6 * sizeof(void*);
  }
  if (kind == BEBOP_TYPE_DEFINED) {
    return sizeof(void*);
  }
  if (kind == BEBOP_TYPE_FIXED_ARRAY) {
    return type_c_size(bebop_descriptor_type_element(type))
        * bebop_descriptor_type_fixed_size(type);
  }
  return sizeof(void*);
}

static const char* bulk_set(bebop_type_kind_t kind)
{
  switch (kind) {
    case BEBOP_TYPE_BOOL:
      return "bebop_writer_write_bool_array";
    case BEBOP_TYPE_INT8:
      return "bebop_writer_write_i8_array";
    case BEBOP_TYPE_BYTE:
      return "bebop_writer_write_u8_array";
    case BEBOP_TYPE_INT16:
      return "bebop_writer_write_i16_array";
    case BEBOP_TYPE_UINT16:
      return "bebop_writer_write_u16_array";
    case BEBOP_TYPE_INT32:
      return "bebop_writer_write_i32_array";
    case BEBOP_TYPE_UINT32:
      return "bebop_writer_write_u32_array";
    case BEBOP_TYPE_INT64:
      return "bebop_writer_write_i64_array";
    case BEBOP_TYPE_UINT64:
      return "bebop_writer_write_u64_array";
    case BEBOP_TYPE_INT128:
      return "bebop_writer_write_i128_array";
    case BEBOP_TYPE_UINT128:
      return "bebop_writer_write_u128_array";
    case BEBOP_TYPE_FLOAT16:
      return "bebop_writer_write_f16_array";
    case BEBOP_TYPE_FLOAT32:
      return "bebop_writer_write_f32_array";
    case BEBOP_TYPE_FLOAT64:
      return "bebop_writer_write_f64_array";
    case BEBOP_TYPE_BFLOAT16:
      return "bebop_writer_write_bf16_array";
    case BEBOP_TYPE_UUID:
      return "bebop_writer_write_uuid_array";
    case BEBOP_TYPE_TIMESTAMP:
      return "bebop_writer_write_timestamp_array";
    case BEBOP_TYPE_DURATION:
      return "bebop_writer_write_duration_array";
    default:
      return NULL;
  }
}

static const char* bulk_set_fixed(bebop_type_kind_t kind)
{
  switch (kind) {
    case BEBOP_TYPE_BOOL:
      return "bebop_writer_write_fixed_bool_array";
    case BEBOP_TYPE_INT8:
      return "bebop_writer_write_fixed_i8_array";
    case BEBOP_TYPE_BYTE:
      return "bebop_writer_write_fixed_u8_array";
    case BEBOP_TYPE_INT16:
      return "bebop_writer_write_fixed_i16_array";
    case BEBOP_TYPE_UINT16:
      return "bebop_writer_write_fixed_u16_array";
    case BEBOP_TYPE_INT32:
      return "bebop_writer_write_fixed_i32_array";
    case BEBOP_TYPE_UINT32:
      return "bebop_writer_write_fixed_u32_array";
    case BEBOP_TYPE_INT64:
      return "bebop_writer_write_fixed_i64_array";
    case BEBOP_TYPE_UINT64:
      return "bebop_writer_write_fixed_u64_array";
    case BEBOP_TYPE_INT128:
      return "bebop_writer_write_fixed_i128_array";
    case BEBOP_TYPE_UINT128:
      return "bebop_writer_write_fixed_u128_array";
    case BEBOP_TYPE_FLOAT16:
      return "bebop_writer_write_fixed_f16_array";
    case BEBOP_TYPE_FLOAT32:
      return "bebop_writer_write_fixed_f32_array";
    case BEBOP_TYPE_FLOAT64:
      return "bebop_writer_write_fixed_f64_array";
    case BEBOP_TYPE_BFLOAT16:
      return "bebop_writer_write_fixed_bf16_array";
    case BEBOP_TYPE_UUID:
      return "bebop_writer_write_fixed_uuid_array";
    case BEBOP_TYPE_TIMESTAMP:
      return "bebop_writer_write_fixed_timestamp_array";
    case BEBOP_TYPE_DURATION:
      return "bebop_writer_write_fixed_duration_array";
    default:
      return NULL;
  }
}

static const char* bulk_get_fixed(bebop_type_kind_t kind)
{
  switch (kind) {
    case BEBOP_TYPE_BOOL:
      return "bebop_reader_read_fixed_bool_array";
    case BEBOP_TYPE_INT8:
      return "bebop_reader_read_fixed_i8_array";
    case BEBOP_TYPE_BYTE:
      return "bebop_reader_read_fixed_u8_array";
    case BEBOP_TYPE_INT16:
      return "bebop_reader_read_fixed_i16_array";
    case BEBOP_TYPE_UINT16:
      return "bebop_reader_read_fixed_u16_array";
    case BEBOP_TYPE_INT32:
      return "bebop_reader_read_fixed_i32_array";
    case BEBOP_TYPE_UINT32:
      return "bebop_reader_read_fixed_u32_array";
    case BEBOP_TYPE_INT64:
      return "bebop_reader_read_fixed_i64_array";
    case BEBOP_TYPE_UINT64:
      return "bebop_reader_read_fixed_u64_array";
    case BEBOP_TYPE_INT128:
      return "bebop_reader_read_fixed_i128_array";
    case BEBOP_TYPE_UINT128:
      return "bebop_reader_read_fixed_u128_array";
    case BEBOP_TYPE_FLOAT16:
      return "bebop_reader_read_fixed_f16_array";
    case BEBOP_TYPE_FLOAT32:
      return "bebop_reader_read_fixed_f32_array";
    case BEBOP_TYPE_FLOAT64:
      return "bebop_reader_read_fixed_f64_array";
    case BEBOP_TYPE_BFLOAT16:
      return "bebop_reader_read_fixed_bf16_array";
    case BEBOP_TYPE_UUID:
      return "bebop_reader_read_fixed_uuid_array";
    case BEBOP_TYPE_TIMESTAMP:
      return "bebop_reader_read_fixed_timestamp_array";
    case BEBOP_TYPE_DURATION:
      return "bebop_reader_read_fixed_duration_array";
    default:
      return NULL;
  }
}

typedef enum {
  GEN_VIEW_UNVISITED,
  GEN_VIEW_VISITING,
  GEN_VIEW_ACYCLIC,
  GEN_VIEW_GUARDED,
} gen_view_guard_state_t;

typedef struct {
  const bebop_descriptor_def_t* definition;
  gen_view_guard_state_t state;
  unsigned max_depth;
} gen_view_guard_t;

typedef struct {
  gen_sb_t out;
  gen_opts_t opts;
  gen_type_set_t array_types;
  const bebop_descriptor_type_t** fixed_arrays;
  size_t fixed_array_count;
  size_t fixed_array_capacity;
  gen_view_guard_t* view_guards;
  size_t view_guard_count;
  size_t view_guard_capacity;
  const bebop_plugin_request_t* req;
  const bebop_descriptor_schema_t* schema;
  int indent;
  int loop_depth;
  const char* encode_fail_label;
  uint32_t encode_label_id;
  bool is_mutable;
  bool in_view_depth;
  bool in_view_read;
  bool in_view_check;
  bool suppress_deprecation;
  gen_emit_mode_t emit_mode;
  const char* error;
} gen_ctx_t;

static void ctx_init(gen_ctx_t* ctx, const bebop_plugin_request_t* req)
{
  sb_init(&ctx->out);
  ctx->error = NULL;
  ctx->opts = opts_parse(req, &ctx->error);
  type_set_init(&ctx->array_types);
  ctx->fixed_arrays = NULL;
  ctx->fixed_array_count = 0;
  ctx->fixed_array_capacity = 0;
  ctx->view_guards = NULL;
  ctx->view_guard_count = 0;
  ctx->view_guard_capacity = 0;
  ctx->req = req;
  ctx->schema = NULL;
  ctx->indent = 0;
  ctx->loop_depth = 0;
  ctx->encode_fail_label = NULL;
  ctx->encode_label_id = 0;
  ctx->is_mutable = false;
  ctx->in_view_depth = false;
  ctx->in_view_read = false;
  ctx->in_view_check = false;
  ctx->suppress_deprecation = false;
  ctx->emit_mode = GEN_EMIT_IMPL;
}

static void ctx_free(gen_ctx_t* ctx)
{
  sb_free(&ctx->out);
  type_set_free(&ctx->array_types);
  free(ctx->fixed_arrays);
  free(ctx->view_guards);
}

GEN_PRINTF(2, 3)

static void emit(gen_ctx_t* ctx, const char* fmt, ...)
{
  sb_indent(&ctx->out, ctx->indent);
  va_list args, args2;
  va_start(args, fmt);
  va_copy(args2, args);
  int needed = vsnprintf(NULL, 0, fmt, args);
  va_end(args);
  if (needed > 0) {
    sb_grow(&ctx->out, ctx->out.len + (size_t)needed + 1);
    vsnprintf(ctx->out.data + ctx->out.len, (size_t)needed + 1, fmt, args2);
    ctx->out.len += (size_t)needed;
  }
  va_end(args2);
  sb_putc(&ctx->out, '\n');
}

static void emit_nl(gen_ctx_t* ctx)
{
  sb_putc(&ctx->out, '\n');
}

static void emit_doc(gen_ctx_t* ctx, const char* doc)
{
  if (!doc || !doc[0]) {
    return;
  }
  sb_indent(&ctx->out, ctx->indent);
  sb_puts(&ctx->out, "/** ");
  for (const char* p = doc; *p; p++) {
    if (p[0] == '*' && p[1] == '/') {
      sb_puts(&ctx->out, "* /");
      p++;
    } else {
      sb_putc(&ctx->out, *p);
    }
  }
  sb_puts(&ctx->out, " */\n");
}

static bool emit_fn_start_ex(
    gen_ctx_t* ctx, const char* attr, const char* ret, const char* name, const char* params
)
{
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    if (attr && attr[0]) {
      emit(ctx, "%s %s %s(%s);", attr, ret, name, params);
    } else {
      emit(ctx, "%s %s(%s);", ret, name, params);
    }
    return false;
  }
  if (attr && attr[0]) {
    emit(ctx, "%s %s %s(%s) {", attr, ret, name, params);
  } else {
    emit(ctx, "%s %s(%s) {", ret, name, params);
  }
  return true;
}

static void name_from_fqn(gen_sb_t* out, const char* prefix, const char* fqn)
{
  bool cap_next = true;
  if (prefix && prefix[0]) {
    for (const char* p = prefix; *p; p++) {
      char c = *p;
      if (cap_next && c >= 'a' && c <= 'z') {
        c -= 32;
      }
      cap_next = (c == '_');
      sb_putc(out, c);
    }
  }
  for (const char* p = fqn; *p; p++) {
    if (*p == '.') {
      sb_putc(out, '_');
      cap_next = true;
    } else {
      char c = *p;
      if (cap_next && c >= 'a' && c <= 'z') {
        c -= 32;
      }
      cap_next = false;
      sb_putc(out, c);
    }
  }
}

static const char* type_name(gen_ctx_t* ctx, const char* fqn)
{
  static char bufs[4][GEN_PATH_SIZE];
  static int idx = 0;
  char* buf = bufs[idx++ & 3];
  char* p = buf;
  const char* prefix = ctx->opts.prefix;
  bool cap_next = true;
  if (prefix && prefix[0]) {
    while (*prefix && p < buf + GEN_PATH_SIZE - 1) {
      char c = *prefix++;
      if (cap_next && c >= 'a' && c <= 'z') {
        c -= 32;
      }
      cap_next = (c == '_');
      *p++ = c;
    }
  }
  while (*fqn && p < buf + GEN_PATH_SIZE - 1) {
    if (*fqn == '.') {
      *p++ = '_';
      cap_next = true;
    } else {
      char c = *fqn;
      if (cap_next && c >= 'a' && c <= 'z') {
        c -= 32;
      }
      cap_next = false;
      *p++ = c;
    }
    fqn++;
  }
  if (*fqn || (prefix && *prefix)) {
    // Truncated names collide into the same C identifier and miscompile.
    fprintf(stderr, "bebopc-gen-c: type name too long: %s\n", fqn);
    exit(1);
  }
  *p = '\0';
  return buf;
}

static void sb_puts_screaming_ident(gen_sb_t* out, const char* s)
{
  for (const char* p = s; *p; p++) {
    char c = *p;
    if (c >= 'a' && c <= 'z') {
      sb_putc(out, c - 32);
    } else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
      sb_putc(out, c);
    } else {
      sb_putc(out, '_');
    }
  }
}

static void include_guard(gen_sb_t* out, const char* package, const char* path)
{
  if (!path && !package) {
    sb_puts(out, "BEBOP_GENERATED_H_");
    return;
  }
  if (package && *package) {
    sb_puts_screaming_ident(out, package);
    sb_putc(out, '_');
  }
  if (path) {
    const char* filename = path;
    for (const char* p = path; *p; p++) {
      if (*p == '/' || *p == '\\') {
        filename = p + 1;
      }
    }
    sb_puts_screaming_ident(out, filename);
  }
  sb_puts(out, "_H_");
}

static const char* safe_field_name(const char* name)
{
  static char buf[GEN_PATH_SIZE];
  if (is_keyword(name)) {
    snprintf(buf, sizeof(buf), "%s_", name);
    return buf;
  }
  return name;
}

static const bebop_descriptor_def_t* find_def_in(const bebop_descriptor_def_t* def, const char* fqn)
{
  const char* def_fqn = bebop_descriptor_def_fqn(def);
  if (def_fqn && strcmp(def_fqn, fqn) == 0) {
    return def;
  }
  uint32_t nested = bebop_descriptor_def_nested_count(def);
  for (uint32_t i = 0; i < nested; i++) {
    const bebop_descriptor_def_t* found = find_def_in(bebop_descriptor_def_nested_at(def, i), fqn);
    if (found) {
      return found;
    }
  }
  return NULL;
}

static const bebop_descriptor_def_t* find_def(gen_ctx_t* ctx, const char* fqn)
{
  if (!ctx->req || !fqn) {
    return NULL;
  }
  uint32_t schema_count = bebop_plugin_request_schema_count(ctx->req);
  for (uint32_t s = 0; s < schema_count; s++) {
    const bebop_descriptor_schema_t* schema = bebop_plugin_request_schema_at(ctx->req, s);
    uint32_t n = bebop_descriptor_schema_def_count(schema);
    for (uint32_t i = 0; i < n; i++) {
      const bebop_descriptor_def_t* found =
          find_def_in(bebop_descriptor_schema_def_at(schema, i), fqn);
      if (found) {
        return found;
      }
    }
  }
  return NULL;
}

static bool type_is_enum(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  if (bebop_descriptor_type_kind(type) != BEBOP_TYPE_DEFINED) {
    return false;
  }
  const bebop_descriptor_def_t* def = find_def(ctx, bebop_descriptor_type_fqn(type));
  return def && bebop_descriptor_def_kind(def) == BEBOP_DEF_ENUM;
}

static bool type_is_message_or_union(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  if (bebop_descriptor_type_kind(type) != BEBOP_TYPE_DEFINED) {
    return false;
  }
  const bebop_descriptor_def_t* def = find_def(ctx, bebop_descriptor_type_fqn(type));
  if (!def) {
    return false;
  }
  bebop_def_kind_t k = bebop_descriptor_def_kind(def);
  return k == BEBOP_DEF_MESSAGE || k == BEBOP_DEF_UNION;
}

static bebop_type_kind_t enum_base_type(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  const bebop_descriptor_def_t* def = find_def(ctx, bebop_descriptor_type_fqn(type));
  if (!def) {
    return BEBOP_TYPE_UINT32;
  }
  return bebop_descriptor_def_base_type(def);
}

static uint32_t view_fixed_wire_size(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  const type_info_t* info = type_info(kind);
  if (info && info->size != 0) {
    return info->size;
  }
  if (kind == BEBOP_TYPE_DEFINED) {
    if (type_is_enum(ctx, type)) {
      const type_info_t* base = type_info(enum_base_type(ctx, type));
      return base ? base->size : 0;
    }
    const bebop_descriptor_def_t* def = find_def(ctx, bebop_descriptor_type_fqn(type));
    return def && bebop_descriptor_def_kind(def) == BEBOP_DEF_STRUCT
        ? bebop_descriptor_def_fixed_size(def)
        : 0;
  }
  if (kind == BEBOP_TYPE_FIXED_ARRAY) {
    const uint32_t element_size = view_fixed_wire_size(ctx, bebop_descriptor_type_element(type));
    const uint32_t count = bebop_descriptor_type_fixed_size(type);
    return element_size != 0 && count <= UINT32_MAX / element_size ? element_size * count : 0;
  }
  return 0;
}

static bool type_has_zero_wire_size(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (kind == BEBOP_TYPE_FIXED_ARRAY) {
    return type_has_zero_wire_size(ctx, bebop_descriptor_type_element(type));
  }
  if (kind != BEBOP_TYPE_DEFINED) {
    return false;
  }
  const bebop_descriptor_def_t* def = find_def(ctx, bebop_descriptor_type_fqn(type));
  if (!def || bebop_descriptor_def_kind(def) != BEBOP_DEF_STRUCT) {
    return false;
  }
  const uint32_t count = bebop_descriptor_def_field_count(def);
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_field_t* field = bebop_descriptor_def_field_at(def, i);
    if (!type_has_zero_wire_size(ctx, bebop_descriptor_field_type(field))) {
      return false;
    }
  }
  return true;
}

static void emit_ctype(gen_ctx_t* ctx, const bebop_descriptor_type_t* type);

static void short_name(gen_sb_t* out, gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t k = bebop_descriptor_type_kind(type);
  if (k == BEBOP_TYPE_DEFINED) {
    const char* fqn = bebop_descriptor_type_fqn(type);
    for (const char* p = fqn; *p; p++) {
      sb_putc(out, *p == '.' ? '_' : (char)tolower((unsigned char)*p));
    }
  } else if (k == BEBOP_TYPE_ARRAY) {
    short_name(out, ctx, bebop_descriptor_type_element(type));
    sb_puts(out, "_arr");
  } else if (k == BEBOP_TYPE_FIXED_ARRAY) {
    short_name(out, ctx, bebop_descriptor_type_element(type));
    sb_printf(out, "_fa%u", bebop_descriptor_type_fixed_size(type));
  } else if (k == BEBOP_TYPE_MAP) {
    short_name(out, ctx, bebop_descriptor_type_key(type));
    sb_putc(out, '_');
    short_name(out, ctx, bebop_descriptor_type_value(type));
    sb_puts(out, "_map");
  } else {
    const char* names[] = {
        [BEBOP_TYPE_STRING] = "str",    [BEBOP_TYPE_INT8] = "i8",
        [BEBOP_TYPE_BYTE] = "u8",       [BEBOP_TYPE_INT16] = "i16",
        [BEBOP_TYPE_UINT16] = "u16",    [BEBOP_TYPE_INT32] = "i32",
        [BEBOP_TYPE_UINT32] = "u32",    [BEBOP_TYPE_INT64] = "i64",
        [BEBOP_TYPE_UINT64] = "u64",    [BEBOP_TYPE_INT128] = "i128",
        [BEBOP_TYPE_UINT128] = "u128",  [BEBOP_TYPE_FLOAT16] = "f16",
        [BEBOP_TYPE_FLOAT32] = "f32",   [BEBOP_TYPE_FLOAT64] = "f64",
        [BEBOP_TYPE_BFLOAT16] = "bf16", [BEBOP_TYPE_BOOL] = "bool",
        [BEBOP_TYPE_UUID] = "uuid",     [BEBOP_TYPE_TIMESTAMP] = "ts",
        [BEBOP_TYPE_DURATION] = "dur",
    };
    if ((size_t)k < sizeof(names) / sizeof(names[0]) && names[k]) {
      sb_puts(out, names[k]);
    } else {
      sb_puts(out, "x");
    }
  }
}

static void array_typedef_name(gen_sb_t* out, gen_ctx_t* ctx, const bebop_descriptor_type_t* elem)
{
  bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
  if (ek == BEBOP_TYPE_FIXED_ARRAY || ek == BEBOP_TYPE_MAP) {
    sb_puts(out, "Bebop_");
    if (ctx->opts.prefix) {
      sb_puts(out, ctx->opts.prefix);
    }
    gen_sb_t sn;
    sb_init(&sn);
    short_name(&sn, ctx, elem);
    bool cap_next = true;
    for (const char* p = sn.data; *p; p++) {
      if (*p == '_') {
        cap_next = true;
      } else if (cap_next) {
        sb_putc(out, (char)toupper((unsigned char)*p));
        cap_next = false;
      } else {
        sb_putc(out, *p);
      }
    }
    sb_free(&sn);
  } else {
    size_t old_len = ctx->out.len;
    emit_ctype(ctx, elem);
    size_t type_len = ctx->out.len - old_len;
    sb_grow(out, type_len + 1);
    memcpy(out->data + out->len, ctx->out.data + old_len, type_len);
    out->len += type_len;
    out->data[out->len] = '\0';
    ctx->out.len = old_len;
    ctx->out.data[old_len] = '\0';
  }
}

static const char* map_key(bebop_type_kind_t k)
{
  switch (k) {
    case BEBOP_TYPE_BOOL:
      return "BEBOP_MAP_KEY_BOOL";
    case BEBOP_TYPE_BYTE:
      return "BEBOP_MAP_KEY_U8";
    case BEBOP_TYPE_INT8:
      return "BEBOP_MAP_KEY_I8";
    case BEBOP_TYPE_INT16:
      return "BEBOP_MAP_KEY_I16";
    case BEBOP_TYPE_UINT16:
      return "BEBOP_MAP_KEY_U16";
    case BEBOP_TYPE_INT32:
      return "BEBOP_MAP_KEY_I32";
    case BEBOP_TYPE_UINT32:
      return "BEBOP_MAP_KEY_U32";
    case BEBOP_TYPE_INT64:
      return "BEBOP_MAP_KEY_I64";
    case BEBOP_TYPE_UINT64:
      return "BEBOP_MAP_KEY_U64";
    case BEBOP_TYPE_INT128:
      return "BEBOP_MAP_KEY_I128";
    case BEBOP_TYPE_UINT128:
      return "BEBOP_MAP_KEY_U128";
    case BEBOP_TYPE_STRING:
      return "BEBOP_MAP_KEY_STRING";
    case BEBOP_TYPE_UUID:
      return "BEBOP_MAP_KEY_UUID";
    default:
      return NULL;
  }
}

static void emit_array_type(gen_ctx_t* ctx, const bebop_descriptor_type_t* elem)
{
  bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
  // Unified array types - always use _Array (ArrayView is now an alias)
  const char* suffix = "_Array";

  const char* prim_names[] = {
      [BEBOP_TYPE_INT8] = "Bebop_I8",
      [BEBOP_TYPE_BYTE] = "Bebop_U8",
      [BEBOP_TYPE_INT16] = "Bebop_I16",
      [BEBOP_TYPE_UINT16] = "Bebop_U16",
      [BEBOP_TYPE_INT32] = "Bebop_I32",
      [BEBOP_TYPE_UINT32] = "Bebop_U32",
      [BEBOP_TYPE_INT64] = "Bebop_I64",
      [BEBOP_TYPE_UINT64] = "Bebop_U64",
      [BEBOP_TYPE_INT128] = "Bebop_I128",
      [BEBOP_TYPE_UINT128] = "Bebop_U128",
      [BEBOP_TYPE_FLOAT16] = "Bebop_F16",
      [BEBOP_TYPE_FLOAT32] = "Bebop_F32",
      [BEBOP_TYPE_FLOAT64] = "Bebop_F64",
      [BEBOP_TYPE_BFLOAT16] = "Bebop_BF16",
      [BEBOP_TYPE_BOOL] = "Bebop_Bool",
      [BEBOP_TYPE_UUID] = "Bebop_UUID",
      [BEBOP_TYPE_TIMESTAMP] = "Bebop_Timestamp",
      [BEBOP_TYPE_DURATION] = "Bebop_Duration",
  };

  if ((size_t)ek < sizeof(prim_names) / sizeof(prim_names[0]) && prim_names[ek]) {
    sb_printf(&ctx->out, "%s%s", prim_names[ek], suffix);
    return;
  }
  if (ek == BEBOP_TYPE_STRING) {
    sb_puts(&ctx->out, "Bebop_String_Array");
    return;
  }
  if (ek == BEBOP_TYPE_FIXED_ARRAY || ek == BEBOP_TYPE_MAP) {
    gen_sb_t name;
    sb_init(&name);
    array_typedef_name(&name, ctx, elem);
    sb_puts(&ctx->out, name.data);
    sb_free(&name);
    sb_puts(&ctx->out, suffix);
    return;
  }
  emit_ctype(ctx, elem);
  sb_puts(&ctx->out, suffix);
}

static void emit_map_type(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* key, const bebop_descriptor_type_t* val
)
{
  (void)key;
  (void)val;
  sb_puts(&ctx->out, "Bebop_Map");
}

static void emit_ctype(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  switch (kind) {
    case BEBOP_TYPE_ARRAY:
      emit_array_type(ctx, bebop_descriptor_type_element(type));
      break;
    case BEBOP_TYPE_FIXED_ARRAY:
      emit_ctype(ctx, bebop_descriptor_type_element(type));
      break;
    case BEBOP_TYPE_MAP:
      emit_map_type(ctx, bebop_descriptor_type_key(type), bebop_descriptor_type_value(type));
      break;
    case BEBOP_TYPE_DEFINED:
      name_from_fqn(&ctx->out, ctx->opts.prefix, bebop_descriptor_type_fqn(type));
      break;
    default: {
      const type_info_t* t = type_info(kind);
      if (t) {
        sb_puts(&ctx->out, t->ctype);
      }
      break;
    }
  }
}

static void get_ctype_str(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, char* buf, size_t buf_size
)
{
  size_t old_len = ctx->out.len;
  emit_ctype(ctx, type);
  size_t type_len = ctx->out.len - old_len;
  if (type_len >= buf_size) {
    type_len = buf_size - 1;
  }
  memcpy(buf, ctx->out.data + old_len, type_len);
  buf[type_len] = '\0';
  ctx->out.len = old_len;
  if (ctx->out.data) {
    ctx->out.data[old_len] = '\0';
  }
}

static void emit_fixed_array_forward(gen_ctx_t* ctx, const bebop_descriptor_type_t* type);

static void emit_map_forward(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  const bebop_descriptor_type_t* value = bebop_descriptor_type_value(type);
  if (bebop_descriptor_type_kind(value) == BEBOP_TYPE_FIXED_ARRAY) {
    emit_fixed_array_forward(ctx, value);
  }
}

static const bebop_descriptor_type_t* fixed_array_leaf(const bebop_descriptor_type_t* type)
{
  while (bebop_descriptor_type_kind(type) == BEBOP_TYPE_FIXED_ARRAY) {
    type = bebop_descriptor_type_element(type);
  }
  return type;
}

static bool fixed_array_record(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  if (bebop_descriptor_type_kind(type) != BEBOP_TYPE_FIXED_ARRAY) {
    return false;
  }
  const bebop_descriptor_type_t* leaf = fixed_array_leaf(type);
  return bebop_descriptor_type_kind(leaf) == BEBOP_TYPE_DEFINED && !type_is_enum(ctx, leaf);
}

static bool fixed_array_recursive(
    gen_ctx_t* ctx, const bebop_descriptor_def_t* owner, const bebop_descriptor_type_t* type
)
{
  if (!fixed_array_record(ctx, type)) {
    return false;
  }
  const char* leaf_fqn = bebop_descriptor_type_fqn(fixed_array_leaf(type));
  const char* owner_fqn = bebop_descriptor_def_fqn(owner);
  if (strcmp(leaf_fqn, owner_fqn) == 0) {
    return true;
  }
  const bebop_descriptor_def_t* leaf = find_def(ctx, leaf_fqn);
  if (bebop_descriptor_def_kind(leaf) != BEBOP_DEF_UNION) {
    return false;
  }
  const uint32_t count = bebop_descriptor_def_branch_count(leaf);
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_branch_t* branch = bebop_descriptor_def_branch_at(leaf, i);
    const char* target = bebop_descriptor_branch_type_ref_fqn(branch);
    if (!target) {
      target = bebop_descriptor_branch_inline_fqn(branch);
    }
    if (target && strcmp(target, owner_fqn) == 0) {
      return true;
    }
  }
  return false;
}

static void fixed_array_name(gen_ctx_t* ctx, const bebop_descriptor_type_t* type, gen_sb_t* name)
{
  sb_puts(name, "Bebop_");
  if (ctx->opts.prefix) {
    sb_puts(name, ctx->opts.prefix);
  }
  sb_puts(name, "Fixed_");
  short_name(name, ctx, type);
}

static void emit_fixed_array_forward(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  gen_sb_t name;
  sb_init(&name);
  fixed_array_name(ctx, type, &name);
  for (size_t i = 0; i < ctx->fixed_array_count; ++i) {
    gen_sb_t existing;
    sb_init(&existing);
    fixed_array_name(ctx, ctx->fixed_arrays[i], &existing);
    const bool duplicate = strcmp(name.data, existing.data) == 0;
    sb_free(&existing);
    if (duplicate) {
      sb_free(&name);
      return;
    }
  }
  if (ctx->fixed_array_count == ctx->fixed_array_capacity) {
    size_t capacity = ctx->fixed_array_capacity * 2;
    if (capacity == 0) {
      capacity = 8;
    }
    const bebop_descriptor_type_t** types = realloc(ctx->fixed_arrays, capacity * sizeof(*types));
    if (!types) {
      gen_oom(capacity * sizeof(*types));
    }
    ctx->fixed_arrays = types;
    ctx->fixed_array_capacity = capacity;
  }
  ctx->fixed_arrays[ctx->fixed_array_count++] = type;
  emit(ctx, "typedef struct %s %s;", name.data, name.data);
  sb_free(&name);
}

static void map_value_ctype(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, char* name, size_t capacity
)
{
  if (bebop_descriptor_type_kind(type) != BEBOP_TYPE_FIXED_ARRAY) {
    get_ctype_str(ctx, type, name, capacity);
    return;
  }
  gen_sb_t wrapper;
  sb_init(&wrapper);
  fixed_array_name(ctx, type, &wrapper);
  snprintf(name, capacity, "%s", wrapper.data);
  sb_free(&wrapper);
}

static void emit_array_typedef(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(type);
  bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);

  if (is_primitive(ek) || ek == BEBOP_TYPE_STRING) {
    return;
  }

  gen_sb_t elem_name;
  sb_init(&elem_name);
  short_name(&elem_name, ctx, elem);

  if (!type_set_add(&ctx->array_types, elem_name.data)) {
    sb_free(&elem_name);
    return;
  }

  char guard[GEN_PATH_SIZE];
  const char* prefix = "";
  if (ctx->opts.prefix) {
    prefix = ctx->opts.prefix;
  }
  snprintf(guard, sizeof(guard), "BEBOP_%s%s_ARRAY_DEFINED_", prefix, elem_name.data);
  for (char* p = guard; *p; p++) {
    if (*p >= 'a' && *p <= 'z') {
      *p -= 32;
    }
  }

  emit(ctx, "#ifndef %s", guard);
  emit(ctx, "#define %s", guard);

  gen_sb_t elem_ctype;
  sb_init(&elem_ctype);
  size_t old_len = ctx->out.len;
  emit_ctype(ctx, elem);
  size_t type_len = ctx->out.len - old_len;
  sb_grow(&elem_ctype, type_len + 1);
  memcpy(elem_ctype.data, ctx->out.data + old_len, type_len);
  elem_ctype.data[type_len] = '\0';
  elem_ctype.len = type_len;
  ctx->out.len = old_len;
  ctx->out.data[old_len] = '\0';

  gen_sb_t typedef_name;
  sb_init(&typedef_name);
  array_typedef_name(&typedef_name, ctx, elem);

  if (fixed_array_record(ctx, elem)) {
    gen_sb_t wrapper;
    sb_init(&wrapper);
    fixed_array_name(ctx, elem, &wrapper);
    emit_fixed_array_forward(ctx, elem);
    emit(
        ctx,
        "typedef struct { %s* data; size_t length; size_t capacity; } %s_Array;",
        wrapper.data,
        typedef_name.data
    );
    sb_free(&wrapper);
  } else if (ek == BEBOP_TYPE_FIXED_ARRAY) {
    sb_indent(&ctx->out, ctx->indent);
    sb_printf(&ctx->out, "typedef struct { %s (*data)", elem_ctype.data);
    const bebop_descriptor_type_t* dimension = elem;
    while (bebop_descriptor_type_kind(dimension) == BEBOP_TYPE_FIXED_ARRAY) {
      sb_printf(&ctx->out, "[%u]", bebop_descriptor_type_fixed_size(dimension));
      dimension = bebop_descriptor_type_element(dimension);
    }
    sb_printf(&ctx->out, "; size_t length; size_t capacity; } %s_Array;\n", typedef_name.data);
  } else {
    emit(
        ctx,
        "typedef struct { %s* data; size_t length; size_t capacity; } %s_Array;",
        elem_ctype.data,
        typedef_name.data
    );
  }
  emit(ctx, "#endif");

  sb_free(&elem_name);
  sb_free(&elem_ctype);
  sb_free(&typedef_name);
}

static void emit_container_types(gen_ctx_t* ctx, const bebop_descriptor_type_t* root_type)
{
  typedef struct {
    const bebop_descriptor_type_t* type;
    bool children_pushed;
  } frame_t;

  frame_t stack[GEN_STACK_DEPTH];
  int top = 0;
  stack[top++] = (frame_t) {root_type, false};

  while (top > 0) {
    frame_t* f = &stack[top - 1];
    bebop_type_kind_t kind = bebop_descriptor_type_kind(f->type);

    if (!f->children_pushed) {
      f->children_pushed = true;
      if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY) {
        const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(f->type);
        if (gen_stack_ok(top, 1)) {
          stack[top++] = (frame_t) {elem, false};
        }
      } else if (kind == BEBOP_TYPE_MAP) {
        if (gen_stack_ok(top, 2)) {
          stack[top++] = (frame_t) {bebop_descriptor_type_key(f->type), false};
          stack[top++] = (frame_t) {bebop_descriptor_type_value(f->type), false};
        }
      }
      continue;
    }

    top--;
    if (kind == BEBOP_TYPE_ARRAY) {
      emit_array_typedef(ctx, f->type);
    } else if (kind == BEBOP_TYPE_MAP) {
      emit_map_forward(ctx, f->type);
    }
  }
}

static void emit_container_types_for_def(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  bebop_def_kind_t kind = bebop_descriptor_def_kind(def);
  if (kind != BEBOP_DEF_STRUCT && kind != BEBOP_DEF_MESSAGE) {
    return;
  }

  ctx->is_mutable = bebop_descriptor_def_is_mutable(def);
  uint32_t fc = bebop_descriptor_def_field_count(def);
  for (uint32_t i = 0; i < fc; i++) {
    const bebop_descriptor_type_t* type =
        bebop_descriptor_field_type(bebop_descriptor_def_field_at(def, i));
    emit_container_types(ctx, type);
    if (fixed_array_recursive(ctx, def, type)) {
      emit_fixed_array_forward(ctx, type);
    }
  }
}

static bool usage_is_deprecated(const bebop_descriptor_usage_t* usage)
{
  const char* fqn = bebop_descriptor_usage_fqn(usage);
  return fqn && (strcmp(fqn, "deprecated") == 0 || strcmp(fqn, "bebop.deprecated") == 0);
}

static const bebop_descriptor_usage_t* field_deprecation(const bebop_descriptor_field_t* f)
{
  uint32_t n = bebop_descriptor_field_decorator_count(f);
  for (uint32_t i = 0; i < n; i++) {
    const bebop_descriptor_usage_t* u = bebop_descriptor_field_decorator_at(f, i);
    if (usage_is_deprecated(u)) {
      return u;
    }
  }
  return NULL;
}

static bool field_is_deprecated(const bebop_descriptor_field_t* field)
{
  return field_deprecation(field) != NULL;
}

static const bebop_descriptor_usage_t* def_deprecation(const bebop_descriptor_def_t* def)
{
  const uint32_t count = bebop_descriptor_def_decorator_count(def);
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_usage_t* usage = bebop_descriptor_def_decorator_at(def, i);
    if (usage_is_deprecated(usage)) {
      return usage;
    }
  }
  return NULL;
}

static const bebop_descriptor_usage_t* member_deprecation(const bebop_descriptor_member_t* member)
{
  const uint32_t count = bebop_descriptor_member_decorator_count(member);
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_usage_t* usage = bebop_descriptor_member_decorator_at(member, i);
    if (usage_is_deprecated(usage)) {
      return usage;
    }
  }
  return NULL;
}

static const bebop_descriptor_usage_t* branch_deprecation(const bebop_descriptor_branch_t* branch)
{
  const uint32_t count = bebop_descriptor_branch_decorator_count(branch);
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_usage_t* usage = bebop_descriptor_branch_decorator_at(branch, i);
    if (usage_is_deprecated(usage)) {
      return usage;
    }
  }
  return NULL;
}

static void emit_deprecation_attribute(gen_ctx_t* ctx, const bebop_descriptor_usage_t* usage)
{
  const bebop_descriptor_literal_t* reason = bebop_descriptor_usage_arg_value(usage, 0);
  if (reason && bebop_descriptor_literal_kind(reason) == BEBOP_LITERAL_STRING) {
    size_t length;
    const char* text = bebop_descriptor_literal_as_string_n(reason, &length);
    sb_puts(&ctx->out, "BEBOP_DEPRECATED_MSG(\"");
    sb_escape_string_n(&ctx->out, text, length);
    sb_puts(&ctx->out, "\")");
  } else {
    sb_puts(&ctx->out, "BEBOP_DEPRECATED");
  }
}

static void emit_deprecation_line(gen_ctx_t* ctx, const bebop_descriptor_usage_t* usage)
{
  if (!usage) {
    return;
  }
  sb_indent(&ctx->out, ctx->indent);
  emit_deprecation_attribute(ctx, usage);
  sb_putc(&ctx->out, '\n');
}

static bool request_has_deprecation(const bebop_plugin_request_t* request)
{
  const uint32_t count = bebop_plugin_request_schema_count(request);
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_schema_t* schema = bebop_plugin_request_schema_at(request, i);
    const uint32_t definitions = bebop_descriptor_schema_def_count(schema);
    for (uint32_t j = 0; j < definitions; ++j) {
      gen_definition_iterator_t iterator;
      gen_definition_iterator_init(&iterator, bebop_descriptor_schema_def_at(schema, j));
      const bebop_descriptor_def_t* def;
      while ((def = gen_definition_next(&iterator)) != NULL) {
        if (def_deprecation(def)) {
          return true;
        }
        for (uint32_t k = 0; k < bebop_descriptor_def_field_count(def); ++k) {
          if (field_is_deprecated(bebop_descriptor_def_field_at(def, k))) {
            return true;
          }
        }
        for (uint32_t k = 0; k < bebop_descriptor_def_member_count(def); ++k) {
          if (member_deprecation(bebop_descriptor_def_member_at(def, k))) {
            return true;
          }
        }
        for (uint32_t k = 0; k < bebop_descriptor_def_branch_count(def); ++k) {
          if (branch_deprecation(bebop_descriptor_def_branch_at(def, k))) {
            return true;
          }
        }
      }
    }
  }
  return false;
}

static void emit_deprecation_push(gen_ctx_t* ctx)
{
  if (!ctx->suppress_deprecation) {
    return;
  }
  emit(ctx, "#if defined(__clang__)");
  emit(ctx, "#pragma clang diagnostic push");
  emit(ctx, "#pragma clang diagnostic ignored \"-Wdeprecated-declarations\"");
  emit(ctx, "#elif defined(__GNUC__)");
  emit(ctx, "#pragma GCC diagnostic push");
  emit(ctx, "#pragma GCC diagnostic ignored \"-Wdeprecated-declarations\"");
  emit(ctx, "#elif defined(_MSC_VER)");
  emit(ctx, "#pragma warning(push)");
  emit(ctx, "#pragma warning(disable: 4996)");
  emit(ctx, "#endif");
}

static void emit_deprecation_pop(gen_ctx_t* ctx)
{
  if (!ctx->suppress_deprecation) {
    return;
  }
  emit(ctx, "#if defined(__clang__)");
  emit(ctx, "#pragma clang diagnostic pop");
  emit(ctx, "#elif defined(__GNUC__)");
  emit(ctx, "#pragma GCC diagnostic pop");
  emit(ctx, "#elif defined(_MSC_VER)");
  emit(ctx, "#pragma warning(pop)");
  emit(ctx, "#endif");
}

static unsigned definition_view_depth(
    gen_ctx_t* ctx, const bebop_descriptor_def_t* definition, unsigned depth
);

static unsigned type_view_depth(gen_ctx_t* ctx, const bebop_descriptor_type_t* type, unsigned depth)
{
  if (view_fixed_wire_size(ctx, type) != 0 || type_has_zero_wire_size(ctx, type)) {
    return 0;
  }
  switch (bebop_descriptor_type_kind(type)) {
    case BEBOP_TYPE_DEFINED:
      return definition_view_depth(ctx, find_def(ctx, bebop_descriptor_type_fqn(type)), depth);
    case BEBOP_TYPE_ARRAY:
    case BEBOP_TYPE_FIXED_ARRAY:
      return type_view_depth(ctx, bebop_descriptor_type_element(type), depth);
    case BEBOP_TYPE_MAP:
      return type_view_depth(ctx, bebop_descriptor_type_value(type), depth);
    default:
      return 0;
  }
}

static unsigned definition_view_depth(
    gen_ctx_t* ctx, const bebop_descriptor_def_t* definition, unsigned depth
)
{
  if (!definition) {
    return 0;
  }
  const bebop_def_kind_t kind = bebop_descriptor_def_kind(definition);
  if (kind != BEBOP_DEF_STRUCT && kind != BEBOP_DEF_MESSAGE && kind != BEBOP_DEF_UNION) {
    return 0;
  }
  size_t index = 0;
  while (index < ctx->view_guard_count && ctx->view_guards[index].definition != definition) {
    ++index;
  }
  if (index == ctx->view_guard_count) {
    if (ctx->view_guard_count == ctx->view_guard_capacity) {
      size_t capacity = ctx->view_guard_capacity * 2;
      if (capacity == 0) {
        capacity = 32;
      }
      if (capacity > SIZE_MAX / sizeof(gen_view_guard_t)) {
        gen_oom(SIZE_MAX);
      }
      gen_view_guard_t* guards = realloc(ctx->view_guards, capacity * sizeof(*guards));
      if (!guards) {
        gen_oom(capacity * sizeof(*guards));
      }
      ctx->view_guards = guards;
      ctx->view_guard_capacity = capacity;
    }
    ctx->view_guards[index] =
        (gen_view_guard_t) {.definition = definition, .state = GEN_VIEW_UNVISITED};
    ++ctx->view_guard_count;
  }
  const gen_view_guard_state_t state = ctx->view_guards[index].state;
  if (state == GEN_VIEW_VISITING) {
    return GEN_STACK_DEPTH;
  }
  if (state == GEN_VIEW_ACYCLIC || state == GEN_VIEW_GUARDED) {
    return ctx->view_guards[index].max_depth;
  }
  ctx->view_guards[index].state = GEN_VIEW_VISITING;
  unsigned max_depth = 1;
  if (depth >= GEN_STACK_DEPTH) {
    max_depth = GEN_STACK_DEPTH;
  }
  if (kind == BEBOP_DEF_UNION) {
    const uint32_t count = bebop_descriptor_def_branch_count(definition);
    for (uint32_t i = 0; max_depth < GEN_STACK_DEPTH && i < count; ++i) {
      const bebop_descriptor_branch_t* branch = bebop_descriptor_def_branch_at(definition, i);
      const char* fqn = bebop_descriptor_branch_type_ref_fqn(branch);
      if (!fqn) {
        fqn = bebop_descriptor_branch_inline_fqn(branch);
      }
      const unsigned child_depth = definition_view_depth(ctx, find_def(ctx, fqn), depth + 1);
      if (child_depth >= max_depth) {
        max_depth = child_depth + 1;
      }
    }
  } else {
    const uint32_t count = bebop_descriptor_def_field_count(definition);
    for (uint32_t i = 0; max_depth < GEN_STACK_DEPTH && i < count; ++i) {
      const bebop_descriptor_field_t* field = bebop_descriptor_def_field_at(definition, i);
      if (kind == BEBOP_DEF_MESSAGE && field_is_deprecated(field)) {
        continue;
      }
      const unsigned child_depth =
          type_view_depth(ctx, bebop_descriptor_field_type(field), depth + 1);
      if (child_depth >= max_depth) {
        max_depth = child_depth + 1;
      }
    }
  }
  if (max_depth >= GEN_STACK_DEPTH) {
    max_depth = GEN_STACK_DEPTH;
    ctx->view_guards[index].state = GEN_VIEW_GUARDED;
  } else {
    ctx->view_guards[index].state = GEN_VIEW_ACYCLIC;
  }
  ctx->view_guards[index].max_depth = max_depth;
  return max_depth;
}

static const char* branch_name(const bebop_descriptor_branch_t* b)
{
  const char* bname = bebop_descriptor_branch_name(b);
  if (bname) {
    return bname;
  }
  const char* inline_fqn = bebop_descriptor_branch_inline_fqn(b);
  if (inline_fqn) {
    const char* dot = strrchr(inline_fqn, '.');
    return dot ? dot + 1 : inline_fqn;
  }
  return NULL;
}

static const char* branch_lower(const bebop_descriptor_branch_t* b)
{
  static char buf[256];
  const char* name = branch_name(b);
  if (!name) {
    return NULL;
  }
  char* p = buf;
  for (const char* s = name; *s && p < buf + 254; s++) {
    *p++ = (char)((*s >= 'A' && *s <= 'Z') ? *s + 32 : *s);
  }
  *p = '\0';
  if (is_keyword(buf)) {
    *p++ = '_';
    *p = '\0';
  }
  return buf;
}

static const char* union_unknown_member(const bebop_descriptor_def_t* def)
{
  static char name[GEN_PATH_SIZE];
  strcpy(name, "unknown_payload");
  for (;;) {
    bool collision = false;
    const uint32_t count = bebop_descriptor_def_branch_count(def);
    for (uint32_t i = 0; i < count; ++i) {
      const char* member = branch_lower(bebop_descriptor_def_branch_at(def, i));
      if (member && strcmp(name, member) == 0) {
        collision = true;
        break;
      }
    }
    if (!collision) {
      return name;
    }
    strcat(name, "_");
  }
}

static const char* branch_accessor_name(const bebop_descriptor_branch_t* branch)
{
  static char name[256];
  const char* source = branch_name(branch);
  if (!source) {
    return NULL;
  }
  char* out = name;
  for (; *source && out < name + sizeof(name) - 1; source++) {
    *out++ = (char)((*source >= 'A' && *source <= 'Z') ? *source + 32 : *source);
  }
  *out = '\0';
  return name;
}

static bool import_generates_code(gen_ctx_t* ctx, const char* import_path)
{
  if (!ctx->req || !import_path) {
    return false;
  }
  uint32_t schema_count = bebop_plugin_request_schema_count(ctx->req);
  for (uint32_t i = 0; i < schema_count; i++) {
    const bebop_descriptor_schema_t* s = bebop_plugin_request_schema_at(ctx->req, i);
    const char* spath = bebop_descriptor_schema_path(s);
    if (!spath) {
      continue;
    }
    size_t spath_len = strlen(spath);
    size_t import_len = strlen(import_path);
    if (spath_len >= import_len) {
      const char* suffix = spath + spath_len - import_len;
      if (strcmp(suffix, import_path) == 0) {
        uint32_t def_count = bebop_descriptor_schema_def_count(s);
        for (uint32_t j = 0; j < def_count; j++) {
          bebop_def_kind_t kind = bebop_descriptor_def_kind(bebop_descriptor_schema_def_at(s, j));
          if (kind == BEBOP_DEF_STRUCT || kind == BEBOP_DEF_MESSAGE || kind == BEBOP_DEF_UNION
              || kind == BEBOP_DEF_ENUM || kind == BEBOP_DEF_CONST)
          {
            return true;
          }
        }
        return false;
      }
    }
  }
  return true;
}

static const char* import_include_path(const char* package, const char* import_path)
{
  if (!package || !*package || !import_path) {
    return import_path;
  }
  const char* p = package;
  const char* i = import_path;
  while (*p && *i) {
    const char expected = *p == '.' ? '/' : *p;
    if (*i != expected) {
      return import_path;
    }
    p++;
    i++;
  }
  return *p == '\0' && *i == '/' ? i + 1 : import_path;
}

static void emit_generated_notice(gen_ctx_t* ctx, const bebop_descriptor_schema_t* schema)
{
  bebop_version_t ver = bebop_plugin_request_compiler_version(ctx->req);
  const char* source_path = bebop_descriptor_schema_path(schema);
  bebop_edition_t edition = bebop_descriptor_schema_edition(schema);

  sb_puts(&ctx->out, "// Code generated by bebopc-gen-c. DO NOT EDIT.\n");
  sb_printf(&ctx->out, "// source: %s\n", source_path ? source_path : "unknown");
  if (ver.suffix && ver.suffix[0]) {
    sb_printf(&ctx->out, "// bebopc %d.%d.%d-%s\n", ver.major, ver.minor, ver.patch, ver.suffix);
  } else {
    sb_printf(&ctx->out, "// bebopc %d.%d.%d\n", ver.major, ver.minor, ver.patch);
  }
  switch (edition) {
    case BEBOP_ED_2026:
      sb_puts(&ctx->out, "// edition 2026\n");
      break;
    default:
      ctx->error = "unsupported schema edition";
      return;
  }
  sb_puts(&ctx->out, "//\n");
  sb_puts(&ctx->out, "// This file requires the Bebop runtime library.\n");
  sb_puts(&ctx->out, "// https://github.com/6over3/bebop\n");
  sb_puts(&ctx->out, "//\n");
  sb_puts(
      &ctx->out,
      "// The Bebop compiler and runtime are licensed under the Apache " "License,\n"
  );
  sb_puts(&ctx->out, "// Version 2.0. You may obtain a copy of the License at:\n");
  sb_puts(&ctx->out, "// https://www.apache.org/licenses/LICENSE-2.0\n");
  sb_puts(&ctx->out, "//\n");
  sb_puts(&ctx->out, "// SPDX-License-Identifier: Apache-2.0\n");
  sb_puts(&ctx->out, "// Copyright (c) 6OVER3 INSTITUTE\n\n");
}

static void emit_file_header(gen_ctx_t* ctx, const bebop_descriptor_schema_t* schema)
{
  const char* path = bebop_descriptor_schema_path(schema);
  const char* package = bebop_descriptor_schema_package(schema);
  gen_sb_t guard;
  sb_init(&guard);
  include_guard(&guard, package, path);

  emit_generated_notice(ctx, schema);
  sb_printf(&ctx->out, "#ifndef %s\n", guard.data);
  sb_printf(&ctx->out, "#define %s\n\n", guard.data);
  sb_puts(&ctx->out, "#include <bebop_wire.h>\n");
  if (ctx->opts.output_mode == GEN_OUT_UNITY) {
    sb_puts(&ctx->out, "#include <bebop_wire_codegen.h>\n");
    sb_puts(&ctx->out, "#define BEBOP_WIRE_GENERATED_IMPLEMENTATION 1\n");
  } else if (ctx->opts.output_mode == GEN_OUT_SINGLE_HEADER && guard.len > 3
             && strcmp(guard.data + guard.len - 3, "_H_") == 0)
  {
    guard.data[guard.len - 3] = '\0';
    sb_printf(&ctx->out, "#ifdef %s_IMPLEMENTATION\n", guard.data);
    sb_puts(&ctx->out, "#include <bebop_wire_codegen.h>\n");
    sb_puts(&ctx->out, "#define BEBOP_WIRE_GENERATED_IMPLEMENTATION 1\n");
    sb_puts(&ctx->out, "#endif\n");
  }
  sb_free(&guard);

  uint32_t n = bebop_descriptor_schema_import_count(schema);
  const char* ext = (ctx->opts.output_mode == GEN_OUT_UNITY) ? ".bb.c" : ".bb.h";
  for (uint32_t i = 0; i < n; i++) {
    const char* imp = bebop_descriptor_schema_import_at(schema, i);
    if (!imp || !import_generates_code(ctx, imp)) {
      continue;
    }

    imp = import_include_path(package, imp);
    sb_puts(&ctx->out, "#include \"");
    for (const char* p = imp; *p; p++) {
      if (*p == '.' && strcmp(p, ".bop") == 0) {
        break;
      }
      sb_putc(&ctx->out, *p);
    }
    sb_puts(&ctx->out, ext);
    sb_puts(&ctx->out, "\"\n");
  }

  sb_puts(&ctx->out, "// @@bebop_insertion_point(includes)\n\n");
  sb_puts(&ctx->out, "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n");
  emit_deprecation_push(ctx);
  sb_puts(&ctx->out, "// @@bebop_insertion_point(forward_declarations)\n\n");
}

static void emit_file_footer(gen_ctx_t* ctx)
{
  sb_puts(&ctx->out, "// @@bebop_insertion_point(declarations)\n\n");
  sb_puts(&ctx->out, "// @@bebop_insertion_point(definitions)\n\n");
  sb_puts(&ctx->out, "#ifdef __cplusplus\n}\n#endif\n\n");
  emit_deprecation_pop(ctx);
  sb_puts(&ctx->out, "#endif\n");
  sb_puts(&ctx->out, "// @@bebop_insertion_point(eof)\n");
}

static void emit_single_header_impl_start(gen_ctx_t* ctx, const bebop_descriptor_schema_t* schema)
{
  const char* path = bebop_descriptor_schema_path(schema);
  const char* package = bebop_descriptor_schema_package(schema);
  gen_sb_t guard;
  sb_init(&guard);
  include_guard(&guard, package, path);
  if (guard.len > 3 && strcmp(guard.data + guard.len - 3, "_H_") == 0) {
    guard.data[guard.len - 3] = '\0';
    guard.len -= 3;
  }
  sb_printf(&ctx->out, "#ifdef %s_IMPLEMENTATION\n\n", guard.data);
  sb_free(&guard);
}

static void emit_single_header_impl_end(gen_ctx_t* ctx)
{
  sb_puts(&ctx->out, "#undef BEBOP_WIRE_GENERATED_IMPLEMENTATION\n");
  sb_puts(&ctx->out, "#endif /* IMPLEMENTATION */\n");
}

static void emit_source_header(gen_ctx_t* ctx, const bebop_descriptor_schema_t* schema)
{
  const char* path = bebop_descriptor_schema_path(schema);
  emit_generated_notice(ctx, schema);
  sb_puts(&ctx->out, "#include <bebop_wire_codegen.h>\n");
  sb_puts(&ctx->out, "#define BEBOP_WIRE_GENERATED_IMPLEMENTATION 1\n");
  sb_puts(&ctx->out, "#include \"");
  const char* filename = path;
  for (const char* p = path; *p; p++) {
    if (*p == '/' || *p == '\\') {
      filename = p + 1;
    }
  }
  for (const char* p = filename; *p; p++) {
    if (*p == '.' && strcmp(p, ".bop") == 0) {
      break;
    }
    sb_putc(&ctx->out, *p);
  }
  sb_puts(&ctx->out, ".bb.h\"\n");
  sb_puts(&ctx->out, "#undef BEBOP_WIRE_GENERATED_IMPLEMENTATION\n\n");
  emit_deprecation_push(ctx);
}

static bool def_has_view_cursor(gen_ctx_t* ctx, const bebop_descriptor_def_t* def);

static void gen_record_view_layout(
    gen_ctx_t* ctx, const bebop_descriptor_def_t* def, const char* name
)
{
  if (def_has_view_cursor(ctx, def)) {
    emit(ctx, "struct %s_View {", name);
    ctx->indent++;
    emit(ctx, "const uint8_t *data;");
    emit(ctx, "size_t length;");
    emit(ctx, "Bebop_ViewIndexCursor index;");
    ctx->indent--;
    emit(ctx, "};");
  } else {
    emit(ctx, "struct %s_View { const uint8_t *data; size_t length; };", name);
  }
}

static void gen_forward_decls(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  gen_definition_iterator_t iterator;
  gen_definition_iterator_init(&iterator, def);
  const bebop_descriptor_def_t* d;
  while ((d = gen_definition_next(&iterator)) != NULL) {
    bebop_def_kind_t kind = bebop_descriptor_def_kind(d);
    if (kind == BEBOP_DEF_STRUCT || kind == BEBOP_DEF_MESSAGE || kind == BEBOP_DEF_UNION) {
      const char* name = type_name(ctx, bebop_descriptor_def_fqn(d));
      const bebop_descriptor_usage_t* deprecation = def_deprecation(d);
      emit_deprecation_line(ctx, deprecation);
      emit(ctx, "typedef struct %s %s;", name, name);
      emit_deprecation_line(ctx, deprecation);
      emit(ctx, "typedef struct %s_View %s_View;", name, name);
    }
  }
}

static void gen_integer_const(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(bebop_descriptor_def_const_type(def));
  const type_info_t* info = type_info(kind);
  uint64_t low, high;
  bool negative;
  if (!info
      || !bebop_descriptor_literal_as_integer(
          bebop_descriptor_def_const_value(def), &low, &high, &negative
      ))
  {
    ctx->error = "invalid integer constant";
    return;
  }
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "extern const %s %s;", info->ctype, name);
    return;
  }
  if (kind != BEBOP_TYPE_INT128 && kind != BEBOP_TYPE_UINT128) {
    if (negative) {
      emit(
          ctx,
          "const %s %s = (-INT64_C(%llu) - 1);",
          info->ctype,
          name,
          (unsigned long long)(low - 1)
      );
    } else {
      emit(ctx, "const %s %s = UINT64_C(%llu);", info->ctype, name, (unsigned long long)low);
    }
    return;
  }
  emit(ctx, "#if BEBOP_WIRE_HAS_I128");
  if (negative) {
    const uint64_t preceding_low = low - 1;
    uint64_t preceding_high = high;
    if (low == 0) {
      --preceding_high;
    }
    emit(
        ctx,
        "const %s %s = -((Bebop_Int128)(((Bebop_UInt128)UINT64_C(%llu) << 64) | UINT64_C(%llu))) - "
        "1;",
        info->ctype,
        name,
        (unsigned long long)preceding_high,
        (unsigned long long)preceding_low
    );
  } else {
    emit(
        ctx,
        "const %s %s = (%s)(((Bebop_UInt128)UINT64_C(%llu) << 64) | UINT64_C(%llu));",
        info->ctype,
        name,
        info->ctype,
        (unsigned long long)high,
        (unsigned long long)low
    );
  }
  emit(ctx, "#else");
  if (negative) {
    low = UINT64_C(0) - low;
    high = ~high;
    if (low == 0) {
      ++high;
    }
    const uint64_t magnitude = UINT64_C(0) - high;
    emit(
        ctx,
        "const %s %s = {.low = UINT64_C(%llu), .high = (-INT64_C(%llu) - 1)};",
        info->ctype,
        name,
        (unsigned long long)low,
        (unsigned long long)(magnitude - 1)
    );
  } else {
    emit(
        ctx,
        "const %s %s = {.low = UINT64_C(%llu), .high = UINT64_C(%llu)};",
        info->ctype,
        name,
        (unsigned long long)low,
        (unsigned long long)high
    );
  }
  emit(ctx, "#endif");
}

static uint64_t round_shift_even(uint64_t value, unsigned shift)
{
  if (shift >= 64) {
    return 0;
  }
  const uint64_t half = UINT64_C(1) << (shift - 1);
  const uint64_t remainder = value & ((half << 1) - 1);
  uint64_t result = value >> shift;
  if (remainder > half || (remainder == half && (result & 1))) {
    ++result;
  }
  return result;
}

static uint16_t binary16_bits(double value, unsigned exponent_bits, unsigned fraction_bits)
{
  uint64_t bits;
  memcpy(&bits, &value, sizeof(bits));
  const uint16_t sign = (uint16_t)((bits >> 48) & UINT16_C(0x8000));
  const unsigned exponent = (unsigned)((bits >> 52) & UINT64_C(0x7ff));
  const uint64_t fraction = bits & UINT64_C(0xfffffffffffff);
  const unsigned max_exponent = (1u << exponent_bits) - 1;
  if (exponent == 0x7ff) {
    uint16_t result = (uint16_t)(sign | (max_exponent << fraction_bits));
    if (fraction != 0) {
      result |= (uint16_t)(1u << (fraction_bits - 1));
    }
    return result;
  }
  if (exponent == 0) {
    return sign;
  }
  int target_exponent = (int)exponent - 1023 + (int)((1u << (exponent_bits - 1)) - 1);
  const uint64_t significand = fraction | (UINT64_C(1) << 52);
  if (target_exponent <= 0) {
    const unsigned shift = (unsigned)(53 - (int)fraction_bits - target_exponent);
    return (uint16_t)(sign | round_shift_even(significand, shift));
  }
  uint64_t rounded = round_shift_even(significand, 52 - fraction_bits);
  if (rounded == (UINT64_C(1) << (fraction_bits + 1))) {
    rounded >>= 1;
    ++target_exponent;
  }
  if (target_exponent >= (int)max_exponent) {
    return (uint16_t)(sign | (max_exponent << fraction_bits));
  }
  return (uint16_t)(sign | ((unsigned)target_exponent << fraction_bits)
                    | (rounded & ((UINT64_C(1) << fraction_bits) - 1)));
}

static void emit_float_literal(gen_ctx_t* ctx, double value)
{
  if (isnan(value)) {
    if (signbit(value)) {
      sb_putc(&ctx->out, '-');
    }
    sb_puts(&ctx->out, "BEBOP_FLOAT64_NAN");
  } else if (isinf(value)) {
    if (signbit(value)) {
      sb_putc(&ctx->out, '-');
    }
    sb_puts(&ctx->out, "BEBOP_FLOAT64_INFINITY");
  } else {
    sb_printf(&ctx->out, "%a", value);
  }
}

static void gen_float_const(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(bebop_descriptor_def_const_type(def));
  const type_info_t* info = type_info(kind);
  if (!info) {
    return;
  }
  const double value = bebop_descriptor_literal_as_float(bebop_descriptor_def_const_value(def));
  const char* native_guard = NULL;
  unsigned exponent_bits = 0;
  unsigned fraction_bits = 0;
  if (kind == BEBOP_TYPE_FLOAT16) {
    native_guard = "BEBOP_WIRE_HAS_F16";
    exponent_bits = 5;
    fraction_bits = 10;
  } else if (kind == BEBOP_TYPE_BFLOAT16) {
    native_guard = "BEBOP_WIRE_HAS_BF16";
    exponent_bits = 8;
    fraction_bits = 7;
  }
  if (native_guard) {
    emit(ctx, "#if %s", native_guard);
  }
  sb_indent(&ctx->out, ctx->indent);
  sb_printf(&ctx->out, "const %s %s = (%s)", info->ctype, name, info->ctype);
  emit_float_literal(ctx, value);
  sb_puts(&ctx->out, ";\n");
  if (native_guard) {
    emit(ctx, "#else");
    emit(
        ctx,
        "const %s %s = UINT16_C(0x%04x);",
        info->ctype,
        name,
        binary16_bits(value, exponent_bits, fraction_bits)
    );
    emit(ctx, "#endif");
  }
}

static void gen_const(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  const char* name = type_name(ctx, fqn);
  const char* doc = bebop_descriptor_def_documentation(def);
  const bebop_descriptor_literal_t* lit = bebop_descriptor_def_const_value(def);
  if (!lit) {
    return;
  }

  bebop_literal_kind_t lk = bebop_descriptor_literal_kind(lit);

  // Header: emit extern declarations
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit_doc(ctx, doc);
    if (lk == BEBOP_LITERAL_INT) {
      gen_integer_const(ctx, def);
    } else if (lk == BEBOP_LITERAL_FLOAT) {
      const type_info_t* info =
          type_info(bebop_descriptor_type_kind(bebop_descriptor_def_const_type(def)));
      if (info) {
        emit(ctx, "extern const %s %s;", info->ctype, name);
      }
    } else if (lk == BEBOP_LITERAL_BOOL) {
      emit(ctx, "extern const bool %s;", name);
    } else if (lk == BEBOP_LITERAL_STRING) {
      size_t length;
      bebop_descriptor_literal_as_string_n(lit, &length);
      emit(ctx, "extern const char %s[%zu];", name, length + 1);
    } else if (lk == BEBOP_LITERAL_UUID) {
      emit(ctx, "extern const Bebop_UUID %s;", name);
    } else if (lk == BEBOP_LITERAL_BYTES) {
      emit(ctx, "extern const Bebop_Bytes %s;", name);
    } else if (lk == BEBOP_LITERAL_TIMESTAMP) {
      emit(ctx, "extern const Bebop_Timestamp %s;", name);
    } else if (lk == BEBOP_LITERAL_DURATION) {
      emit(ctx, "extern const Bebop_Duration %s;", name);
    }
    emit_nl(ctx);
    return;
  }

  // Impl: emit definitions
  if (lk == BEBOP_LITERAL_INT) {
    gen_integer_const(ctx, def);
  } else if (lk == BEBOP_LITERAL_FLOAT) {
    gen_float_const(ctx, def);
  } else if (lk == BEBOP_LITERAL_BOOL) {
    emit(
        ctx, "const bool %s = %s;", name, bebop_descriptor_literal_as_bool(lit) ? "true" : "false"
    );
  } else if (lk == BEBOP_LITERAL_STRING) {
    gen_sb_t escaped;
    sb_init(&escaped);
    size_t length;
    const char* text = bebop_descriptor_literal_as_string_n(lit, &length);
    sb_escape_string_n(&escaped, text, length);
    emit(ctx, "const char %s[] = \"%s\";", name, escaped.data ? escaped.data : "");
    sb_free(&escaped);
  } else if (lk == BEBOP_LITERAL_UUID) {
    const uint8_t* b = bebop_descriptor_literal_as_uuid(lit);
    if (b) {
      emit(ctx,
                "const Bebop_UUID %s = {{0x%02x,0x%02x,0x%02x,0x%02x,"
                "0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,"
                "0x%02x,0x%02x,0x%02x,0x%02x}};",
                name, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9],
                b[10], b[11], b[12], b[13], b[14], b[15]);
    }
  } else if (lk == BEBOP_LITERAL_BYTES) {
    size_t len;
    const uint8_t* data = bebop_descriptor_literal_as_bytes(lit, &len);
    if (len == 0) {
      emit(ctx, "const Bebop_Bytes %s = {NULL, 0};", name);
    } else {
      emit(ctx, "static const uint8_t %s_data_[] = {", name);
      ctx->indent++;
      for (size_t i = 0; i < len; i++) {
        if (i % 12 == 0) {
          if (i > 0) {
            sb_printf(&ctx->out, ",\n");
          }
          sb_indent(&ctx->out, ctx->indent);
        } else {
          sb_printf(&ctx->out, ", ");
        }
        sb_printf(&ctx->out, "0x%02x", data[i]);
      }
      ctx->indent--;
      sb_printf(&ctx->out, "\n");
      emit(ctx, "};");
      emit(ctx, "const Bebop_Bytes %s = {%s_data_, sizeof(%s_data_)};", name, name, name);
    }
  } else if (lk == BEBOP_LITERAL_TIMESTAMP) {
    int64_t seconds;
    int32_t nanos, offset_ms;
    bebop_descriptor_literal_as_timestamp(lit, &seconds, &nanos, &offset_ms);
    emit(
        ctx,
        "const Bebop_Timestamp %s = {.seconds = %lldLL, .nanos = %d, .offset_ms = %d};",
        name,
        (long long)seconds,
        nanos,
        offset_ms
    );
  } else if (lk == BEBOP_LITERAL_DURATION) {
    int64_t seconds;
    int32_t nanos;
    bebop_descriptor_literal_as_duration(lit, &seconds, &nanos);
    emit(
        ctx,
        "const Bebop_Duration %s = {.seconds = %lldLL, .nanos = %d};",
        name,
        (long long)seconds,
        nanos
    );
  }
  emit_nl(ctx);
}

static void gen_enum(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  const char* doc = bebop_descriptor_def_documentation(def);
  bebop_type_kind_t base = bebop_descriptor_def_base_type(def);
  bool is_flags = bebop_descriptor_def_is_flags(def);
  uint32_t member_count = bebop_descriptor_def_member_count(def);

  bool is_signed =
      (base == BEBOP_TYPE_INT8 || base == BEBOP_TYPE_INT16 || base == BEBOP_TYPE_INT32
       || base == BEBOP_TYPE_INT64);
  const type_info_t* info = type_info(base);
  if (!info) {
    ctx->error = "invalid enum base type";
    return;
  }

  emit_doc(ctx, doc);
  const bebop_descriptor_usage_t* deprecation = def_deprecation(def);
  emit_deprecation_line(ctx, deprecation);
  emit(ctx, "typedef enum : %s {", info->ctype);

  ctx->indent++;
  for (uint32_t i = 0; i < member_count; i++) {
    const bebop_descriptor_member_t* m = bebop_descriptor_def_member_at(def, i);
    const char* mname = bebop_descriptor_member_name(m);
    const char* mdoc = bebop_descriptor_member_documentation(m);
    uint64_t mval = bebop_descriptor_member_value(m);

    emit_doc(ctx, mdoc);
    sb_indent(&ctx->out, ctx->indent);
    sb_enum_member(&ctx->out, name, mname);
    const bebop_descriptor_usage_t* usage = member_deprecation(m);
    if (!usage) {
      usage = deprecation;
    }
    if (usage) {
      sb_putc(&ctx->out, ' ');
      emit_deprecation_attribute(ctx, usage);
    }
    if (is_signed && mval > INT64_MAX) {
      const uint64_t magnitude = UINT64_C(0) - mval;
      if (magnitude == (UINT64_C(1) << 63)) {
        sb_puts(&ctx->out, " = (-9223372036854775807LL - 1),\n");
      } else if (magnitude > INT32_MAX) {
        sb_printf(&ctx->out, " = -%lluLL,\n", (unsigned long long)magnitude);
      } else {
        sb_printf(&ctx->out, " = -%llu,\n", (unsigned long long)magnitude);
      }
    } else {
      const char* suffix = "";
      if (mval > INT32_MAX) {
        if (is_signed) {
          suffix = "LL";
        } else if (mval <= UINT32_MAX) {
          suffix = "U";
        } else {
          suffix = "ULL";
        }
      }
      if (is_flags && mval != 0) {
        sb_printf(&ctx->out, " = 0x%llx%s,\n", (unsigned long long)mval, suffix);
      } else {
        sb_printf(&ctx->out, " = %llu%s,\n", (unsigned long long)mval, suffix);
      }
    }
  }
  ctx->indent--;

  emit(ctx, "} %s;", name);
  emit_nl(ctx);
}

static void emit_fixed_array_dims(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  while (bebop_descriptor_type_kind(type) == BEBOP_TYPE_FIXED_ARRAY) {
    sb_printf(&ctx->out, "[%u]", bebop_descriptor_type_fixed_size(type));
    type = bebop_descriptor_type_element(type);
  }
}

static void emit_fixed_array_definitions(gen_ctx_t* ctx)
{
  for (size_t i = 0; i < ctx->fixed_array_count; ++i) {
    const bebop_descriptor_type_t* type = ctx->fixed_arrays[i];
    gen_sb_t name;
    sb_init(&name);
    fixed_array_name(ctx, type, &name);
    emit(ctx, "#ifndef %s_DEFINED", name.data);
    emit(ctx, "#define %s_DEFINED", name.data);
    emit(ctx, "struct %s {", name.data);
    ctx->indent++;
    sb_indent(&ctx->out, ctx->indent);
    emit_ctype(ctx, fixed_array_leaf(type));
    sb_puts(&ctx->out, " data");
    emit_fixed_array_dims(ctx, type);
    sb_puts(&ctx->out, ";\n");
    ctx->indent--;
    emit(ctx, "};");
    emit(ctx, "#endif");
    sb_free(&name);
  }
}

static void emit_field_decl(
    gen_ctx_t* ctx,
    const bebop_descriptor_field_t* f,
    bool is_message,
    bool is_mut,
    const bebop_descriptor_def_t* owner
)
{
  const char* fname = bebop_descriptor_field_name(f);
  const char* fdoc = bebop_descriptor_field_documentation(f);
  const bebop_descriptor_type_t* ftype = bebop_descriptor_field_type(f);
  bebop_type_kind_t fkind = bebop_descriptor_type_kind(ftype);

  emit_doc(ctx, fdoc);

  sb_indent(&ctx->out, ctx->indent);

  const bebop_descriptor_usage_t* deprecation = field_deprecation(f);
  if (deprecation) {
    emit_deprecation_attribute(ctx, deprecation);
    sb_putc(&ctx->out, ' ');
  }

  if (is_message) {
    if (fixed_array_recursive(ctx, owner, ftype)) {
      gen_sb_t wrapper;
      sb_init(&wrapper);
      fixed_array_name(ctx, ftype, &wrapper);
      sb_printf(&ctx->out, "BEBOP_OPTIONAL(%s *) ", wrapper.data);
      sb_free(&wrapper);
    } else if (fkind == BEBOP_TYPE_FIXED_ARRAY) {
      sb_puts(&ctx->out, "BEBOP_OPTIONAL_FIXED(");
      emit_ctype(ctx, ftype);
      const bebop_descriptor_type_t* t = ftype;
      while (bebop_descriptor_type_kind(t) == BEBOP_TYPE_FIXED_ARRAY) {
        sb_printf(&ctx->out, ", [%u]", bebop_descriptor_type_fixed_size(t));
        t = bebop_descriptor_type_element(t);
      }
      sb_puts(&ctx->out, ") ");
    } else if (type_is_message_or_union(ctx, ftype)) {
      sb_puts(&ctx->out, "BEBOP_OPTIONAL(");
      emit_ctype(ctx, ftype);
      sb_puts(&ctx->out, " *) ");
    } else {
      sb_puts(&ctx->out, "BEBOP_OPTIONAL(");
      emit_ctype(ctx, ftype);
      sb_puts(&ctx->out, ") ");
    }
  } else {
    if (!is_mut) {
      sb_puts(&ctx->out, "const ");
    }
    emit_ctype(ctx, ftype);
    sb_putc(&ctx->out, ' ');
  }

  sb_puts(&ctx->out, safe_field_name(fname));

  if (!is_message && fkind == BEBOP_TYPE_FIXED_ARRAY) {
    emit_fixed_array_dims(ctx, ftype);
  }
  sb_puts(&ctx->out, ";\n");
}

typedef struct {
  uint32_t index;
  uint32_t align;
  uint32_t size;
} field_sort_entry_t;

typedef struct {
  const bebop_descriptor_field_t* field;
  uint32_t tag;
} message_field_entry_t;

static int field_sort_cmp(const void* a, const void* b)
{
  const field_sort_entry_t* fa = (const field_sort_entry_t*)a;
  const field_sort_entry_t* fb = (const field_sort_entry_t*)b;
  if (fa->align != fb->align) {
    return (fb->align > fa->align) ? 1 : -1;
  }
  if (fa->size != fb->size) {
    return (fb->size > fa->size) ? 1 : -1;
  }
  return (int)fa->index - (int)fb->index;
}

static int message_field_cmp(const void* a, const void* b)
{
  const message_field_entry_t* fa = (const message_field_entry_t*)a;
  const message_field_entry_t* fb = (const message_field_entry_t*)b;
  return fa->tag < fb->tag ? -1 : fa->tag > fb->tag ? 1 : 0;
}

static message_field_entry_t* message_fields_by_tag(
    const bebop_descriptor_def_t* def, uint32_t* count
)
{
  *count = bebop_descriptor_def_field_count(def);
  if (*count == 0) {
    return NULL;
  }
  message_field_entry_t* fields = malloc(*count * sizeof(*fields));
  if (!fields) {
    gen_oom(*count * sizeof(*fields));
  }
  for (uint32_t i = 0; i < *count; i++) {
    fields[i].field = bebop_descriptor_def_field_at(def, i);
    fields[i].tag = bebop_descriptor_field_index(fields[i].field);
  }
  qsort(fields, *count, sizeof(*fields), message_field_cmp);
  return fields;
}

static void gen_struct(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  const char* doc = bebop_descriptor_def_documentation(def);
  uint32_t field_count = bebop_descriptor_def_field_count(def);
  bool is_mut = bebop_descriptor_def_is_mutable(def);

  emit_doc(ctx, doc);
  emit(ctx, "struct %s {", name);
  ctx->indent++;

  if (field_count == 0) {
    emit(ctx, "BEBOP_WIRE_EMPTY_STRUCT;");
  } else {
    field_sort_entry_t* sorted = malloc(field_count * sizeof(field_sort_entry_t));
    if (!sorted) {
      gen_oom(field_count * sizeof(field_sort_entry_t));
    }
    for (uint32_t i = 0; i < field_count; i++) {
      const bebop_descriptor_field_t* f = bebop_descriptor_def_field_at(def, i);
      const bebop_descriptor_type_t* ftype = bebop_descriptor_field_type(f);
      sorted[i].index = i;
      sorted[i].align = type_alignment(ftype);
      sorted[i].size = type_c_size(ftype);
    }
    qsort(sorted, field_count, sizeof(field_sort_entry_t), field_sort_cmp);
    for (uint32_t i = 0; i < field_count; i++) {
      emit_field_decl(ctx, bebop_descriptor_def_field_at(def, sorted[i].index), false, is_mut, def);
    }
    free(sorted);
  }
  emit(ctx, "// @@bebop_insertion_point(struct_scope:%s)", name);
  ctx->indent--;
  emit(ctx, "};");
  gen_record_view_layout(ctx, def, name);
  emit_nl(ctx);
}

static void gen_message(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, bebop_descriptor_def_fqn(def)));
  const char* doc = bebop_descriptor_def_documentation(def);
  uint32_t field_count = bebop_descriptor_def_field_count(def);

  if (field_count > 0) {
    emit(ctx, "typedef enum : uint8_t {");
    ctx->indent++;
    for (uint32_t i = 0; i < field_count; i++) {
      const bebop_descriptor_field_t* f = bebop_descriptor_def_field_at(def, i);
      const char* fname = bebop_descriptor_field_name(f);
      uint32_t idx = bebop_descriptor_field_index(f);
      sb_indent(&ctx->out, ctx->indent);
      sb_enum_member(&ctx->out, name, fname);
      sb_printf(&ctx->out, "_TAG = %u,\n", idx);
    }
    ctx->indent--;
    emit(ctx, "} %s_Tag;", name);
    emit_nl(ctx);
  }

  emit_doc(ctx, doc);
  emit(ctx, "struct %s {", name);
  ctx->indent++;

  if (field_count == 0) {
    emit(ctx, "BEBOP_WIRE_EMPTY_STRUCT;");
  } else {
    for (uint32_t i = 0; i < field_count; i++) {
      emit_field_decl(ctx, bebop_descriptor_def_field_at(def, i), true, true, def);
    }
  }
  emit(ctx, "// @@bebop_insertion_point(struct_scope:%s)", name);
  ctx->indent--;
  emit(ctx, "};");
  gen_record_view_layout(ctx, def, name);
  emit_nl(ctx);
}

static void gen_union(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, bebop_descriptor_def_fqn(def)));
  const char* doc = bebop_descriptor_def_documentation(def);
  uint32_t branch_count = bebop_descriptor_def_branch_count(def);

  emit_doc(ctx, doc);
  const bebop_descriptor_usage_t* deprecation = def_deprecation(def);
  emit_deprecation_line(ctx, deprecation);
  emit(ctx, "typedef enum : uint8_t {");
  ctx->indent++;
  sb_indent(&ctx->out, ctx->indent);
  sb_enum_member(&ctx->out, name, "None");
  sb_puts(&ctx->out, " = 0,\n");

  for (uint32_t i = 0; i < branch_count; i++) {
    const bebop_descriptor_branch_t* b = bebop_descriptor_def_branch_at(def, i);
    const char* bname = branch_name(b);
    if (bname) {
      sb_indent(&ctx->out, ctx->indent);
      sb_enum_member(&ctx->out, name, bname);
      const bebop_descriptor_usage_t* usage = branch_deprecation(b);
      if (!usage) {
        usage = deprecation;
      }
      if (usage) {
        sb_putc(&ctx->out, ' ');
        emit_deprecation_attribute(ctx, usage);
      }
      sb_printf(&ctx->out, " = %u,\n", (unsigned)bebop_descriptor_branch_discriminator(b));
    }
  }
  ctx->indent--;
  emit(ctx, "} %s_Disc;", name);
  emit_nl(ctx);

  emit(ctx, "struct %s {", name);
  ctx->indent++;
  emit(ctx, "%s_Disc discriminator;", name);
  emit(ctx, "union {");
  ctx->indent++;

  for (uint32_t i = 0; i < branch_count; i++) {
    const bebop_descriptor_branch_t* b = bebop_descriptor_def_branch_at(def, i);
    const char* bname = branch_name(b);
    if (!bname) {
      continue;
    }

    const char* type_fqn = bebop_descriptor_branch_type_ref_fqn(b);
    if (!type_fqn) {
      type_fqn = bebop_descriptor_branch_inline_fqn(b);
    }

    sb_indent(&ctx->out, ctx->indent);
    const bebop_descriptor_usage_t* usage = branch_deprecation(b);
    if (!usage) {
      usage = deprecation;
    }
    if (usage) {
      emit_deprecation_attribute(ctx, usage);
      sb_putc(&ctx->out, ' ');
    }
    if (type_fqn) {
      name_from_fqn(&ctx->out, ctx->opts.prefix, type_fqn);
    }
    sb_putc(&ctx->out, ' ');
    sb_puts(&ctx->out, branch_lower(b));
    sb_puts(&ctx->out, ";\n");
  }
  emit(ctx, "// Raw payload for an unrecognized discriminator; borrows input bytes.");
  emit(ctx, "Bebop_Bytes %s;", union_unknown_member(def));
  ctx->indent--;
  emit(ctx, "};");
  emit(ctx, "// @@bebop_insertion_point(struct_scope:%s)", name);
  ctx->indent--;
  emit(ctx, "};");
  gen_record_view_layout(ctx, def, name);
  emit_nl(ctx);
}

static void gen_typedef(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  gen_definition_iterator_t iterator;
  gen_definition_iterator_init(&iterator, def);
  const bebop_descriptor_def_t* d;
  while ((d = gen_definition_next(&iterator)) != NULL) {
    bebop_def_kind_t kind = bebop_descriptor_def_kind(d);
    switch (kind) {
      case BEBOP_DEF_ENUM:
        break;
      case BEBOP_DEF_STRUCT:
        gen_struct(ctx, d);
        break;
      case BEBOP_DEF_MESSAGE:
        gen_message(ctx, d);
        break;
      case BEBOP_DEF_UNION:
        gen_union(ctx, d);
        break;
      default:
        break;
    }
  }
}

static void gen_enums_only(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  gen_definition_iterator_t iterator;
  gen_definition_iterator_init(&iterator, def);
  const bebop_descriptor_def_t* d;
  while ((d = gen_definition_next(&iterator)) != NULL) {
    bebop_def_kind_t kind = bebop_descriptor_def_kind(d);
    if (kind == BEBOP_DEF_ENUM) {
      gen_enum(ctx, d);
    }
  }
}

static const char* refl_type_kind(bebop_type_kind_t kind)
{
  switch (kind) {
    case BEBOP_TYPE_BOOL:
      return "BEBOP_REFLECTION_TYPE_BOOL";
    case BEBOP_TYPE_BYTE:
      return "BEBOP_REFLECTION_TYPE_BYTE";
    case BEBOP_TYPE_INT8:
      return "BEBOP_REFLECTION_TYPE_INT8";
    case BEBOP_TYPE_INT16:
      return "BEBOP_REFLECTION_TYPE_INT16";
    case BEBOP_TYPE_UINT16:
      return "BEBOP_REFLECTION_TYPE_UINT16";
    case BEBOP_TYPE_INT32:
      return "BEBOP_REFLECTION_TYPE_INT32";
    case BEBOP_TYPE_UINT32:
      return "BEBOP_REFLECTION_TYPE_UINT32";
    case BEBOP_TYPE_INT64:
      return "BEBOP_REFLECTION_TYPE_INT64";
    case BEBOP_TYPE_UINT64:
      return "BEBOP_REFLECTION_TYPE_UINT64";
    case BEBOP_TYPE_INT128:
      return "BEBOP_REFLECTION_TYPE_INT128";
    case BEBOP_TYPE_UINT128:
      return "BEBOP_REFLECTION_TYPE_UINT128";
    case BEBOP_TYPE_FLOAT16:
      return "BEBOP_REFLECTION_TYPE_FLOAT16";
    case BEBOP_TYPE_FLOAT32:
      return "BEBOP_REFLECTION_TYPE_FLOAT32";
    case BEBOP_TYPE_FLOAT64:
      return "BEBOP_REFLECTION_TYPE_FLOAT64";
    case BEBOP_TYPE_BFLOAT16:
      return "BEBOP_REFLECTION_TYPE_BFLOAT16";
    case BEBOP_TYPE_STRING:
      return "BEBOP_REFLECTION_TYPE_STRING";
    case BEBOP_TYPE_UUID:
      return "BEBOP_REFLECTION_TYPE_UUID";
    case BEBOP_TYPE_TIMESTAMP:
      return "BEBOP_REFLECTION_TYPE_TIMESTAMP";
    case BEBOP_TYPE_DURATION:
      return "BEBOP_REFLECTION_TYPE_DURATION";
    case BEBOP_TYPE_ARRAY:
      return "BEBOP_REFLECTION_TYPE_ARRAY";
    case BEBOP_TYPE_FIXED_ARRAY:
      return "BEBOP_REFLECTION_TYPE_FIXED_ARRAY";
    case BEBOP_TYPE_MAP:
      return "BEBOP_REFLECTION_TYPE_MAP";
    case BEBOP_TYPE_DEFINED:
      return "BEBOP_REFLECTION_TYPE_DEFINED";
    default:
      return "0";
  }
}

static const char* refl_scalar_type_ref(bebop_type_kind_t kind)
{
  switch (kind) {
    case BEBOP_TYPE_BOOL:
      return "&BebopReflection_Type_Bool";
    case BEBOP_TYPE_BYTE:
      return "&BebopReflection_Type_Byte";
    case BEBOP_TYPE_INT8:
      return "&BebopReflection_Type_Int8";
    case BEBOP_TYPE_INT16:
      return "&BebopReflection_Type_Int16";
    case BEBOP_TYPE_UINT16:
      return "&BebopReflection_Type_UInt16";
    case BEBOP_TYPE_INT32:
      return "&BebopReflection_Type_Int32";
    case BEBOP_TYPE_UINT32:
      return "&BebopReflection_Type_UInt32";
    case BEBOP_TYPE_INT64:
      return "&BebopReflection_Type_Int64";
    case BEBOP_TYPE_UINT64:
      return "&BebopReflection_Type_UInt64";
    case BEBOP_TYPE_INT128:
      return "&BebopReflection_Type_Int128";
    case BEBOP_TYPE_UINT128:
      return "&BebopReflection_Type_UInt128";
    case BEBOP_TYPE_FLOAT16:
      return "&BebopReflection_Type_Float16";
    case BEBOP_TYPE_FLOAT32:
      return "&BebopReflection_Type_Float32";
    case BEBOP_TYPE_FLOAT64:
      return "&BebopReflection_Type_Float64";
    case BEBOP_TYPE_BFLOAT16:
      return "&BebopReflection_Type_BFloat16";
    case BEBOP_TYPE_STRING:
      return "&BebopReflection_Type_String";
    case BEBOP_TYPE_UUID:
      return "&BebopReflection_Type_UUID";
    case BEBOP_TYPE_TIMESTAMP:
      return "&BebopReflection_Type_Timestamp";
    case BEBOP_TYPE_DURATION:
      return "&BebopReflection_Type_Duration";
    default:
      return "NULL";
  }
}

static void refl_type_name(gen_sb_t* sb, gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  switch (kind) {
    case BEBOP_TYPE_ARRAY:
    case BEBOP_TYPE_FIXED_ARRAY: {
      sb_puts(sb, "arr_");
      if (kind == BEBOP_TYPE_FIXED_ARRAY) {
        sb_printf(sb, "%u_", bebop_descriptor_type_fixed_size(type));
      }
      refl_type_name(sb, ctx, bebop_descriptor_type_element(type));
      break;
    }
    case BEBOP_TYPE_MAP: {
      sb_puts(sb, "map_");
      refl_type_name(sb, ctx, bebop_descriptor_type_key(type));
      sb_puts(sb, "_");
      refl_type_name(sb, ctx, bebop_descriptor_type_value(type));
      break;
    }
    case BEBOP_TYPE_DEFINED: {
      const char* fqn = bebop_descriptor_type_fqn(type);
      for (const char* p = fqn; *p; p++) {
        if (*p == '.') {
          sb_putc(sb, '_');
        } else {
          sb_putc(sb, *p);
        }
      }
      break;
    }
    default: {
      const type_info_t* ti = type_info(kind);
      if (ti) {
        for (const char* p = ti->ctype; *p; p++) {
          char c = *p;
          if (c == ' ' || c == '*') {
            continue;
          }
          sb_putc(sb, c);
        }
      }
      break;
    }
  }
}

static void gen_refl_type_descriptor(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* prefix, gen_type_set_t* emitted
);

static void gen_refl_type_descriptors_for_type(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* prefix, gen_type_set_t* emitted
)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY) {
    gen_refl_type_descriptors_for_type(ctx, bebop_descriptor_type_element(type), prefix, emitted);
    gen_refl_type_descriptor(ctx, type, prefix, emitted);
  } else if (kind == BEBOP_TYPE_MAP) {
    gen_refl_type_descriptors_for_type(ctx, bebop_descriptor_type_key(type), prefix, emitted);
    gen_refl_type_descriptors_for_type(ctx, bebop_descriptor_type_value(type), prefix, emitted);
    gen_refl_type_descriptor(ctx, type, prefix, emitted);
  } else if (kind == BEBOP_TYPE_DEFINED) {
    gen_refl_type_descriptor(ctx, type, prefix, emitted);
  }
}

static void gen_refl_type_descriptor(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* prefix, gen_type_set_t* emitted
)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);

  gen_sb_t name;
  sb_init(&name);
  sb_puts(&name, prefix);
  sb_puts(&name, "_type_");
  refl_type_name(&name, ctx, type);

  if (!type_set_add(emitted, name.data)) {
    sb_free(&name);
    return;
  }

  if (kind == BEBOP_TYPE_ARRAY) {
    gen_sb_t elem_name;
    sb_init(&elem_name);
    const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(type);
    bebop_type_kind_t elem_kind = bebop_descriptor_type_kind(elem);
    if (elem_kind <= BEBOP_TYPE_DURATION) {
      sb_puts(&elem_name, refl_scalar_type_ref(elem_kind));
    } else {
      sb_puts(&elem_name, "&");
      sb_puts(&elem_name, prefix);
      sb_puts(&elem_name, "_type_");
      refl_type_name(&elem_name, ctx, elem);
    }

    emit(ctx,
         "static const BebopReflection_TypeDescriptor %s = "
         "{BEBOP_REFLECTION_TYPE_ARRAY, %s, NULL, NULL, 0, NULL};",
         name.data, elem_name.data);
    sb_free(&elem_name);
  } else if (kind == BEBOP_TYPE_FIXED_ARRAY) {
    gen_sb_t elem_name;
    sb_init(&elem_name);
    const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(type);
    bebop_type_kind_t elem_kind = bebop_descriptor_type_kind(elem);
    if (elem_kind <= BEBOP_TYPE_DURATION) {
      sb_puts(&elem_name, refl_scalar_type_ref(elem_kind));
    } else {
      sb_puts(&elem_name, "&");
      sb_puts(&elem_name, prefix);
      sb_puts(&elem_name, "_type_");
      refl_type_name(&elem_name, ctx, elem);
    }

    emit(ctx,
         "static const BebopReflection_TypeDescriptor %s = "
         "{BEBOP_REFLECTION_TYPE_FIXED_ARRAY, %s, NULL, NULL, %u, NULL};",
         name.data, elem_name.data, bebop_descriptor_type_fixed_size(type));
    sb_free(&elem_name);
  } else if (kind == BEBOP_TYPE_MAP) {
    gen_sb_t key_name, val_name;
    sb_init(&key_name);
    sb_init(&val_name);

    const bebop_descriptor_type_t* key_type = bebop_descriptor_type_key(type);
    const bebop_descriptor_type_t* val_type = bebop_descriptor_type_value(type);
    bebop_type_kind_t key_kind = bebop_descriptor_type_kind(key_type);
    bebop_type_kind_t val_kind = bebop_descriptor_type_kind(val_type);

    if (key_kind <= BEBOP_TYPE_DURATION) {
      sb_puts(&key_name, refl_scalar_type_ref(key_kind));
    } else {
      sb_puts(&key_name, "&");
      sb_puts(&key_name, prefix);
      sb_puts(&key_name, "_type_");
      refl_type_name(&key_name, ctx, key_type);
    }

    if (val_kind <= BEBOP_TYPE_DURATION) {
      sb_puts(&val_name, refl_scalar_type_ref(val_kind));
    } else {
      sb_puts(&val_name, "&");
      sb_puts(&val_name, prefix);
      sb_puts(&val_name, "_type_");
      refl_type_name(&val_name, ctx, val_type);
    }

    emit(ctx,
         "static const BebopReflection_TypeDescriptor %s = "
         "{BEBOP_REFLECTION_TYPE_MAP, NULL, %s, %s, 0, NULL};",
         name.data, key_name.data, val_name.data);
    sb_free(&key_name);
    sb_free(&val_name);
  } else if (kind == BEBOP_TYPE_DEFINED) {
    emit(ctx,
         "static const BebopReflection_TypeDescriptor %s = "
         "{BEBOP_REFLECTION_TYPE_DEFINED, NULL, NULL, NULL, 0, \"%s\"};",
         name.data, bebop_descriptor_type_fqn(type));
  }

  sb_free(&name);
}

static void gen_refl_field_type_ref(
    gen_sb_t* sb, gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* prefix
)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (kind <= BEBOP_TYPE_DURATION) {
    sb_puts(sb, refl_scalar_type_ref(kind));
  } else {
    sb_puts(sb, "&");
    sb_puts(sb, prefix);
    sb_puts(sb, "_type_");
    refl_type_name(sb, ctx, type);
  }
}

static void emit_quoted(gen_ctx_t* ctx, const char* text)
{
  if (!text) {
    sb_puts(&ctx->out, "NULL");
    return;
  }
  sb_putc(&ctx->out, '"');
  sb_escape_string(&ctx->out, text);
  sb_putc(&ctx->out, '"');
}

static void emit_signed64(gen_ctx_t* ctx, int64_t value)
{
  if (value < 0) {
    sb_printf(&ctx->out, "(-INT64_C(%llu) - 1)", (unsigned long long)(-(value + 1)));
  } else {
    sb_printf(&ctx->out, "INT64_C(%llu)", (unsigned long long)value);
  }
}

static void gen_refl_literal(
    gen_ctx_t* ctx, const bebop_descriptor_literal_t* literal, const char* data_name
)
{
  sb_puts(&ctx->out, "{");
  switch (bebop_descriptor_literal_kind(literal)) {
    case BEBOP_LITERAL_BOOL:
      sb_puts(&ctx->out, ".kind = BEBOP_REFLECTION_LITERAL_BOOL, .boolean = ");
      if (bebop_descriptor_literal_as_bool(literal)) {
        sb_puts(&ctx->out, "true");
      } else {
        sb_puts(&ctx->out, "false");
      }
      break;
    case BEBOP_LITERAL_INT: {
      uint64_t low, high;
      bool negative;
      if (!bebop_descriptor_literal_as_integer(literal, &low, &high, &negative)) {
        ctx->error = "invalid reflected integer";
        return;
      }
      sb_puts(&ctx->out, ".kind = BEBOP_REFLECTION_LITERAL_INTEGER, .integer = {\n");
      emit(ctx, "#if BEBOP_WIRE_HAS_I128");
      emit(
          ctx,
          ".magnitude = ((Bebop_UInt128)UINT64_C(%llu) << 64) | UINT64_C(%llu),",
          (unsigned long long)high,
          (unsigned long long)low
      );
      emit(ctx, "#else");
      emit(
          ctx,
          ".magnitude = {.low = UINT64_C(%llu), .high = UINT64_C(%llu)},",
          (unsigned long long)low,
          (unsigned long long)high
      );
      emit(ctx, "#endif");
      if (negative) {
        sb_puts(&ctx->out, ".negative = true}");
      } else {
        sb_puts(&ctx->out, ".negative = false}");
      }
      break;
    }
    case BEBOP_LITERAL_FLOAT:
      sb_puts(&ctx->out, ".kind = BEBOP_REFLECTION_LITERAL_FLOAT, .floating = ");
      emit_float_literal(ctx, bebop_descriptor_literal_as_float(literal));
      break;
    case BEBOP_LITERAL_STRING: {
      size_t length;
      const char* text = bebop_descriptor_literal_as_string_n(literal, &length);
      sb_puts(&ctx->out, ".kind = BEBOP_REFLECTION_LITERAL_STRING, .string = {\"");
      sb_escape_string_n(&ctx->out, text, length);
      sb_printf(&ctx->out, "\", %zu}", length);
      break;
    }
    case BEBOP_LITERAL_UUID: {
      const uint8_t* bytes = bebop_descriptor_literal_as_uuid(literal);
      sb_puts(&ctx->out, ".kind = BEBOP_REFLECTION_LITERAL_UUID, .uuid = {{");
      for (size_t i = 0; i < 16; ++i) {
        if (i != 0) {
          sb_puts(&ctx->out, ", ");
        }
        sb_printf(&ctx->out, "0x%02x", bytes[i]);
      }
      sb_puts(&ctx->out, "}}");
      break;
    }
    case BEBOP_LITERAL_BYTES: {
      size_t length;
      bebop_descriptor_literal_as_bytes(literal, &length);
      sb_printf(
          &ctx->out, ".kind = BEBOP_REFLECTION_LITERAL_BYTES, .bytes = {%s, %zu}", data_name, length
      );
      break;
    }
    case BEBOP_LITERAL_TIMESTAMP: {
      int64_t seconds;
      int32_t nanos, offset_ms;
      bebop_descriptor_literal_as_timestamp(literal, &seconds, &nanos, &offset_ms);
      sb_puts(&ctx->out, ".kind = BEBOP_REFLECTION_LITERAL_TIMESTAMP, .timestamp = {.seconds = ");
      emit_signed64(ctx, seconds);
      sb_printf(&ctx->out, ", .nanos = %d, .offset_ms = %d}", nanos, offset_ms);
      break;
    }
    case BEBOP_LITERAL_DURATION: {
      int64_t seconds;
      int32_t nanos;
      bebop_descriptor_literal_as_duration(literal, &seconds, &nanos);
      sb_puts(&ctx->out, ".kind = BEBOP_REFLECTION_LITERAL_DURATION, .duration = {.seconds = ");
      emit_signed64(ctx, seconds);
      sb_printf(&ctx->out, ", .nanos = %d}", nanos);
      break;
    }
    default:
      ctx->error = "unsupported reflected literal";
      break;
  }
  sb_putc(&ctx->out, '}');
}

static void gen_refl_arguments(
    gen_ctx_t* ctx, const char* name, const bebop_descriptor_usage_t* usage, bool exports
)
{
  uint32_t count;
  if (exports) {
    count = bebop_descriptor_usage_export_count(usage);
  } else {
    count = bebop_descriptor_usage_arg_count(usage);
  }
  if (count == 0) {
    return;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_literal_t* literal;
    if (exports) {
      literal = bebop_descriptor_usage_export_value_at(usage, i);
    } else {
      literal = bebop_descriptor_usage_arg_value(usage, i);
    }
    if (bebop_descriptor_literal_kind(literal) == BEBOP_LITERAL_BYTES) {
      size_t length;
      const uint8_t* bytes = bebop_descriptor_literal_as_bytes(literal, &length);
      if (length != 0) {
        sb_printf(&ctx->out, "static const uint8_t %s_%u_data[] = {", name, i);
        for (size_t j = 0; j < length; ++j) {
          if (j != 0) {
            sb_puts(&ctx->out, ", ");
          }
          sb_printf(&ctx->out, "0x%02x", bytes[j]);
        }
        sb_puts(&ctx->out, "};\n");
      }
    }
  }
  emit(ctx, "static const BebopReflection_NamedLiteral %s[] = {", name);
  ctx->indent++;
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_literal_t* literal;
    const char* key;
    if (exports) {
      key = bebop_descriptor_usage_export_key_at(usage, i);
      literal = bebop_descriptor_usage_export_value_at(usage, i);
    } else {
      key = bebop_descriptor_usage_arg_name(usage, i);
      literal = bebop_descriptor_usage_arg_value(usage, i);
    }
    char data_name[GEN_PATH_SIZE];
    snprintf(data_name, sizeof(data_name), "%s_%u_data", name, i);
    if (bebop_descriptor_literal_kind(literal) == BEBOP_LITERAL_BYTES) {
      size_t length;
      bebop_descriptor_literal_as_bytes(literal, &length);
      if (length == 0) {
        snprintf(data_name, sizeof(data_name), "NULL");
      }
    }
    sb_indent(&ctx->out, ctx->indent);
    sb_puts(&ctx->out, "{.name = ");
    emit_quoted(ctx, key);
    sb_puts(&ctx->out, ", .value = ");
    gen_refl_literal(ctx, literal, data_name);
    sb_puts(&ctx->out, "},\n");
  }
  ctx->indent--;
  emit(ctx, "};");
}

static void gen_refl_decorator(
    gen_ctx_t* ctx, const char* owner, uint32_t index, const bebop_descriptor_usage_t* usage
)
{
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s_%u_arguments", owner, index);
  gen_refl_arguments(ctx, name, usage, false);
  snprintf(name, sizeof(name), "%s_%u_exports", owner, index);
  gen_refl_arguments(ctx, name, usage, true);
  emit(ctx, "static const BebopReflection_Decorator %s_%u = {", owner, index);
  ctx->indent++;
  sb_indent(&ctx->out, ctx->indent);
  sb_puts(&ctx->out, ".fqn = ");
  emit_quoted(ctx, bebop_descriptor_usage_fqn(usage));
  sb_puts(&ctx->out, ",\n");
  const uint32_t arguments = bebop_descriptor_usage_arg_count(usage);
  const uint32_t exports = bebop_descriptor_usage_export_count(usage);
  if (arguments != 0) {
    emit(ctx, ".arguments = %s_%u_arguments,", owner, index);
  }
  emit(ctx, ".n_arguments = %u,", arguments);
  if (exports != 0) {
    emit(ctx, ".exports = %s_%u_exports,", owner, index);
  }
  emit(ctx, ".n_exports = %u,", exports);
  ctx->indent--;
  emit(ctx, "};");
}

static void gen_refl_decorators(gen_ctx_t* ctx, const char* owner, uint32_t count)
{
  if (count == 0) {
    return;
  }
  emit(ctx, "static const BebopReflection_Decorator* const %s_decorators[] = {", owner);
  ctx->indent++;
  for (uint32_t i = 0; i < count; ++i) {
    emit(ctx, "&%s_%u,", owner, i);
  }
  ctx->indent--;
  emit(ctx, "};");
}

static void gen_refl_metadata(
    gen_ctx_t* ctx, const char* owner, const char* documentation, uint32_t count
)
{
  sb_indent(&ctx->out, ctx->indent);
  sb_puts(&ctx->out, ".metadata = {.documentation = ");
  emit_quoted(ctx, documentation);
  if (count != 0) {
    sb_printf(&ctx->out, ", .decorators = %s_decorators", owner);
  }
  sb_printf(&ctx->out, ", .n_decorators = %u},\n", count);
}

static void gen_refl_definition_metadata(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  const uint32_t count = bebop_descriptor_def_decorator_count(def);
  for (uint32_t i = 0; i < count; ++i) {
    gen_refl_decorator(ctx, name, i, bebop_descriptor_def_decorator_at(def, i));
  }
  gen_refl_decorators(ctx, name, count);
}

static void gen_refl_enum(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  const char* name = type_name(ctx, fqn);
  const char* short_name = bebop_descriptor_def_name(def);
  const char* pkg = bebop_descriptor_schema_package(ctx->schema);
  bebop_type_kind_t base = bebop_descriptor_def_base_type(def);
  bool is_flags = bebop_descriptor_def_is_flags(def);
  uint32_t member_count = bebop_descriptor_def_member_count(def);

  gen_refl_definition_metadata(ctx, def);
  for (uint32_t i = 0; i < member_count; ++i) {
    const bebop_descriptor_member_t* member = bebop_descriptor_def_member_at(def, i);
    char owner[GEN_PATH_SIZE];
    snprintf(owner, sizeof(owner), "%s_refl_member_%u", name, i);
    const uint32_t count = bebop_descriptor_member_decorator_count(member);
    for (uint32_t j = 0; j < count; ++j) {
      gen_refl_decorator(ctx, owner, j, bebop_descriptor_member_decorator_at(member, j));
    }
    gen_refl_decorators(ctx, owner, count);
  }
  if (member_count > 0) {
    emit(
        ctx,
        "static const BebopReflection_EnumMemberDescriptor %s_refl_members[%u] = {",
        name,
        member_count
    );
    ctx->indent++;
    for (uint32_t i = 0; i < member_count; i++) {
      const bebop_descriptor_member_t* m = bebop_descriptor_def_member_at(def, i);
      const char* mname = bebop_descriptor_member_name(m);
      const uint64_t mval = bebop_descriptor_member_value(m);
      emit(ctx, "{.name = \"%s\", .value_bits = UINT64_C(%llu),", mname, (unsigned long long)mval);
      ctx->indent++;
      char owner[GEN_PATH_SIZE];
      snprintf(owner, sizeof(owner), "%s_refl_member_%u", name, i);
      gen_refl_metadata(
          ctx,
          owner,
          bebop_descriptor_member_documentation(m),
          bebop_descriptor_member_decorator_count(m)
      );
      ctx->indent--;
      emit(ctx, "},");
    }
    ctx->indent--;
    emit(ctx, "};");
  }

  emit(ctx, "const BebopReflection_DefinitionDescriptor %s_refl_descriptor = {", name);
  ctx->indent++;
  emit(ctx, ".magic = BEBOP_REFLECTION_MAGIC,");
  emit(ctx, ".kind = BEBOP_REFLECTION_DEF_ENUM,");
  emit(ctx, ".name = \"%s\",", short_name);
  emit(ctx, ".fqn = \"%s\",", fqn);
  emit(ctx, ".package = \"%s\",", pkg ? pkg : "");
  gen_refl_metadata(
      ctx, name, bebop_descriptor_def_documentation(def), bebop_descriptor_def_decorator_count(def)
  );
  emit(ctx, ".enum_def = {");
  ctx->indent++;
  emit(ctx, ".base_type = %s,", refl_type_kind(base));
  if (member_count > 0) {
    emit(ctx, ".members = %s_refl_members,", name);
  } else {
    emit(ctx, ".members = NULL,");
  }
  emit(ctx, ".n_members = %u,", member_count);
  emit(ctx, ".is_flags = %s,", is_flags ? "true" : "false");
  ctx->indent--;
  emit(ctx, "},");
  ctx->indent--;
  emit(ctx, "};");
  emit_nl(ctx);
}

static void gen_refl_struct_or_message(
    gen_ctx_t* ctx, const bebop_descriptor_def_t* def, bool is_message
)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  const char* name = type_name(ctx, fqn);
  const char* short_name = bebop_descriptor_def_name(def);
  const char* pkg = bebop_descriptor_schema_package(ctx->schema);
  uint32_t field_count = bebop_descriptor_def_field_count(def);
  bool is_mut = bebop_descriptor_def_is_mutable(def);
  uint32_t fixed_size = is_message ? 0 : bebop_descriptor_def_fixed_size(def);

  gen_refl_definition_metadata(ctx, def);
  gen_type_set_t emitted;
  type_set_init(&emitted);
  for (uint32_t i = 0; i < field_count; i++) {
    const bebop_descriptor_field_t* f = bebop_descriptor_def_field_at(def, i);
    const bebop_descriptor_type_t* ftype = bebop_descriptor_field_type(f);
    gen_refl_type_descriptors_for_type(ctx, ftype, name, &emitted);
    char owner[GEN_PATH_SIZE];
    snprintf(owner, sizeof(owner), "%s_refl_field_%u", name, i);
    const uint32_t count = bebop_descriptor_field_decorator_count(f);
    for (uint32_t j = 0; j < count; ++j) {
      gen_refl_decorator(ctx, owner, j, bebop_descriptor_field_decorator_at(f, j));
    }
    gen_refl_decorators(ctx, owner, count);
  }
  type_set_free(&emitted);

  if (field_count > 0) {
    emit(
        ctx, "static const BebopReflection_FieldDescriptor %s_refl_fields[%u] = {", name, field_count
    );
    ctx->indent++;
    for (uint32_t i = 0; i < field_count; i++) {
      const bebop_descriptor_field_t* f = bebop_descriptor_def_field_at(def, i);
      const char* fname = bebop_descriptor_field_name(f);
      const bebop_descriptor_type_t* ftype = bebop_descriptor_field_type(f);
      uint32_t index = bebop_descriptor_field_index(f);

      gen_sb_t type_ref;
      sb_init(&type_ref);
      gen_refl_field_type_ref(&type_ref, ctx, ftype, name);

      emit(
          ctx,
          "{.name = \"%s\", .type = %s, .index = %u, .offset = offsetof(%s, %s),",
          fname,
          type_ref.data,
          index,
          name,
          safe_field_name(fname)
      );
      ctx->indent++;
      if (is_message) {
        emit(ctx, ".value_offset = offsetof(%s, %s.value),", name, safe_field_name(fname));
      } else {
        emit(ctx, ".value_offset = offsetof(%s, %s),", name, safe_field_name(fname));
      }
      if (is_message
          && (fixed_array_recursive(ctx, def, ftype) || type_is_message_or_union(ctx, ftype)))
      {
        emit(ctx, ".indirect = true,");
      }
      char owner[GEN_PATH_SIZE];
      snprintf(owner, sizeof(owner), "%s_refl_field_%u", name, i);
      gen_refl_metadata(
          ctx,
          owner,
          bebop_descriptor_field_documentation(f),
          bebop_descriptor_field_decorator_count(f)
      );
      ctx->indent--;
      emit(ctx, "},");
      sb_free(&type_ref);
    }
    ctx->indent--;
    emit(ctx, "};");
  }

  emit(ctx, "const BebopReflection_DefinitionDescriptor %s_refl_descriptor = {", name);
  ctx->indent++;
  emit(ctx, ".magic = BEBOP_REFLECTION_MAGIC,");
  emit(
      ctx,
      ".kind = %s,",
      is_message ? "BEBOP_REFLECTION_DEF_MESSAGE" : "BEBOP_REFLECTION_DEF_STRUCT"
  );
  emit(ctx, ".name = \"%s\",", short_name);
  emit(ctx, ".fqn = \"%s\",", fqn);
  emit(ctx, ".package = \"%s\",", pkg ? pkg : "");
  gen_refl_metadata(
      ctx, name, bebop_descriptor_def_documentation(def), bebop_descriptor_def_decorator_count(def)
  );
  if (is_message) {
    emit(ctx, ".message_def = {");
    ctx->indent++;
    if (field_count > 0) {
      emit(ctx, ".fields = %s_refl_fields,", name);
    } else {
      emit(ctx, ".fields = NULL,");
    }
    emit(ctx, ".n_fields = %u,", field_count);
    emit(ctx, ".sizeof_type = sizeof(%s),", name);
    ctx->indent--;
    emit(ctx, "},");
  } else {
    emit(ctx, ".struct_def = {");
    ctx->indent++;
    if (field_count > 0) {
      emit(ctx, ".fields = %s_refl_fields,", name);
    } else {
      emit(ctx, ".fields = NULL,");
    }
    emit(ctx, ".n_fields = %u,", field_count);
    emit(ctx, ".sizeof_type = sizeof(%s),", name);
    emit(ctx, ".fixed_size = %u,", fixed_size);
    emit(ctx, ".is_mutable = %s,", is_mut ? "true" : "false");
    ctx->indent--;
    emit(ctx, "},");
  }
  ctx->indent--;
  emit(ctx, "};");
  emit_nl(ctx);
}

static void gen_refl_union(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  const char* name = type_name(ctx, fqn);
  const char* short_name = bebop_descriptor_def_name(def);
  const char* pkg = bebop_descriptor_schema_package(ctx->schema);
  uint32_t branch_count = bebop_descriptor_def_branch_count(def);

  gen_refl_definition_metadata(ctx, def);
  for (uint32_t i = 0; i < branch_count; ++i) {
    const bebop_descriptor_branch_t* branch = bebop_descriptor_def_branch_at(def, i);
    char owner[GEN_PATH_SIZE];
    snprintf(owner, sizeof(owner), "%s_refl_branch_%u", name, i);
    const uint32_t count = bebop_descriptor_branch_decorator_count(branch);
    for (uint32_t j = 0; j < count; ++j) {
      gen_refl_decorator(ctx, owner, j, bebop_descriptor_branch_decorator_at(branch, j));
    }
    gen_refl_decorators(ctx, owner, count);
  }
  if (branch_count > 0) {
    emit(
        ctx,
        "static const BebopReflection_UnionBranchDescriptor %s_refl_branches[%u] = {",
        name,
        branch_count
    );
    ctx->indent++;
    for (uint32_t i = 0; i < branch_count; i++) {
      const bebop_descriptor_branch_t* br = bebop_descriptor_def_branch_at(def, i);
      uint8_t disc = bebop_descriptor_branch_discriminator(br);
      const char* bname = bebop_descriptor_branch_name(br);
      const char* inline_fqn = bebop_descriptor_branch_inline_fqn(br);
      const char* ref_fqn = bebop_descriptor_branch_type_ref_fqn(br);
      const char* type_fqn = inline_fqn ? inline_fqn : ref_fqn;

      emit(
          ctx,
          "{.discriminator = %u, .name = \"%s\", .type_fqn = \"%s\", .offset = offsetof(%s, %s),",
          disc,
          bname ? bname : "",
          type_fqn ? type_fqn : "",
          name,
          branch_lower(br)
      );
      ctx->indent++;
      char owner[GEN_PATH_SIZE];
      snprintf(owner, sizeof(owner), "%s_refl_branch_%u", name, i);
      gen_refl_metadata(
          ctx,
          owner,
          bebop_descriptor_branch_documentation(br),
          bebop_descriptor_branch_decorator_count(br)
      );
      ctx->indent--;
      emit(ctx, "},");
    }
    ctx->indent--;
    emit(ctx, "};");
  }

  emit(ctx, "const BebopReflection_DefinitionDescriptor %s_refl_descriptor = {", name);
  ctx->indent++;
  emit(ctx, ".magic = BEBOP_REFLECTION_MAGIC,");
  emit(ctx, ".kind = BEBOP_REFLECTION_DEF_UNION,");
  emit(ctx, ".name = \"%s\",", short_name);
  emit(ctx, ".fqn = \"%s\",", fqn);
  emit(ctx, ".package = \"%s\",", pkg ? pkg : "");
  gen_refl_metadata(
      ctx, name, bebop_descriptor_def_documentation(def), bebop_descriptor_def_decorator_count(def)
  );
  emit(ctx, ".union_def = {");
  ctx->indent++;
  if (branch_count > 0) {
    emit(ctx, ".branches = %s_refl_branches,", name);
  } else {
    emit(ctx, ".branches = NULL,");
  }
  emit(ctx, ".n_branches = %u,", branch_count);
  emit(ctx, ".sizeof_type = sizeof(%s),", name);
  ctx->indent--;
  emit(ctx, "},");
  ctx->indent--;
  emit(ctx, "};");
  emit_nl(ctx);
}

static void gen_refl_service(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  const char* name = type_name(ctx, fqn);
  const char* short_name = bebop_descriptor_def_name(def);
  const char* pkg = bebop_descriptor_schema_package(ctx->schema);
  uint32_t method_count = bebop_descriptor_def_method_count(def);

  gen_refl_definition_metadata(ctx, def);
  gen_type_set_t emitted;
  type_set_init(&emitted);
  for (uint32_t i = 0; i < method_count; i++) {
    const bebop_descriptor_method_t* m = bebop_descriptor_def_method_at(def, i);
    const bebop_descriptor_type_t* req = bebop_descriptor_method_request(m);
    const bebop_descriptor_type_t* resp = bebop_descriptor_method_response(m);
    if (req) {
      gen_refl_type_descriptors_for_type(ctx, req, name, &emitted);
    }
    if (resp) {
      gen_refl_type_descriptors_for_type(ctx, resp, name, &emitted);
    }
  }
  type_set_free(&emitted);

  if (method_count > 0) {
    emit(
        ctx,
        "static const BebopReflection_MethodDescriptor %s_refl_methods[%u] = {",
        name,
        method_count
    );
    ctx->indent++;
    for (uint32_t i = 0; i < method_count; i++) {
      const bebop_descriptor_method_t* m = bebop_descriptor_def_method_at(def, i);
      const char* mname = bebop_descriptor_method_name(m);
      uint32_t mid = bebop_descriptor_method_id(m);
      bebop_method_type_t mtype = bebop_descriptor_method_type(m);
      const bebop_descriptor_type_t* req = bebop_descriptor_method_request(m);
      const bebop_descriptor_type_t* resp = bebop_descriptor_method_response(m);

      const char* mtype_str;
      switch (mtype) {
        case BEBOP_METHOD_SERVER_STREAM:
          mtype_str = "BEBOP_REFLECTION_METHOD_SERVER_STREAM";
          break;
        case BEBOP_METHOD_CLIENT_STREAM:
          mtype_str = "BEBOP_REFLECTION_METHOD_CLIENT_STREAM";
          break;
        case BEBOP_METHOD_DUPLEX_STREAM:
          mtype_str = "BEBOP_REFLECTION_METHOD_DUPLEX_STREAM";
          break;
        default:
          mtype_str = "BEBOP_REFLECTION_METHOD_UNARY";
          break;
      }

      gen_sb_t req_ref, resp_ref;
      sb_init(&req_ref);
      sb_init(&resp_ref);
      if (req) {
        gen_refl_field_type_ref(&req_ref, ctx, req, name);
      } else {
        sb_puts(&req_ref, "NULL");
      }
      if (resp) {
        gen_refl_field_type_ref(&resp_ref, ctx, resp, name);
      } else {
        sb_puts(&resp_ref, "NULL");
      }

      emit(ctx, "{\"%s\", %s, %s, %u, %s},", mname, req_ref.data, resp_ref.data, mid, mtype_str);
      sb_free(&req_ref);
      sb_free(&resp_ref);
    }
    ctx->indent--;
    emit(ctx, "};");
  }

  emit(ctx, "const BebopReflection_DefinitionDescriptor %s_refl_descriptor = {", name);
  ctx->indent++;
  emit(ctx, ".magic = BEBOP_REFLECTION_MAGIC,");
  emit(ctx, ".kind = BEBOP_REFLECTION_DEF_SERVICE,");
  emit(ctx, ".name = \"%s\",", short_name);
  emit(ctx, ".fqn = \"%s\",", fqn);
  emit(ctx, ".package = \"%s\",", pkg ? pkg : "");
  gen_refl_metadata(
      ctx, name, bebop_descriptor_def_documentation(def), bebop_descriptor_def_decorator_count(def)
  );
  emit(ctx, ".service_def = {");
  ctx->indent++;
  if (method_count > 0) {
    emit(ctx, ".methods = %s_refl_methods,", name);
  } else {
    emit(ctx, ".methods = NULL,");
  }
  emit(ctx, ".n_methods = %u,", method_count);
  ctx->indent--;
  emit(ctx, "},");
  ctx->indent--;
  emit(ctx, "};");
  emit_nl(ctx);
}

static void gen_reflection(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  gen_definition_iterator_t iterator;
  gen_definition_iterator_init(&iterator, def);
  const bebop_descriptor_def_t* d;
  while ((d = gen_definition_next(&iterator)) != NULL) {
    bebop_def_kind_t kind = bebop_descriptor_def_kind(d);
    switch (kind) {
      case BEBOP_DEF_ENUM:
        gen_refl_enum(ctx, d);
        break;
      case BEBOP_DEF_STRUCT:
        gen_refl_struct_or_message(ctx, d, false);
        break;
      case BEBOP_DEF_MESSAGE:
        gen_refl_struct_or_message(ctx, d, true);
        break;
      case BEBOP_DEF_UNION:
        gen_refl_union(ctx, d);
        break;
      case BEBOP_DEF_SERVICE:
        gen_refl_service(ctx, d);
        break;
      default:
        break;
    }
  }
}

static void gen_reflection_decl(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  gen_definition_iterator_t iterator;
  gen_definition_iterator_init(&iterator, def);
  const bebop_descriptor_def_t* d;
  while ((d = gen_definition_next(&iterator)) != NULL) {
    bebop_def_kind_t kind = bebop_descriptor_def_kind(d);
    if (kind == BEBOP_DEF_CONST || kind == BEBOP_DEF_DECORATOR) {
      continue;
    }
    const char* name = type_name(ctx, bebop_descriptor_def_fqn(d));
    emit(ctx, "extern const BebopReflection_DefinitionDescriptor %s_refl_descriptor;", name);
    if (kind == BEBOP_DEF_STRUCT || kind == BEBOP_DEF_MESSAGE || kind == BEBOP_DEF_UNION) {
      emit(ctx, "extern const Bebop_TypeInfo %s_type_info;", name);
    }
  }
}

static void gen_type_info(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    return;
  }

  const char* fqn = bebop_descriptor_def_fqn(def);
  const char* name = type_name(ctx, fqn);

  emit(ctx, "const Bebop_TypeInfo %s_type_info = {", name);
  ctx->indent++;
  emit(ctx, ".type_fqn = \"%s\",", fqn);
  emit(ctx, ".prefix = NULL,");
  emit(ctx, ".size_fn = (Bebop_SizeFn)%s_encoded_size,", name);
  emit(ctx, ".encode_fn = (Bebop_EncodeFn)%s_encode,", name);
  emit(ctx, ".decode_fn = (Bebop_DecodeFn)%s_decode_reader,", name);
  ctx->indent--;
  emit(ctx, "};");
  emit_nl(ctx);
}

static void gen_container_typedef(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  gen_definition_iterator_t iterator;
  gen_definition_iterator_init(&iterator, def);
  const bebop_descriptor_def_t* d;
  while ((d = gen_definition_next(&iterator)) != NULL) {
    emit_container_types_for_def(ctx, d);
  }
}

typedef struct {
  const bebop_descriptor_type_t* type;
  char access[GEN_PATH_SIZE];
  int state;
  int loop_var;
  bool is_ptr;
} size_work_t;

static void gen_size_type_ex(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* access, bool is_ptr
)
{
  size_work_t stack[GEN_STACK_DEPTH];
  int top = 0;

  stack[top++] = (size_work_t) {type, "", 0, ctx->loop_depth, is_ptr};
  snprintf(stack[0].access, GEN_PATH_SIZE, "%s", access);

  while (top > 0) {
    size_work_t* w = &stack[top - 1];
    bebop_type_kind_t kind = bebop_descriptor_type_kind(w->type);

    if (w->state == 0) {
      const type_info_t* ti = type_info(kind);
      if (ti && ti->size_macro) {
        emit(ctx, "size += %s;", ti->size_macro);
        top--;
        continue;
      }
      if (kind == BEBOP_TYPE_STRING) {
        emit(ctx, "size += BEBOP_WIRE_SIZE_LEN + %s.length + BEBOP_WIRE_SIZE_NUL;", w->access);
        top--;
        continue;
      }
      if (kind == BEBOP_TYPE_DEFINED) {
        if (type_is_enum(ctx, w->type)) {
          bebop_type_kind_t base = enum_base_type(ctx, w->type);
          const type_info_t* bti = type_info(base);
          emit(ctx, "size += %s;", bti ? bti->size_macro : "4");
        } else if (w->is_ptr) {
          emit(
              ctx,
              "size += %s_encoded_size(%s);",
              type_name(ctx, bebop_descriptor_type_fqn(w->type)),
              w->access
          );
        } else {
          emit(
              ctx,
              "size += %s_encoded_size(&%s);",
              type_name(ctx, bebop_descriptor_type_fqn(w->type)),
              w->access
          );
        }
        top--;
        continue;
      }
      if (kind == BEBOP_TYPE_ARRAY) {
        const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(w->type);
        bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
        emit(ctx, "size += BEBOP_WIRE_SIZE_LEN;");
        const type_info_t* eti = type_info(ek);
        if (eti && eti->size_macro) {
          emit(ctx, "size += %s.length * %s;", w->access, eti->size_macro);
          top--;
          continue;
        }
        if (ek == BEBOP_TYPE_STRING) {
          emit(
              ctx,
              "for (size_t _i%d = 0; _i%d < %s.length; _i%d++) {",
              w->loop_var,
              w->loop_var,
              w->access,
              w->loop_var
          );
          ctx->indent++;
          emit(
              ctx,
              "size += BEBOP_WIRE_SIZE_LEN + %s.data[_i%d].length + " "BEBOP_WIRE_SIZE_NUL;",
              w->access,
              w->loop_var
          );
          ctx->indent--;
          emit(ctx, "}");
          top--;
          continue;
        }
        emit(
            ctx,
            "for (size_t _i%d = 0; _i%d < %s.length; _i%d++) {",
            w->loop_var,
            w->loop_var,
            w->access,
            w->loop_var
        );
        ctx->indent++;
        w->state = 1;
        if (gen_stack_ok(top, 1)) {
          size_work_t child = {elem, "", 0, w->loop_var + 1, false};
          if (fixed_array_record(ctx, elem)) {
            snprintf(child.access, GEN_PATH_SIZE, "%s.data[_i%d].data", w->access, w->loop_var);
          } else {
            snprintf(child.access, GEN_PATH_SIZE, "%s.data[_i%d]", w->access, w->loop_var);
          }
          stack[top++] = child;
        }
        continue;
      }
      if (kind == BEBOP_TYPE_FIXED_ARRAY) {
        const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(w->type);
        bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
        uint32_t count = bebop_descriptor_type_fixed_size(w->type);
        const type_info_t* eti = type_info(ek);
        if (eti && eti->size_macro) {
          emit(ctx, "size += %u * %s;", count, eti->size_macro);
          top--;
          continue;
        }
        emit(
            ctx,
            "for (size_t _i%d = 0; _i%d < BEBOP_ARRAY_COUNT(%s); _i%d++) {",
            w->loop_var,
            w->loop_var,
            w->access,
            w->loop_var
        );
        ctx->indent++;
        w->state = 1;
        if (gen_stack_ok(top, 1)) {
          size_work_t child = {elem, "", 0, w->loop_var + 1, false};
          snprintf(child.access, GEN_PATH_SIZE, "%s[_i%d]", w->access, w->loop_var);
          stack[top++] = child;
        }
        continue;
      }
      if (kind == BEBOP_TYPE_MAP) {
        char key_type[256], val_type[256];
        get_ctype_str(ctx, bebop_descriptor_type_key(w->type), key_type, sizeof(key_type));
        map_value_ctype(ctx, bebop_descriptor_type_value(w->type), val_type, sizeof(val_type));

        emit(ctx, "size += BEBOP_WIRE_SIZE_LEN;");
        emit(ctx, "{");
        ctx->indent++;
        emit(ctx, "Bebop_MapIter _mit%d;", w->loop_var);
        emit(ctx, "bebop_map_iter_init(&_mit%d, &%s);", w->loop_var, w->access);
        emit(ctx, "void *_mk%d, *_mv%d;", w->loop_var, w->loop_var);
        emit(
            ctx,
            "while (bebop_map_iter_next(&_mit%d, &_mk%d, &_mv%d)) {",
            w->loop_var,
            w->loop_var,
            w->loop_var
        );
        ctx->indent++;
        w->state = 1;
        if (gen_stack_ok(top, 2)) {
          const bebop_descriptor_type_t* vtype = bebop_descriptor_type_value(w->type);
          bebop_type_kind_t vkind = bebop_descriptor_type_kind(vtype);
          bool val_is_array = (vkind == BEBOP_TYPE_FIXED_ARRAY);
          size_work_t val_work = {vtype, "", 0, w->loop_var + 1, false};
          if (val_is_array) {
            snprintf(val_work.access, GEN_PATH_SIZE, "((%s*)_mv%d)->data", val_type, w->loop_var);
          } else {
            snprintf(val_work.access, GEN_PATH_SIZE, "(*(%s*)_mv%d)", val_type, w->loop_var);
          }
          size_work_t key_work = {
              bebop_descriptor_type_key(w->type), "", 0, w->loop_var + 1, false
          };
          snprintf(key_work.access, GEN_PATH_SIZE, "(*(%s*)_mk%d)", key_type, w->loop_var);
          stack[top++] = val_work;
          stack[top++] = key_work;
        }
        continue;
      }
      top--;
    } else {
      bebop_type_kind_t kind2 = bebop_descriptor_type_kind(w->type);
      ctx->indent--;
      emit(ctx, "}");
      if (kind2 == BEBOP_TYPE_MAP) {
        ctx->indent--;
        emit(ctx, "}");
      }
      top--;
    }
  }
}

static void gen_size_type(gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* access)
{
  gen_size_type_ex(ctx, type, access, false);
}

static void gen_size_struct(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  uint32_t field_count = bebop_descriptor_def_field_count(def);
  uint32_t fixed_size = bebop_descriptor_def_fixed_size(def);

  char macro_name[GEN_PATH_SIZE];
  screaming_name(macro_name, sizeof(macro_name), name);

  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "#define %s_MIN_SIZE %u", macro_name, fixed_size > 0 ? fixed_size : 0);
    emit(ctx, "#define %s_FIXED_SIZE %u", macro_name, fixed_size);
    emit_nl(ctx);
  }

  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE];
  snprintf(fn_name, sizeof(fn_name), "%s_encoded_size", name);
  snprintf(sig, sizeof(sig), "const %s *v", name);
  if (!emit_fn_start_ex(ctx, "BEBOP_WIRE_PURE", "size_t", fn_name, sig)) {
    return;
  }

  ctx->indent++;

  if (fixed_size > 0) {
    emit(ctx, "BEBOP_WIRE_UNUSED(v);");
    emit(ctx, "return %s_FIXED_SIZE;", macro_name);
  } else if (field_count == 0) {
    emit(ctx, "BEBOP_WIRE_UNUSED(v);");
    emit(ctx, "return 0;");
  } else {
    emit(ctx, "size_t size = 0;");
    ctx->loop_depth = 0;
    ctx->encode_fail_label = NULL;
    ctx->encode_label_id = 0;
    for (uint32_t i = 0; i < field_count; i++) {
      const bebop_descriptor_field_t* f = bebop_descriptor_def_field_at(def, i);
      const char* fname = bebop_descriptor_field_name(f);
      char access[GEN_PATH_SIZE];
      snprintf(access, sizeof(access), "v->%s", safe_field_name(fname));
      gen_size_type(ctx, bebop_descriptor_field_type(f), access);
    }
    emit(ctx, "return size;");
  }

  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_size_message(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  const char* name = type_name(ctx, fqn);
  uint32_t field_count = bebop_descriptor_def_field_count(def);

  char macro_name[GEN_PATH_SIZE];
  screaming_name(macro_name, sizeof(macro_name), name);

  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "#define %s_MIN_SIZE (BEBOP_WIRE_SIZE_LEN + BEBOP_WIRE_SIZE_BYTE)", macro_name);
    emit(ctx, "#define %s_FIXED_SIZE 0", macro_name);
    emit_nl(ctx);
  }

  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE];
  snprintf(fn_name, sizeof(fn_name), "%s_encoded_size", name);
  snprintf(sig, sizeof(sig), "const %s *v", name);
  if (!emit_fn_start_ex(ctx, "BEBOP_WIRE_PURE", "size_t", fn_name, sig)) {
    return;
  }

  ctx->indent++;

  uint32_t sorted_count;
  message_field_entry_t* sorted = message_fields_by_tag(def, &sorted_count);

  bool has_fields = false;
  for (uint32_t i = 0; i < sorted_count; i++) {
    const bebop_descriptor_field_t* f = sorted[i].field;
    if (!field_is_deprecated(f)) {
      has_fields = true;
      break;
    }
  }

  if (!has_fields) {
    emit(ctx, "BEBOP_WIRE_UNUSED(v);");
    emit(ctx, "return bebop_indexed_message_size(0, NULL, 0);");
    free(sorted);
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);
    return;
  }

  emit(ctx, "size_t size = 0;");
  emit(ctx, "uint8_t tags[%u];", field_count);
  emit(ctx, "uint8_t present = 0;");

  ctx->loop_depth = 0;
  ctx->encode_fail_label = NULL;
  ctx->encode_label_id = 0;
  for (uint32_t i = 0; i < sorted_count; i++) {
    const bebop_descriptor_field_t* f = sorted[i].field;
    if (field_is_deprecated(f)) {
      continue;
    }
    const char* fname = bebop_descriptor_field_name(f);
    const char* safe = safe_field_name(fname);

    emit(ctx, "if (BEBOP_HAS_VALUE(v->%s)) {", safe);
    ctx->indent++;
    emit(ctx, "tags[present++] = %u;", bebop_descriptor_field_index(f));
    char access[GEN_PATH_SIZE];
    snprintf(access, sizeof(access), "BEBOP_VALUE(v->%s)", safe);
    const bebop_descriptor_type_t* ftype = bebop_descriptor_field_type(f);
    if (fixed_array_recursive(ctx, def, ftype)) {
      snprintf(access, sizeof(access), "BEBOP_VALUE(v->%s)->data", safe);
    }
    bool is_ptr = type_is_message_or_union(ctx, ftype);
    gen_size_type_ex(ctx, ftype, access, is_ptr);
    ctx->indent--;
    emit(ctx, "}");
  }

  emit(ctx, "return bebop_indexed_message_size(size, tags, present);");
  free(sorted);
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_size_union(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, fqn));
  uint32_t branch_count = bebop_descriptor_def_branch_count(def);

  char macro_name[GEN_PATH_SIZE];
  screaming_name(macro_name, sizeof(macro_name), name);

  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "#define %s_MIN_SIZE (BEBOP_WIRE_SIZE_LEN + BEBOP_WIRE_SIZE_BYTE)", macro_name);
    emit(ctx, "#define %s_FIXED_SIZE 0", macro_name);
    emit_nl(ctx);
  }

  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE];
  snprintf(fn_name, sizeof(fn_name), "%s_encoded_size", name);
  snprintf(sig, sizeof(sig), "const %s *v", name);
  if (!emit_fn_start_ex(ctx, "BEBOP_WIRE_PURE", "size_t", fn_name, sig)) {
    return;
  }

  ctx->indent++;
  emit(ctx, "size_t size = %s_MIN_SIZE;", macro_name);

  emit(ctx, "switch (v->discriminator) {");
  for (uint32_t i = 0; i < branch_count; i++) {
    const bebop_descriptor_branch_t* b = bebop_descriptor_def_branch_at(def, i);
    const char* bname = branch_name(b);
    if (!bname) {
      continue;
    }
    const char* type_fqn = bebop_descriptor_branch_type_ref_fqn(b);
    if (!type_fqn) {
      type_fqn = bebop_descriptor_branch_inline_fqn(b);
    }

    sb_indent(&ctx->out, ctx->indent);
    sb_union_case(&ctx->out, name, bname);
    sb_putc(&ctx->out, '\n');
    ctx->indent++;
    emit(ctx, "size += %s_encoded_size(&v->%s);", type_name(ctx, type_fqn), branch_lower(b));
    emit(ctx, "break;");
    ctx->indent--;
  }
  emit(ctx, "default:");
  ctx->indent++;
  emit(ctx, "size += v->%s.length;", union_unknown_member(def));
  emit(ctx, "break;");
  ctx->indent--;
  emit(ctx, "}");

  emit(ctx, "return size;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void encode_fail_stmt(const gen_ctx_t* ctx, char* buf, size_t capacity)
{
  if (ctx->encode_fail_label) {
    snprintf(buf, capacity, "goto %s", ctx->encode_fail_label);
  } else {
    snprintf(buf, capacity, "return r");
  }
}

static void encode_overflow_stmt(const gen_ctx_t* ctx, char* buf, size_t capacity)
{
  if (ctx->encode_fail_label) {
    snprintf(buf, capacity, "{ r = BEBOP_RESULT_OVERFLOW; goto %s; }", ctx->encode_fail_label);
  } else {
    snprintf(buf, capacity, "return BEBOP_RESULT_OVERFLOW");
  }
}

static void gen_encode_type_ex(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* access, bool is_ptr
)
{
  size_work_t stack[GEN_STACK_DEPTH];
  int top = 0;
  char ret[48];
  encode_fail_stmt(ctx, ret, sizeof(ret));

  stack[top++] = (size_work_t) {type, "", 0, ctx->loop_depth, is_ptr};
  snprintf(stack[0].access, GEN_PATH_SIZE, "%s", access);

  while (top > 0) {
    size_work_t* w = &stack[top - 1];
    bebop_type_kind_t kind = bebop_descriptor_type_kind(w->type);

    if (w->state == 0) {
      const type_info_t* ti = type_info(kind);
      if ((ti && ti->size > 0) || kind == BEBOP_TYPE_STRING) {
        emit(
            ctx,
            "if (BEBOP_WIRE_UNLIKELY((r = %s(w, %s)) != BEBOP_RESULT_OK)) %s;",
            ti->wire_set,
            w->access,
            ret
        );
        top--;
        continue;
      }
      if (kind == BEBOP_TYPE_DEFINED) {
        if (type_is_enum(ctx, w->type)) {
          bebop_type_kind_t base = enum_base_type(ctx, w->type);
          const type_info_t* bti = type_info(base);
          if (bti) {
            emit(
                ctx,
                "if (BEBOP_WIRE_UNLIKELY((r = %s(w, (%s)%s)) != BEBOP_RESULT_OK)) %s;",
                bti->wire_set,
                bti->ctype,
                w->access,
                ret
            );
          }
        } else if (w->is_ptr) {
          emit(
              ctx,
              "if (BEBOP_WIRE_UNLIKELY((r = %s_encode(w, %s)) != BEBOP_RESULT_OK)) %s;",
              type_name(ctx, bebop_descriptor_type_fqn(w->type)),
              w->access,
              ret
          );
        } else {
          emit(
              ctx,
              "if (BEBOP_WIRE_UNLIKELY((r = %s_encode(w, &%s)) != BEBOP_RESULT_OK)) %s;",
              type_name(ctx, bebop_descriptor_type_fqn(w->type)),
              w->access,
              ret
          );
        }
        top--;
        continue;
      }
      if (kind == BEBOP_TYPE_ARRAY) {
        const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(w->type);
        bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
        const char* bulk = bulk_set(ek);
        if (bulk) {
          emit(
              ctx,
              "if (BEBOP_WIRE_UNLIKELY((r = %s(w, %s.data, %s.length)) != BEBOP_RESULT_OK)) %s;",
              bulk,
              w->access,
              w->access,
              ret
          );
          top--;
          continue;
        }
        emit(ctx,
             "if (BEBOP_WIRE_UNLIKELY((r = bebop_writer_write_u32(w, (uint32_t)%s.length)) != "
             "BEBOP_RESULT_OK)) %s;",
             w->access,
             ret);
        emit(
            ctx,
            "for (size_t _i%d = 0; _i%d < %s.length; _i%d++) {",
            w->loop_var,
            w->loop_var,
            w->access,
            w->loop_var
        );
        ctx->indent++;
        w->state = 1;
        if (gen_stack_ok(top, 1)) {
          size_work_t child = {elem, "", 0, w->loop_var + 1, false};
          if (fixed_array_record(ctx, elem)) {
            snprintf(child.access, GEN_PATH_SIZE, "%s.data[_i%d].data", w->access, w->loop_var);
          } else {
            snprintf(child.access, GEN_PATH_SIZE, "%s.data[_i%d]", w->access, w->loop_var);
          }
          stack[top++] = child;
        }
        continue;
      }
      if (kind == BEBOP_TYPE_FIXED_ARRAY) {
        const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(w->type);
        bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
        uint32_t fa_size = bebop_descriptor_type_fixed_size(w->type);
        const char* bulk = bulk_set_fixed(ek);
        if (bulk) {
          if (w->is_ptr) {
            emit(
                ctx,
                "if (BEBOP_WIRE_UNLIKELY((r = %s(w, %s, %u)) != BEBOP_RESULT_OK)) %s;",
                bulk,
                w->access,
                fa_size,
                ret
            );
          } else {
            emit(
                ctx,
                "if (BEBOP_WIRE_UNLIKELY((r = %s(w, %s, BEBOP_ARRAY_COUNT(%s))) != "
                "BEBOP_RESULT_OK)) " "%s;",
                bulk,
                w->access,
                w->access,
                ret
            );
          }
          top--;
          continue;
        }
        if (w->is_ptr) {
          emit(
              ctx,
              "for (size_t _i%d = 0; _i%d < %u; _i%d++) {",
              w->loop_var,
              w->loop_var,
              fa_size,
              w->loop_var
          );
        } else {
          emit(
              ctx,
              "for (size_t _i%d = 0; _i%d < BEBOP_ARRAY_COUNT(%s); _i%d++) {",
              w->loop_var,
              w->loop_var,
              w->access,
              w->loop_var
          );
        }
        ctx->indent++;
        w->state = 1;
        if (gen_stack_ok(top, 1)) {
          size_work_t child = {elem, "", 0, w->loop_var + 1, false};
          snprintf(child.access, GEN_PATH_SIZE, "%s[_i%d]", w->access, w->loop_var);
          stack[top++] = child;
        }
        continue;
      }
      if (kind == BEBOP_TYPE_MAP) {
        char key_type[256], val_type[256];
        get_ctype_str(ctx, bebop_descriptor_type_key(w->type), key_type, sizeof(key_type));
        map_value_ctype(ctx, bebop_descriptor_type_value(w->type), val_type, sizeof(val_type));

        emit(ctx,
             "if (BEBOP_WIRE_UNLIKELY((r = bebop_writer_write_u32(w, (uint32_t)%s.length)) != "
             "BEBOP_RESULT_OK)) %s;",
             w->access, ret);
        emit(ctx, "{");
        ctx->indent++;
        emit(ctx, "Bebop_MapIter _mit%d;", w->loop_var);
        emit(ctx, "bebop_map_iter_init(&_mit%d, &%s);", w->loop_var, w->access);
        emit(ctx, "void *_mk%d, *_mv%d;", w->loop_var, w->loop_var);
        emit(
            ctx,
            "while (bebop_map_iter_next(&_mit%d, &_mk%d, &_mv%d)) {",
            w->loop_var,
            w->loop_var,
            w->loop_var
        );
        ctx->indent++;
        w->state = 1;
        if (gen_stack_ok(top, 2)) {
          const bebop_descriptor_type_t* vtype = bebop_descriptor_type_value(w->type);
          bebop_type_kind_t vkind = bebop_descriptor_type_kind(vtype);
          bool val_is_array = (vkind == BEBOP_TYPE_FIXED_ARRAY);
          size_work_t val_work = {vtype, "", 0, w->loop_var + 1, false};
          if (val_is_array) {
            snprintf(val_work.access, GEN_PATH_SIZE, "((%s*)_mv%d)->data", val_type, w->loop_var);
          } else {
            snprintf(val_work.access, GEN_PATH_SIZE, "(*(%s*)_mv%d)", val_type, w->loop_var);
          }
          size_work_t key_work = {
              bebop_descriptor_type_key(w->type), "", 0, w->loop_var + 1, false
          };
          snprintf(key_work.access, GEN_PATH_SIZE, "(*(%s*)_mk%d)", key_type, w->loop_var);
          stack[top++] = val_work;
          stack[top++] = key_work;
        }
        continue;
      }
      top--;
    } else {
      bebop_type_kind_t kind2 = bebop_descriptor_type_kind(w->type);
      ctx->indent--;
      emit(ctx, "}");
      if (kind2 == BEBOP_TYPE_MAP) {
        ctx->indent--;
        emit(ctx, "}");
      }
      top--;
    }
  }
}

static void gen_encode_type(gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* access)
{
  gen_encode_type_ex(ctx, type, access, false);
}

static bool def_has_view_index(const bebop_descriptor_def_t* def)
{
  uint64_t id[2];
  return bebop_descriptor_def_view_index_id(def, id);
}

static bool def_has_fixed_wire_size(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  if (bebop_descriptor_def_kind(def) != BEBOP_DEF_STRUCT) {
    return false;
  }
  if (bebop_descriptor_def_fixed_size(def) != 0) {
    return true;
  }
  const uint32_t count = bebop_descriptor_def_field_count(def);
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_field_t* field = bebop_descriptor_def_field_at(def, i);
    if (!type_has_zero_wire_size(ctx, bebop_descriptor_field_type(field))) {
      return false;
    }
  }
  return true;
}

static bool def_has_view_cursor(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  return def_has_view_index(def) && !def_has_fixed_wire_size(ctx, def);
}

static bool type_has_view_index(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  switch (bebop_descriptor_type_kind(type)) {
    case BEBOP_TYPE_DEFINED: {
      const bebop_descriptor_def_t* def = find_def(ctx, bebop_descriptor_type_fqn(type));
      return def_has_view_cursor(ctx, def);
    }
    case BEBOP_TYPE_ARRAY:
    case BEBOP_TYPE_FIXED_ARRAY: {
      const bebop_descriptor_type_t* element = bebop_descriptor_type_element(type);
      return view_fixed_wire_size(ctx, element) == 0 && !type_has_zero_wire_size(ctx, element);
    }
    case BEBOP_TYPE_MAP:
      return true;
    default:
      return false;
  }
}

static uint32_t map_index_stride(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  if (bebop_descriptor_type_kind(type) != BEBOP_TYPE_MAP) {
    return 0;
  }
  const bebop_descriptor_type_t* key = bebop_descriptor_type_key(type);
  bebop_type_kind_t kind = bebop_descriptor_type_kind(key);
  if (type_is_enum(ctx, key)) {
    kind = enum_base_type(ctx, key);
  }
  if (kind != BEBOP_TYPE_INT32 && kind != BEBOP_TYPE_UINT32) {
    return 0;
  }
  const bebop_descriptor_type_t* value = bebop_descriptor_type_value(type);
  const uint32_t size = view_fixed_wire_size(ctx, value);
  if ((size == 0 && !type_has_zero_wire_size(ctx, value)) || size > UINT32_MAX - 4u) {
    return 0;
  }
  return size + 4u;
}

static bool map_index_word_value(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (type_is_enum(ctx, type)) {
    kind = enum_base_type(ctx, type);
  }
  return kind == BEBOP_TYPE_UINT32 || kind == BEBOP_TYPE_INT32 || kind == BEBOP_TYPE_FLOAT32;
}

static void gen_encode_indexed_type(
    gen_ctx_t* ctx,
    const bebop_descriptor_type_t* type,
    const char* access,
    bool is_ptr,
    const char* child
)
{
  if (!type_has_view_index(ctx, type)) {
    gen_encode_type_ex(ctx, type, access, is_ptr);
    return;
  }
  char outer_fail[48];
  char outer_overflow[64];
  encode_fail_stmt(ctx, outer_fail, sizeof(outer_fail));
  encode_overflow_stmt(ctx, outer_overflow, sizeof(outer_overflow));
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (kind == BEBOP_TYPE_DEFINED) {
    const char* name = type_name(ctx, bebop_descriptor_type_fqn(type));
    const char* address = "&";
    if (is_ptr) {
      address = "";
    }
    emit(ctx, "if ((r = %s_write_indexed(w, %s%s, index, &%s)) != BEBOP_RESULT_OK) %s;",
         name, address, access, child, outer_fail);
    return;
  }

  emit(ctx, "{");
  ctx->indent++;
  const int depth = ctx->loop_depth++;
  char loop[32];
  char order[32];
  char count[32];
  char block[32];
  char nested[32];
  char map_label[32];
  char inner_fail[48];
  snprintf(loop, sizeof(loop), "_index_row%d", depth);
  snprintf(order, sizeof(order), "_map_order%d", depth);
  snprintf(count, sizeof(count), "_index_count%d", depth);
  snprintf(block, sizeof(block), "_index_block%d", depth);
  snprintf(nested, sizeof(nested), "_value_index%d", depth);
  const bebop_descriptor_type_t* element = bebop_descriptor_type_element(type);
  const bool fences = map_index_stride(ctx, type) != 0;
  bool leaf_map = false;
  const char* block_kind;
  const char* prev_fail_label = ctx->encode_fail_label;
  if (kind == BEBOP_TYPE_MAP) {
    block_kind = "BEBOP_VIEW_INDEX_MAP_ENTRIES";
    if (fences) {
      block_kind = "BEBOP_VIEW_INDEX_FENCES";
    }
    const bebop_descriptor_type_t* key = bebop_descriptor_type_key(type);
    element = bebop_descriptor_type_value(type);
    leaf_map = !type_has_view_index(ctx, element);
    if (!fences && leaf_map) {
      block_kind = "BEBOP_VIEW_INDEX_OFFSETS";
    }
    const char* key_kind = map_key(bebop_descriptor_type_kind(key));
    if (type_is_enum(ctx, key)) {
      key_kind = map_key(enum_base_type(ctx, key));
    }
    if (!key_kind) {
      ctx->error = "unsupported map key type";
      return;
    }
    emit(ctx, "if (%s.length >= UINT32_MAX) %s;", access, outer_overflow);
    emit(ctx, "Bebop_ViewIndexMapOrder %s;", order);
    emit(ctx, "if ((r = bebop_view_index_sort_map(index, &%s, %s, &%s)) != BEBOP_RESULT_OK) %s;",
         access, key_kind, order, outer_fail);
    snprintf(map_label, sizeof(map_label), "_map_done%u", ctx->encode_label_id++);
    ctx->encode_fail_label = map_label;
    encode_fail_stmt(ctx, inner_fail, sizeof(inner_fail));
    emit(ctx, "const size_t %s = %s.count;", count, order);
    emit(ctx, "if ((r = bebop_writer_write_u32(w, (uint32_t)%s)) != BEBOP_RESULT_OK) %s;",
         count, inner_fail);
  } else {
    encode_fail_stmt(ctx, inner_fail, sizeof(inner_fail));
    block_kind = "BEBOP_VIEW_INDEX_OFFSETS";
    if (type_has_view_index(ctx, element)) {
      block_kind = "BEBOP_VIEW_INDEX_RECORDS";
    }
    if (kind == BEBOP_TYPE_ARRAY) {
      emit(ctx, "const size_t %s = %s.length;", count, access);
      emit(ctx, "if (%s >= UINT32_MAX) %s;", count, outer_overflow);
      emit(ctx, "if ((r = bebop_writer_write_u32(w, (uint32_t)%s)) != BEBOP_RESULT_OK) %s;",
           count, inner_fail);
    } else {
      const uint32_t fixed_count = bebop_descriptor_type_fixed_size(type);
      emit(ctx, "const size_t %s = %u;", count, fixed_count);
      if (fixed_count >= UINT32_MAX) {
        emit(ctx, "%s;", outer_overflow);
      }
    }
  }
  emit(ctx, "Bebop_ViewIndexReservation %s;", block);
  char slots[64];
  if (fences) {
    snprintf(slots, sizeof(slots), "(size_t)(((uint64_t)%s + 7) / 8)", count);
  } else {
    snprintf(slots, sizeof(slots), "%s + 1", count);
  }
  emit(ctx, "if ((r = bebop_view_index_reserve(index, %s, %s, &%s)) != BEBOP_RESULT_OK) %s;",
       block_kind, slots, block, inner_fail);
  if (fences && map_index_word_value(ctx, element)) {
    const bebop_descriptor_type_t* key = bebop_descriptor_type_key(type);
    bebop_type_kind_t key_kind = bebop_descriptor_type_kind(key);
    if (type_is_enum(ctx, key)) {
      key_kind = enum_base_type(ctx, key);
    }
    const char* sign = "0";
    if (key_kind == BEBOP_TYPE_INT32) {
      sign = "UINT32_C(0x80000000)";
    }
    emit(ctx, "r = bebop_view_index_write_map_u32(index, &%s, &%s, %s);", order, block, sign);
    emit(ctx, "%s:", map_label);
    emit(ctx, "bebop_view_index_release_map(index, &%s);", order);
    ctx->encode_fail_label = prev_fail_label;
    emit(ctx, "if (r != BEBOP_RESULT_OK) %s;", outer_fail);
    emit(ctx, "%s = %s.offset;", child, block);
    ctx->loop_depth--;
    ctx->indent--;
    emit(ctx, "}");
    return;
  }
  emit(ctx, "for (size_t %s = 0; %s < %s; ++%s) {", loop, loop, count, loop);
  ctx->indent++;
  char element_access[GEN_PATH_SIZE];
  if (kind == BEBOP_TYPE_MAP) {
    const bebop_descriptor_type_t* key = bebop_descriptor_type_key(type);
    char key_type[128];
    char value_type[128];
    char key_access[GEN_PATH_SIZE];
    get_ctype_str(ctx, key, key_type, sizeof(key_type));
    map_value_ctype(ctx, element, value_type, sizeof(value_type));
    snprintf(key_access, sizeof(key_access), "(*(%s*)%s.entries[%s].key)", key_type, order, loop);
    if (bebop_descriptor_type_kind(element) == BEBOP_TYPE_FIXED_ARRAY) {
      snprintf(element_access, sizeof(element_access), "((%s*)%s.entries[%s].value)->data", value_type, order, loop);
    } else {
      snprintf(element_access, sizeof(element_access), "(*(%s*)%s.entries[%s].value)", value_type, order, loop);
    }
    if (fences) {
      bebop_type_kind_t base = bebop_descriptor_type_kind(key);
      if (type_is_enum(ctx, key)) {
        base = enum_base_type(ctx, key);
      }
      const char* sign = "";
      if (base == BEBOP_TYPE_INT32) {
        sign = " ^ UINT32_C(0x80000000)";
      }
      emit(ctx, "if (%s %% 8 == 0) {", loop);
      ctx->indent++;
      emit(ctx, "uint32_t fence = (uint32_t)%s%s;", key_access, sign);
      emit(ctx, "if ((r = bebop_view_index_set(index, &%s, %s / 8, 0, fence)) != BEBOP_RESULT_OK) %s;",
           block, loop, inner_fail);
      ctx->indent--;
      emit(ctx, "}");
      gen_encode_type(ctx, key, key_access);
    } else {
      emit(ctx, "uint32_t _key_offset%d;", depth);
      emit(ctx, "if ((r = bebop_view_index_position(index, &_key_offset%d)) != BEBOP_RESULT_OK) %s;",
           depth, inner_fail);
      gen_encode_type(ctx, key, key_access);
      emit(ctx, "if ((r = bebop_view_index_set(index, &%s, %s, 0, _key_offset%d)) != BEBOP_RESULT_OK) %s;",
           block, loop, depth, inner_fail);
    }
  } else if (kind == BEBOP_TYPE_ARRAY && fixed_array_record(ctx, element)) {
    snprintf(element_access, sizeof(element_access), "%s.data[%s].data", access, loop);
  } else if (kind == BEBOP_TYPE_ARRAY) {
    snprintf(element_access, sizeof(element_access), "%s.data[%s]", access, loop);
  } else {
    snprintf(element_access, sizeof(element_access), "%s[%s]", access, loop);
  }
  if (fences || leaf_map) {
    gen_encode_type(ctx, element, element_access);
  } else {
    emit(ctx, "uint32_t _value_offset%d;", depth);
    emit(ctx, "uint32_t %s = BEBOP_VIEW_INDEX_NONE;", nested);
    emit(ctx, "if ((r = bebop_view_index_position(index, &_value_offset%d)) != BEBOP_RESULT_OK) %s;",
         depth, inner_fail);
    gen_encode_indexed_type(ctx, element, element_access, false, nested);
    if (kind == BEBOP_TYPE_MAP) {
      emit(ctx, "if ((r = bebop_view_index_set(index, &%s, %s, 1, _value_offset%d)) != BEBOP_RESULT_OK) %s;",
           block, loop, depth, inner_fail);
      emit(ctx, "if ((r = bebop_view_index_set_child(index, &%s, %s, 2, %s)) != BEBOP_RESULT_OK) %s;",
           block, loop, nested, inner_fail);
    } else {
      emit(ctx, "if ((r = bebop_view_index_set_entry(index, &%s, %s, _value_offset%d, %s)) != BEBOP_RESULT_OK) %s;",
           block, loop, depth, nested, inner_fail);
    }
  }
  ctx->indent--;
  emit(ctx, "}");
  if (kind == BEBOP_TYPE_MAP) {
    emit(ctx, "r = BEBOP_RESULT_OK;");
    emit(ctx, "%s:", map_label);
    emit(ctx, "bebop_view_index_release_map(index, &%s);", order);
    ctx->encode_fail_label = prev_fail_label;
    emit(ctx, "if (r != BEBOP_RESULT_OK) %s;", outer_fail);
  }
  if (!fences) {
    emit(ctx, "uint32_t end_offset;");
    emit(ctx, "if ((r = bebop_view_index_position(index, &end_offset)) != BEBOP_RESULT_OK) %s;",
         outer_fail);
    emit(ctx, "if ((r = bebop_view_index_set(index, &%s, %s, 0, end_offset)) != BEBOP_RESULT_OK) %s;",
         block, count, outer_fail);
  }
  emit(ctx, "%s = %s.offset;", child, block);
  ctx->loop_depth--;
  ctx->indent--;
  emit(ctx, "}");
}

static void gen_encode_indexed_field(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* access, bool is_ptr, uint32_t slot
)
{
  emit(ctx, "{");
  ctx->indent++;
  emit(ctx, "uint32_t field_offset;");
  emit(ctx, "uint32_t field_index = BEBOP_VIEW_INDEX_NONE;");
  emit(ctx, "if ((r = bebop_view_index_position(index, &field_offset)) != BEBOP_RESULT_OK) return r;");
  gen_encode_indexed_type(ctx, type, access, is_ptr, "field_index");
  emit(ctx, "if ((r = bebop_view_index_set_entry(index, &record, %u, field_offset, field_index)) != BEBOP_RESULT_OK) return r;", slot);
  ctx->indent--;
  emit(ctx, "}");
}

static bool gen_encode_record_begin(gen_ctx_t* ctx, const char* name, bool indexed)
{
  char fn_name[GEN_PATH_SIZE], signature[GEN_PATH_SIZE];
  if (indexed) {
    snprintf(fn_name, sizeof(fn_name), "%s_write_indexed", name);
    snprintf(signature, sizeof(signature),
             "Bebop_Writer *w, const %s *v, Bebop_ViewIndexBuilder *index, uint32_t *root", name);
    if (ctx->emit_mode == GEN_EMIT_DECL) {
      emit(ctx, "#ifdef BEBOP_WIRE_GENERATED_IMPLEMENTATION");
      emit_fn_start_ex(ctx, NULL, "Bebop_Result", fn_name, signature);
      emit(ctx, "#endif");
      return false;
    }
    return emit_fn_start_ex(ctx, NULL, "Bebop_Result", fn_name, signature);
  }
  snprintf(fn_name, sizeof(fn_name), "%s_encode", name);
  snprintf(signature, sizeof(signature), "Bebop_Writer *w, const %s *v", name);
  return emit_fn_start_ex(ctx, "BEBOP_WIRE_HOT", "Bebop_Result", fn_name, signature);
}

static void gen_index_record_begin(gen_ctx_t* ctx, uint32_t count)
{
  emit(ctx, "Bebop_ViewIndexReservation record;");
  emit(ctx, "if ((r = bebop_view_index_reserve(index, BEBOP_VIEW_INDEX_RECORDS, %u, &record)) != BEBOP_RESULT_OK) return r;", count + 1);
}

static void gen_index_record_end(gen_ctx_t* ctx, uint32_t count)
{
  emit(ctx, "uint32_t record_end;");
  emit(ctx, "if ((r = bebop_view_index_position(index, &record_end)) != BEBOP_RESULT_OK) return r;");
  emit(ctx, "if ((r = bebop_view_index_set(index, &record, %u, 0, record_end)) != BEBOP_RESULT_OK) return r;", count);
  emit(ctx, "*root = record.offset;");
}

static uint32_t wire_copy_size(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (kind == BEBOP_TYPE_FIXED_ARRAY) {
    const bebop_descriptor_type_t* element = bebop_descriptor_type_element(type);
    kind = bebop_descriptor_type_kind(element);
    if (kind == BEBOP_TYPE_BOOL || kind == BEBOP_TYPE_DURATION) {
      return 0;
    }
    if (type_is_enum(ctx, element)) {
      kind = enum_base_type(ctx, element);
    }
    const type_info_t* info = type_info(kind);
    if (!info || info->size == 0) {
      return 0;
    }
    return view_fixed_wire_size(ctx, type);
  }
  if (type_is_enum(ctx, type)) {
    kind = enum_base_type(ctx, type);
  }
  const type_info_t* info = type_info(kind);
  if (!info) {
    return 0;
  }
  return info->size;
}

static void gen_decode_type(gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* target);

static uint32_t gen_wire_field_run(
    gen_ctx_t* ctx, const bebop_descriptor_def_t* def, uint32_t first, bool decode
)
{
  const bebop_descriptor_field_t* field = bebop_descriptor_def_field_at(def, first);
  size_t size = wire_copy_size(ctx, bebop_descriptor_field_type(field));
  if (size == 0) {
    return first;
  }
  const uint32_t field_count = bebop_descriptor_def_field_count(def);
  uint32_t end = first + 1;
  while (end < field_count) {
    field = bebop_descriptor_def_field_at(def, end);
    const uint32_t width = wire_copy_size(ctx, bebop_descriptor_field_type(field));
    if (width == 0 || width > SIZE_MAX - size) {
      break;
    }
    size += width;
    end++;
  }
  if (end == first + 1) {
    return first;
  }

  emit(ctx, "#if BEBOP_WIRE_ASSUME_LE");
  if (decode) {
    emit(ctx, "if (BEBOP_WIRE_LIKELY(rd && %zu <= (size_t)(rd->end - rd->current))) {", size);
  } else {
    emit(ctx, "{");
  }
  ctx->indent++;
  if (decode) {
    emit(ctx, "const uint8_t *input = rd->current;");
  } else {
    emit(ctx, "uint8_t *output;");
    emit(ctx, "r = bebop_wire_writer_take(w, %zu, &output);", size);
    emit(ctx, "if (BEBOP_WIRE_UNLIKELY(r != BEBOP_RESULT_OK)) return r;");
  }
  size_t offset = 0;
  for (uint32_t i = first; i < end; i++) {
    field = bebop_descriptor_def_field_at(def, i);
    const bebop_descriptor_type_t* type = bebop_descriptor_field_type(field);
    const char* name = safe_field_name(bebop_descriptor_field_name(field));
    const uint32_t width = wire_copy_size(ctx, type);
    const bool is_bool = bebop_descriptor_type_kind(type) == BEBOP_TYPE_BOOL;
    if (decode && is_bool) {
      emit(ctx, "*BEBOP_WIRE_MUTPTR(bool, &v->%s) = input[%zu] != 0;", name, offset);
    } else if (decode) {
      emit(ctx, "memcpy(BEBOP_WIRE_MUTPTR(void, &v->%s), input + %zu, %u);", name, offset, width);
    } else if (is_bool) {
      emit(ctx, "output[%zu] = v->%s;", offset, name);
    } else {
      emit(ctx, "memcpy(output + %zu, &v->%s, %u);", offset, name, width);
    }
    offset += width;
  }
  if (decode) {
    emit(ctx, "rd->current += %zu;", size);
    ctx->indent--;
    emit(ctx, "} else");
    emit(ctx, "#endif");
    emit(ctx, "{");
    ctx->indent++;
  } else {
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "#else");
  }
  for (uint32_t i = first; i < end; i++) {
    field = bebop_descriptor_def_field_at(def, i);
    char access[GEN_PATH_SIZE];
    snprintf(access, sizeof(access), "v->%s", safe_field_name(bebop_descriptor_field_name(field)));
    if (decode) {
      gen_decode_type(ctx, bebop_descriptor_field_type(field), access);
    } else {
      gen_encode_type(ctx, bebop_descriptor_field_type(field), access);
    }
  }
  if (decode) {
    ctx->indent--;
    emit(ctx, "}");
  } else {
    emit(ctx, "#endif");
  }
  return end;
}

static void gen_encode_struct(gen_ctx_t* ctx, const bebop_descriptor_def_t* def, bool indexed)
{
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  uint32_t field_count = bebop_descriptor_def_field_count(def);

  if (!gen_encode_record_begin(ctx, name, indexed)) {
    return;
  }

  ctx->indent++;

  if (indexed && def_has_fixed_wire_size(ctx, def)) {
    emit(ctx, "BEBOP_WIRE_UNUSED(index);");
    emit(ctx, "*root = BEBOP_VIEW_INDEX_NONE;");
    emit(ctx, "return %s_encode(w, v);", name);
  } else if (field_count == 0) {
    emit(ctx, "BEBOP_WIRE_UNUSED(w); BEBOP_WIRE_UNUSED(v);");
    emit(ctx, "return BEBOP_RESULT_OK;");
  } else {
    if (!indexed) {
      emit(ctx, "// @@bebop_insertion_point(encode_start:%s)", name);
    }
    emit(ctx, "Bebop_Result r;");
    if (indexed) {
      gen_index_record_begin(ctx, field_count);
    }
    ctx->loop_depth = 0;
    ctx->encode_fail_label = NULL;
    ctx->encode_label_id = 0;
    for (uint32_t i = 0; i < field_count; i++) {
      if (!indexed) {
        const uint32_t end = gen_wire_field_run(ctx, def, i, false);
        if (end != i) {
          i = end - 1;
          continue;
        }
      }
      const bebop_descriptor_field_t* f = bebop_descriptor_def_field_at(def, i);
      const char* fname = bebop_descriptor_field_name(f);
      char access[GEN_PATH_SIZE];
      snprintf(access, sizeof(access), "v->%s", safe_field_name(fname));
      if (indexed) {
        gen_encode_indexed_field(ctx, bebop_descriptor_field_type(f), access, false, i);
      } else {
        gen_encode_type(ctx, bebop_descriptor_field_type(f), access);
      }
    }
    if (indexed) {
      gen_index_record_end(ctx, field_count);
    } else {
      emit(ctx, "// @@bebop_insertion_point(encode_end:%s)", name);
    }
    emit(ctx, "return BEBOP_RESULT_OK;");
  }

  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_encode_message(gen_ctx_t* ctx, const bebop_descriptor_def_t* def, bool indexed)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, fqn));
  uint32_t field_count = bebop_descriptor_def_field_count(def);

  if (!gen_encode_record_begin(ctx, name, indexed)) {
    return;
  }

  ctx->indent++;
  uint32_t sorted_count;
  message_field_entry_t* sorted = message_fields_by_tag(def, &sorted_count);
  bool has_fields = false;
  for (uint32_t i = 0; i < sorted_count; i++) {
    if (!field_is_deprecated(sorted[i].field)) {
      has_fields = true;
      break;
    }
  }
  if (!has_fields) {
    emit(ctx, "BEBOP_WIRE_UNUSED(v);");
  }
  if (!indexed) {
    emit(ctx, "// @@bebop_insertion_point(encode_start:%s)", name);
  }
  emit(ctx, "Bebop_Result r;");
  emit(ctx, "size_t len_pos;");
  emit(
      ctx,
      "if (BEBOP_WIRE_UNLIKELY((r = bebop_writer_begin_length(w, &len_pos)) != BEBOP_RESULT_OK)) "
      "return r;"
  );
  emit(ctx, "size_t start = bebop_writer_length(w);");
  if (indexed) {
    gen_index_record_begin(ctx, field_count);
  }
  if (has_fields) {
    emit(ctx, "uint8_t tags[%u];", field_count);
    emit(ctx, "uint32_t offsets[%u];", field_count);
    emit(ctx, "uint8_t present = 0;");
    emit_nl(ctx);
  }
  ctx->loop_depth = 0;
  ctx->encode_fail_label = NULL;
  ctx->encode_label_id = 0;
  for (uint32_t i = 0; i < sorted_count; i++) {
    const bebop_descriptor_field_t* f = sorted[i].field;
    if (field_is_deprecated(f)) {
      continue;
    }
    const char* fname = bebop_descriptor_field_name(f);
    const char* safe = safe_field_name(fname);

    emit(ctx, "if (BEBOP_HAS_VALUE(v->%s)) {", safe);
    ctx->indent++;
    emit(ctx, "size_t offset = bebop_writer_length(w) - start;");
    emit(ctx, "if (BEBOP_WIRE_UNLIKELY(offset > UINT32_MAX)) return BEBOP_RESULT_OVERFLOW;");
    emit(ctx, "tags[present] = %u;", bebop_descriptor_field_index(f));
    emit(ctx, "offsets[present++] = (uint32_t)offset;");
    char access[GEN_PATH_SIZE];
    snprintf(access, sizeof(access), "BEBOP_VALUE(v->%s)", safe);
    const bebop_descriptor_type_t* ftype = bebop_descriptor_field_type(f);
    if (fixed_array_recursive(ctx, def, ftype)) {
      snprintf(access, sizeof(access), "BEBOP_VALUE(v->%s)->data", safe);
    }
    bool is_ptr = type_is_message_or_union(ctx, ftype);
    if (indexed) {
      gen_encode_indexed_field(ctx, ftype, access, is_ptr, i);
    } else {
      gen_encode_type_ex(ctx, ftype, access, is_ptr);
    }
    ctx->indent--;
    emit(ctx, "}");
  }

  if (indexed) {
    gen_index_record_end(ctx, field_count);
  } else {
    emit(ctx, "// @@bebop_insertion_point(encode_end:%s)", name);
  }
  if (has_fields) {
    emit(
        ctx, "return bebop_writer_end_indexed_message(w, len_pos, start, tags, offsets, present);"
    );
  } else {
    emit(ctx, "return bebop_writer_end_indexed_message(w, len_pos, start, NULL, NULL, 0);");
  }

  free(sorted);

  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_encode_union(gen_ctx_t* ctx, const bebop_descriptor_def_t* def, bool indexed)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, fqn));
  uint32_t branch_count = bebop_descriptor_def_branch_count(def);

  if (!gen_encode_record_begin(ctx, name, indexed)) {
    return;
  }

  ctx->indent++;
  ctx->encode_fail_label = NULL;
  ctx->encode_label_id = 0;
  if (!indexed) {
    emit(ctx, "// @@bebop_insertion_point(encode_start:%s)", name);
  }
  emit(ctx, "Bebop_Result r;");
  emit(ctx, "size_t len_pos;");
  emit(
      ctx,
      "if (BEBOP_WIRE_UNLIKELY((r = bebop_writer_begin_length(w, &len_pos)) != BEBOP_RESULT_OK)) "
      "return r;"
  );
  emit(ctx, "size_t start = bebop_writer_length(w);");
  emit_nl(ctx);
  emit(ctx, "if (BEBOP_WIRE_UNLIKELY((r = bebop_writer_write_byte(w, (uint8_t)v->discriminator)) != "
              "BEBOP_RESULT_OK)) return r;");
  if (indexed) {
    gen_index_record_begin(ctx, 1);
    emit(ctx, "uint32_t value_offset;");
    emit(ctx, "uint32_t value_index = BEBOP_VIEW_INDEX_NONE;");
    emit(ctx, "if ((r = bebop_view_index_position(index, &value_offset)) != BEBOP_RESULT_OK) return r;");
  }
  emit_nl(ctx);

  emit(ctx, "switch (v->discriminator) {");
  for (uint32_t i = 0; i < branch_count; i++) {
    const bebop_descriptor_branch_t* b = bebop_descriptor_def_branch_at(def, i);
    const char* bname = branch_name(b);
    if (!bname) {
      continue;
    }
    const char* type_fqn = bebop_descriptor_branch_type_ref_fqn(b);
    if (!type_fqn) {
      type_fqn = bebop_descriptor_branch_inline_fqn(b);
    }

    sb_indent(&ctx->out, ctx->indent);
    sb_union_case(&ctx->out, name, bname);
    sb_putc(&ctx->out, '\n');
    ctx->indent++;
    const bebop_descriptor_def_t* branch_def = find_def(ctx, type_fqn);
    if (indexed && def_has_view_cursor(ctx, branch_def)) {
      emit(ctx, "if ((r = %s_write_indexed(w, &v->%s, index, &value_index)) != BEBOP_RESULT_OK) return r;",
           type_name(ctx, type_fqn), branch_lower(b));
    } else {
      emit(ctx, "if (BEBOP_WIRE_UNLIKELY((r = %s_encode(w, &v->%s)) != BEBOP_RESULT_OK)) return r;",
           type_name(ctx, type_fqn), branch_lower(b));
    }
    emit(ctx, "break;");
    ctx->indent--;
  }
  if (!indexed) {
    emit(ctx, "// @@bebop_insertion_point(encode_switch:%s)", name);
  }
  emit(ctx, "default:");
  ctx->indent++;
  const char* unknown = union_unknown_member(def);
  emit(ctx, "if (v->%s.length > UINT32_MAX - 1u) return BEBOP_RESULT_OVERFLOW;", unknown);
  emit(ctx, "if (v->%s.length != 0) {", unknown);
  ctx->indent++;
  emit(ctx,
       "if (BEBOP_WIRE_UNLIKELY((r = bebop_writer_write_fixed_bytes(w, v->%s)) != "
       "BEBOP_RESULT_OK)) return r;", unknown);
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "break;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  if (indexed) {
    emit(ctx, "if ((r = bebop_view_index_set_entry(index, &record, 0, value_offset, value_index)) != BEBOP_RESULT_OK) return r;");
    gen_index_record_end(ctx, 1);
  } else {
    emit(ctx, "// @@bebop_insertion_point(encode_end:%s)", name);
  }
  emit(
      ctx,
      "return bebop_writer_end_length(w, len_pos, " "(uint32_t)(bebop_writer_length(w) - start));"
  );

  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_view_index_id(gen_ctx_t* ctx, const uint64_t id[2])
{
  emit(ctx, "#if BEBOP_WIRE_HAS_I128");
  emit(ctx, "const Bebop_UInt128 schema_id = ((Bebop_UInt128)UINT64_C(0x%016llx) << 64) | UINT64_C(0x%016llx);",
       (unsigned long long)id[1], (unsigned long long)id[0]);
  emit(ctx, "#else");
  emit(ctx, "const Bebop_UInt128 schema_id = BEBOP_U128(UINT64_C(0x%016llx), UINT64_C(0x%016llx));",
       (unsigned long long)id[1], (unsigned long long)id[0]);
  emit(ctx, "#endif");
}

static void gen_encode_to(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  uint64_t id[2];
  if (!bebop_descriptor_def_view_index_id(def, id)) {
    return;
  }
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  char fn_name[GEN_PATH_SIZE], signature[GEN_PATH_SIZE];
  snprintf(fn_name, sizeof(fn_name), "%s_encode_to", name);
  snprintf(signature, sizeof(signature), "Bebop_Writer *w, const %s *v, Bebop_Writer *metadata", name);
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "/* Appends the value and, when metadata is supplied, its view index. */");
  }
  if (!emit_fn_start_ex(ctx, NULL, "Bebop_Result", fn_name, signature)) {
    return;
  }
  ctx->indent++;
  emit(ctx, "if (!metadata) {");
  ctx->indent++;
  emit(ctx, "return %s_encode(w, v);", name);
  ctx->indent--;
  emit(ctx, "}");
  gen_view_index_id(ctx, id);
  emit(ctx, "Bebop_ViewIndexBuilder index;");
  emit(ctx, "Bebop_Result r = bebop_view_index_begin(&index, w, metadata, schema_id);");
  emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
  emit(ctx, "uint32_t root;");
  emit(ctx, "r = %s_write_indexed(w, v, &index, &root);", name);
  emit(ctx, "if (r == BEBOP_RESULT_OK) {");
  ctx->indent++;
  emit(ctx, "r = bebop_view_index_finish(&index, root);");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "if (r != BEBOP_RESULT_OK) {");
  ctx->indent++;
  emit(ctx, "bebop_view_index_abort(&index);");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "return r;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void emit_decode_ptr(gen_ctx_t* ctx, const type_info_t* ti, const char* access)
{
  if (ctx->is_mutable) {
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY((r = %s(rd, &%s)) != BEBOP_RESULT_OK)) return r;",
        ti->wire_get,
        access
    );
  } else {
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY((r = %s(rd, BEBOP_WIRE_MUTPTR(%s, &%s))) != BEBOP_RESULT_OK)) "
        "return r;",
        ti->wire_get,
        ti->ctype,
        access
    );
  }
}

GEN_PRINTF(4, 5)

static void emit_const_assign(
    gen_ctx_t* ctx, const char* cast_type, const char* access, const char* fmt, ...
)
{
  sb_indent(&ctx->out, ctx->indent);
  if (!ctx->is_mutable) {
    sb_printf(&ctx->out, "*BEBOP_WIRE_MUTPTR(%s, &%s) = ", cast_type, access);
  } else {
    sb_printf(&ctx->out, "%s = ", access);
  }
  va_list args, args2;
  va_start(args, fmt);
  va_copy(args2, args);
  int needed = vsnprintf(NULL, 0, fmt, args);
  va_end(args);
  if (needed > 0) {
    sb_grow(&ctx->out, ctx->out.len + (size_t)needed + 1);
    vsnprintf(ctx->out.data + ctx->out.len, (size_t)needed + 1, fmt, args2);
    ctx->out.len += (size_t)needed;
  }
  va_end(args2);
  sb_puts(&ctx->out, ";\n");
}

static bool type_needs_ctx(const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (kind == BEBOP_TYPE_MAP) {
    return true;
  }
  if (kind == BEBOP_TYPE_ARRAY) {
    const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(type);
    bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
    return !is_primitive(ek) || ek == BEBOP_TYPE_STRING;
  }
  return false;
}

static bool def_needs_ctx(const bebop_descriptor_def_t* def)
{
  bebop_def_kind_t kind = bebop_descriptor_def_kind(def);
  if (kind != BEBOP_DEF_STRUCT && kind != BEBOP_DEF_MESSAGE) {
    return false;
  }
  uint32_t n = bebop_descriptor_def_field_count(def);
  for (uint32_t i = 0; i < n; i++) {
    if (type_needs_ctx(bebop_descriptor_field_type(bebop_descriptor_def_field_at(def, i)))) {
      return true;
    }
  }
  return false;
}

static uint32_t map_scalar_min_size(gen_ctx_t* ctx, const bebop_descriptor_type_t* type)
{
  bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (kind == BEBOP_TYPE_STRING) {
    return 5;
  }
  if (type_is_enum(ctx, type)) {
    kind = enum_base_type(ctx, type);
  }
  const type_info_t* info = type_info(kind);
  if (!info) {
    return 0;
  }
  return info->size;
}

static void gen_decode_type_ex(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* target, bool is_ptr
)
{
  size_work_t stack[GEN_STACK_DEPTH];
  int top = 0;
  const char* ret = "return r";
  const char* ret_oom = "return BEBOP_RESULT_OOM";
  const char* ret_malformed = "return BEBOP_RESULT_MALFORMED";

  stack[top++] = (size_work_t) {type, "", 0, ctx->loop_depth, is_ptr};
  snprintf(stack[0].access, GEN_PATH_SIZE, "%s", target);

  while (top > 0) {
    size_work_t* w = &stack[top - 1];
    bebop_type_kind_t kind = bebop_descriptor_type_kind(w->type);

    if (w->state == 0) {
      const type_info_t* ti = type_info(kind);
      if ((ti && ti->size > 0) || kind == BEBOP_TYPE_STRING) {
        emit_decode_ptr(ctx, ti, w->access);
        top--;
        continue;
      }
      if (kind == BEBOP_TYPE_DEFINED) {
        if (type_is_enum(ctx, w->type)) {
          bebop_type_kind_t base = enum_base_type(ctx, w->type);
          const type_info_t* bti = type_info(base);
          if (bti) {
            const char* enum_type = type_name(ctx, bebop_descriptor_type_fqn(w->type));
            emit(ctx, "{");
            ctx->indent++;
            emit(ctx, "%s _tmp;", bti->ctype);
            emit(
                ctx,
                "if (BEBOP_WIRE_UNLIKELY((r = %s(rd, &_tmp)) != BEBOP_RESULT_OK)) %s;",
                bti->wire_get,
                ret
            );
            emit_const_assign(ctx, enum_type, w->access, "(%s)_tmp", enum_type);
            ctx->indent--;
            emit(ctx, "}");
          }
        } else {
          const char* def_type = type_name(ctx, bebop_descriptor_type_fqn(w->type));
          if (w->is_ptr) {
            emit(
                ctx,
                "if (BEBOP_WIRE_UNLIKELY((r = %s_decode_reader(ctx, rd, %s)) != BEBOP_RESULT_OK)) "
                "%s;",
                def_type,
                w->access,
                ret
            );
          } else if (ctx->is_mutable) {
            emit(
                ctx,
                "if (BEBOP_WIRE_UNLIKELY((r = %s_decode_reader(ctx, rd, &%s)) != BEBOP_RESULT_OK)) "
                "%s;",
                def_type,
                w->access,
                ret
            );
          } else {
            emit(ctx,
                 "if (BEBOP_WIRE_UNLIKELY((r = %s_decode_reader(ctx, rd, "
                 "BEBOP_WIRE_MUTPTR(%s, &%s))) != BEBOP_RESULT_OK)) %s;",
                 def_type,
                 def_type,
                 w->access,
                 ret);
          }
        }
        top--;
        continue;
      }
      if (kind == BEBOP_TYPE_ARRAY) {
        const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(w->type);
        bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
        const type_info_t* guard_eti = type_info(ek);
        bool zero_copy = guard_eti && guard_eti->size > 0 && ek != BEBOP_TYPE_STRING;

        char arr_type[256];
        get_ctype_str(ctx, w->type, arr_type, sizeof(arr_type));

        emit(ctx, "{");
        ctx->indent++;
        emit(ctx, "uint32_t _len%d;", w->loop_var);
        emit(
            ctx,
            "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_read_u32(rd, &_len%d)) != BEBOP_RESULT_OK)) "
            "%s;",
            w->loop_var,
            ret
        );
        // The count comes from the wire; cap it by the bytes actually left so
        // a tiny payload cannot claim a huge array (OOB view / OOM alloc).
        if (zero_copy) {
          emit(
              ctx,
              "if (BEBOP_WIRE_UNLIKELY((size_t)_len%d > bebop_wire_reader_remaining(rd) / %s)) %s;",
              w->loop_var,
              guard_eti->size_macro,
              ret_malformed
          );
        } else if (!type_has_zero_wire_size(ctx, elem)) {
          emit(
              ctx,
              "if (BEBOP_WIRE_UNLIKELY((size_t)_len%d > bebop_wire_reader_remaining(rd))) %s;",
              w->loop_var,
              ret_malformed
          );
        }
        if (ctx->is_mutable) {
          emit(ctx, "%s.length = _len%d;", w->access, w->loop_var);
        } else {
          emit(
              ctx, "BEBOP_WIRE_MUTPTR(%s, &%s)->length = _len%d;", arr_type, w->access, w->loop_var
          );
        }

        const type_info_t* eti = type_info(ek);
        if (eti && eti->size > 0 && ek != BEBOP_TYPE_STRING) {
          // Zero-copy: point directly into read buffer, capacity=0 marks as view
          if (ctx->is_mutable) {
            emit(
                ctx,
                "%s.data = BEBOP_WIRE_CASTPTR(%s *, bebop_wire_reader_data(rd));",
                w->access,
                eti->ctype
            );
            emit(ctx, "%s.capacity = 0;", w->access);
          } else {
            emit(ctx,
                            "BEBOP_WIRE_MUTPTR(%s, &%s)->data = "
                            "BEBOP_WIRE_CASTPTR(%s *, bebop_wire_reader_data(rd));",
                            arr_type, w->access, eti->ctype);
            emit(ctx, "BEBOP_WIRE_MUTPTR(%s, &%s)->capacity = 0;", arr_type, w->access);
          }
          emit(ctx, "bebop_wire_reader_skip(rd, (size_t)_len%d * %s);", w->loop_var, eti->size_macro);
          ctx->indent--;
          emit(ctx, "}");
          top--;
          continue;
        }

        if (ek == BEBOP_TYPE_FIXED_ARRAY && !fixed_array_record(ctx, elem)) {
          const bebop_descriptor_type_t* inner = elem;
          gen_sb_t dims;
          sb_init(&dims);
          while (bebop_descriptor_type_kind(inner) == BEBOP_TYPE_FIXED_ARRAY) {
            sb_printf(&dims, "[%u]", bebop_descriptor_type_fixed_size(inner));
            inner = bebop_descriptor_type_element(inner);
          }
          char inner_type[256];
          get_ctype_str(ctx, inner, inner_type, sizeof(inner_type));

          emit(
              ctx,
              "%s (*_d%d)%s = bebop_context_alloc_array(ctx, _len%d, sizeof(*_d%d));",
              inner_type,
              w->loop_var,
              dims.data ? dims.data : "",
              w->loop_var,
              w->loop_var
          );
          sb_free(&dims);
          emit(
              ctx,
              "if (BEBOP_WIRE_UNLIKELY(!_d%d && _len%d > 0)) %s;",
              w->loop_var,
              w->loop_var,
              ret_oom
          );
          uint32_t pf_dist = calc_prefetch_dist(elem);
          emit(
              ctx,
              "for (size_t _i%d = 0; _i%d < _len%d; _i%d++) {",
              w->loop_var,
              w->loop_var,
              w->loop_var,
              w->loop_var
          );
          ctx->indent++;
          emit(
              ctx,
              "if (_i%d + %u < _len%d) BEBOP_WIRE_PREFETCH_W(&_d%d[_i%d + %u]);",
              w->loop_var,
              pf_dist,
              w->loop_var,
              w->loop_var,
              w->loop_var,
              pf_dist
          );

          w->state = 1;
          if (gen_stack_ok(top, 1)) {
            size_work_t child = {elem, "", 0, w->loop_var + 1, false};
            snprintf(child.access, GEN_PATH_SIZE, "_d%d[_i%d]", w->loop_var, w->loop_var);
            stack[top++] = child;
          }
          continue;
        }

        char elem_type[256];
        if (fixed_array_record(ctx, elem)) {
          gen_sb_t wrapper;
          sb_init(&wrapper);
          fixed_array_name(ctx, elem, &wrapper);
          snprintf(elem_type, sizeof(elem_type), "%s", wrapper.data);
          sb_free(&wrapper);
        } else {
          get_ctype_str(ctx, elem, elem_type, sizeof(elem_type));
        }

        emit(
            ctx,
            "%s *_d%d = bebop_context_alloc_array(ctx, _len%d, sizeof(*_d%d));",
            elem_type,
            w->loop_var,
            w->loop_var,
            w->loop_var
        );
        emit(
            ctx,
            "if (BEBOP_WIRE_UNLIKELY(!_d%d && _len%d > 0)) %s;",
            w->loop_var,
            w->loop_var,
            ret_oom
        );
        uint32_t pf_dist2 = calc_prefetch_dist(elem);
        emit(
            ctx,
            "for (size_t _i%d = 0; _i%d < _len%d; _i%d++) {",
            w->loop_var,
            w->loop_var,
            w->loop_var,
            w->loop_var
        );
        ctx->indent++;
        emit(
            ctx,
            "if (_i%d + %u < _len%d) BEBOP_WIRE_PREFETCH_W(&_d%d[_i%d + %u]);",
            w->loop_var,
            pf_dist2,
            w->loop_var,
            w->loop_var,
            w->loop_var,
            pf_dist2
        );

        w->state = 1;
        if (gen_stack_ok(top, 1)) {
          size_work_t child = {elem, "", 0, w->loop_var + 1, false};
          if (fixed_array_record(ctx, elem)) {
            snprintf(child.access, GEN_PATH_SIZE, "_d%d[_i%d].data", w->loop_var, w->loop_var);
          } else {
            snprintf(child.access, GEN_PATH_SIZE, "_d%d[_i%d]", w->loop_var, w->loop_var);
          }
          stack[top++] = child;
        }
        continue;
      }
      if (kind == BEBOP_TYPE_FIXED_ARRAY) {
        const bebop_descriptor_type_t* elem = bebop_descriptor_type_element(w->type);
        bebop_type_kind_t ek = bebop_descriptor_type_kind(elem);
        uint32_t fa_size = bebop_descriptor_type_fixed_size(w->type);
        const char* bulk = bulk_get_fixed(ek);
        if (bulk) {
          const type_info_t* eti = type_info(ek);
          if (w->is_ptr) {
            emit(
                ctx,
                "if (BEBOP_WIRE_UNLIKELY((r = %s(rd, (%s *)%s, %u)) != BEBOP_RESULT_OK)) %s;",
                bulk,
                eti ? eti->ctype : "void",
                w->access,
                fa_size,
                ret
            );
          } else if (ctx->is_mutable) {
            emit(ctx,
                 "if (BEBOP_WIRE_UNLIKELY((r = %s(rd, %s, BEBOP_ARRAY_COUNT(%s))) != "
                 "BEBOP_RESULT_OK)) %s;",
                 bulk, w->access, w->access, ret);
          } else {
            emit(
                ctx,
                "if (BEBOP_WIRE_UNLIKELY((r = %s(rd, BEBOP_WIRE_MUTPTR(%s, %s), "
                "BEBOP_ARRAY_COUNT(%s))) != " "BEBOP_RESULT_OK)) %s;",
                bulk,
                eti ? eti->ctype : "void",
                w->access,
                w->access,
                ret
            );
          }
          top--;
          continue;
        }
        if (w->is_ptr) {
          emit(
              ctx,
              "for (size_t _i%d = 0; _i%d < %u; _i%d++) {",
              w->loop_var,
              w->loop_var,
              fa_size,
              w->loop_var
          );
        } else {
          emit(
              ctx,
              "for (size_t _i%d = 0; _i%d < BEBOP_ARRAY_COUNT(%s); _i%d++) {",
              w->loop_var,
              w->loop_var,
              w->access,
              w->loop_var
          );
        }
        ctx->indent++;
        w->state = 1;
        if (gen_stack_ok(top, 1)) {
          size_work_t child = {elem, "", 0, w->loop_var + 1, false};
          snprintf(child.access, GEN_PATH_SIZE, "%s[_i%d]", w->access, w->loop_var);
          stack[top++] = child;
        }
        continue;
      }
      if (kind == BEBOP_TYPE_MAP) {
        const bebop_descriptor_type_t* key_type_t = bebop_descriptor_type_key(w->type);
        const bebop_descriptor_type_t* vtype = bebop_descriptor_type_value(w->type);
        const bebop_type_kind_t vkind = bebop_descriptor_type_kind(vtype);
        bebop_type_kind_t key_kind = bebop_descriptor_type_kind(key_type_t);
        const char* map_key_kind = map_key(key_kind);
        char key_type[256], val_type[256];
        get_ctype_str(ctx, key_type_t, key_type, sizeof(key_type));
        map_value_ctype(ctx, vtype, val_type, sizeof(val_type));
        const uint32_t key_min = map_scalar_min_size(ctx, key_type_t);
        const uint32_t value_min = map_scalar_min_size(ctx, vtype);
        const bool batch_entries = key_min != 0 && value_min != 0;
        uint32_t minimum = 1;
        if (batch_entries) {
          minimum = key_min + value_min;
        }

        emit(ctx, "{");
        ctx->indent++;
        emit(ctx, "uint32_t _len%d;", w->loop_var);
        emit(
            ctx,
            "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_read_u32(rd, &_len%d)) != BEBOP_RESULT_OK)) "
            "%s;",
            w->loop_var,
            ret
        );
        emit(
            ctx,
            "if (BEBOP_WIRE_UNLIKELY((size_t)_len%d > bebop_wire_reader_remaining(rd) / %u)) %s;",
            w->loop_var,
            minimum,
            ret_malformed
        );
        char map[GEN_PATH_SIZE * 2];
        if (ctx->is_mutable) {
          snprintf(map, sizeof(map), "&%s", w->access);
        } else {
          snprintf(map, sizeof(map), "BEBOP_WIRE_MUTPTR(Bebop_Map, &%s)", w->access);
        }
        emit(ctx, "bebop_map_init(%s, ctx, %s);", map, map_key_kind);
        emit(ctx, "struct _map_entry%d { %s key; %s value; };",
             w->loop_var, key_type, val_type);
        if (batch_entries) {
          emit(ctx, "struct _map_entry%d *_entries%d = NULL;", w->loop_var, w->loop_var);
          emit(ctx, "if (_len%d > 1 && bebop_wire_reserve_map(%s, _len%d)) {",
               w->loop_var, map, w->loop_var);
          ctx->indent++;
          emit(ctx, "_entries%d = bebop_context_alloc_array(ctx, _len%d, sizeof(*_entries%d));",
               w->loop_var, w->loop_var, w->loop_var);
          ctx->indent--;
          emit(ctx, "}");
        }
        emit(
            ctx,
            "for (size_t _i%d = 0; _i%d < _len%d; _i%d++) {",
            w->loop_var,
            w->loop_var,
            w->loop_var,
            w->loop_var
        );
        ctx->indent++;
        emit(ctx, "struct _map_entry%d *_entry%d;", w->loop_var, w->loop_var);
        if (batch_entries) {
          emit(ctx, "if (_entries%d) {", w->loop_var);
          ctx->indent++;
          emit(ctx, "_entry%d = &_entries%d[_i%d];", w->loop_var, w->loop_var, w->loop_var);
          ctx->indent--;
          emit(ctx, "} else {");
          ctx->indent++;
        }
        emit(ctx, "_entry%d = bebop_context_alloc(ctx, sizeof(*_entry%d));",
             w->loop_var, w->loop_var);
        emit(ctx, "if (BEBOP_WIRE_UNLIKELY(!_entry%d)) %s;", w->loop_var, ret_oom);
        if (batch_entries) {
          ctx->indent--;
          emit(ctx, "}");
        }
        emit(ctx, "%s *_k%d = &_entry%d->key;", key_type, w->loop_var, w->loop_var);
        emit(ctx, "%s *_v%d = &_entry%d->value;", val_type, w->loop_var, w->loop_var);
        w->state = 1;
        if (gen_stack_ok(top, 2)) {
          bool val_is_array = (vkind == BEBOP_TYPE_FIXED_ARRAY);
          size_work_t val_work = {vtype, "", 0, w->loop_var + 1, false};
          size_work_t key_work = {
              bebop_descriptor_type_key(w->type), "", 0, w->loop_var + 1, false
          };
          if (val_is_array) {
            snprintf(val_work.access, GEN_PATH_SIZE, "_v%d->data", w->loop_var);
          } else {
            snprintf(val_work.access, GEN_PATH_SIZE, "(*_v%d)", w->loop_var);
          }
          snprintf(key_work.access, GEN_PATH_SIZE, "(*_k%d)", w->loop_var);
          stack[top++] = val_work;
          stack[top++] = key_work;
        }
        continue;
      }
      top--;
    } else if (w->state == 1) {
      bebop_type_kind_t kind2 = bebop_descriptor_type_kind(w->type);
      if (kind2 == BEBOP_TYPE_MAP) {
        char map[GEN_PATH_SIZE * 2];
        if (ctx->is_mutable) {
          snprintf(map, sizeof(map), "&%s", w->access);
        } else {
          snprintf(map, sizeof(map), "BEBOP_WIRE_MUTPTR(Bebop_Map, &%s)", w->access);
        }
        emit(ctx, "if (BEBOP_WIRE_UNLIKELY(!bebop_map_set(%s, _k%d, _v%d))) {",
             map, w->loop_var, w->loop_var);
        ctx->indent++;
        emit(ctx, "%s;", ret_oom);
        ctx->indent--;
        emit(ctx, "}");
      }
      ctx->indent--;
      emit(ctx, "}");
      if (kind2 == BEBOP_TYPE_ARRAY) {
        if (ctx->is_mutable) {
          emit(ctx, "%s.data = _d%d;", w->access, w->loop_var);
          emit(ctx, "%s.capacity = 0;", w->access);
        } else {
          char arr_type[256];
          get_ctype_str(ctx, w->type, arr_type, sizeof(arr_type));
          emit(ctx, "BEBOP_WIRE_MUTPTR(%s, &%s)->data = _d%d;", arr_type, w->access, w->loop_var);
          emit(ctx, "BEBOP_WIRE_MUTPTR(%s, &%s)->capacity = 0;", arr_type, w->access);
        }
        ctx->indent--;
        emit(ctx, "}");
      } else if (kind2 == BEBOP_TYPE_MAP) {
        emit(ctx, "if (BEBOP_WIRE_UNLIKELY((%s).length != _len%d)) {", w->access, w->loop_var);
        ctx->indent++;
        emit(ctx, "%s;", ret_malformed);
        ctx->indent--;
        emit(ctx, "}");
        ctx->indent--;
        emit(ctx, "}");
      }
      top--;
    }
  }
}

static void gen_decode_type(gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* target)
{
  gen_decode_type_ex(ctx, type, target, false);
}

// Reader-based decode remains generated-internal for nested composition.
static void emit_decode_wrapper(
    gen_ctx_t* ctx, const char* name, const char* fn_name, const char* sig
)
{
  emit(ctx, "BEBOP_WIRE_HOT Bebop_Result %s(%s) {", fn_name, sig);
  ctx->indent++;
  emit(ctx, "Bebop_Result r = bebop_context_enter_decode(ctx);");
  emit(ctx, "if (BEBOP_WIRE_UNLIKELY(r != BEBOP_RESULT_OK)) return r;");
  emit(ctx, "r = %s_decode_body(ctx, rd, v);", name);
  emit(ctx, "bebop_context_leave_decode(ctx);");
  emit(ctx, "return r;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  emit(
      ctx,
      "BEBOP_WIRE_HOT Bebop_Result %s_decode(Bebop_Context *ctx, Bebop_View encoded, %s " "*v) {",
      name,
      name
  );
  ctx->indent++;
  emit(ctx, "if (!ctx || (!encoded.data && encoded.length != 0) || !v) return BEBOP_RESULT_NULL;");
  emit(ctx, "Bebop_Reader rd;");
  emit(ctx, "Bebop_Result r = bebop_reader_init(&rd, ctx, encoded);");
  emit(ctx, "if (BEBOP_WIRE_UNLIKELY(r != BEBOP_RESULT_OK)) return r;");
  emit(ctx, "r = %s(ctx, &rd, v);", fn_name);
  emit(ctx, "if (BEBOP_WIRE_UNLIKELY(r != BEBOP_RESULT_OK)) return r;");
  emit(ctx, "return bebop_wire_reader_remaining(&rd) == 0 ? BEBOP_RESULT_OK : BEBOP_RESULT_MALFORMED;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_decode_struct(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  // Copy into a stable buffer: type_name returns a rotating static buffer that
  // field emission below clobbers before emit_decode_wrapper reads it.
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, bebop_descriptor_def_fqn(def)));
  uint32_t field_count = bebop_descriptor_def_field_count(def);
  bool needs_ctx = def_needs_ctx(def);
  ctx->is_mutable = bebop_descriptor_def_is_mutable(def);

  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE];
  snprintf(fn_name, sizeof(fn_name), "%s_decode_reader", name);
  snprintf(sig, sizeof(sig), "Bebop_Context *ctx, Bebop_Reader *rd, %s *v", name);
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "#ifdef BEBOP_WIRE_GENERATED_IMPLEMENTATION");
    emit_fn_start_ex(ctx, "BEBOP_WIRE_HOT", "Bebop_Result", fn_name, sig);
    emit(ctx, "#endif");
    emit(
        ctx,
        "BEBOP_WIRE_HOT Bebop_Result %s_decode(Bebop_Context *ctx, Bebop_View encoded, %s " "*out)"
                                                                                            ";",
        name,
        name
    );
    return;
  }
  emit(ctx, "static Bebop_Result %s_decode_body(%s) {", name, sig);

  ctx->indent++;

  if (field_count == 0) {
    emit(ctx, "BEBOP_WIRE_UNUSED(ctx); BEBOP_WIRE_UNUSED(rd); BEBOP_WIRE_UNUSED(v);");
    emit(ctx, "return BEBOP_RESULT_OK;");
  } else {
    if (!needs_ctx) {
      emit(ctx, "BEBOP_WIRE_UNUSED(ctx);");
    }
    emit(ctx, "// @@bebop_insertion_point(decode_start:%s)", name);
    emit(ctx, "Bebop_Result r;");
    ctx->loop_depth = 0;

    for (uint32_t i = 0; i < field_count; i++) {
      const uint32_t end = gen_wire_field_run(ctx, def, i, true);
      if (end != i) {
        i = end - 1;
        continue;
      }
      const bebop_descriptor_field_t* f = bebop_descriptor_def_field_at(def, i);
      const char* fname = bebop_descriptor_field_name(f);
      char target[GEN_PATH_SIZE];
      snprintf(target, sizeof(target), "v->%s", safe_field_name(fname));
      gen_decode_type(ctx, bebop_descriptor_field_type(f), target);
    }

    emit(ctx, "// @@bebop_insertion_point(decode_end:%s)", name);
    emit(ctx, "return BEBOP_RESULT_OK;");
  }

  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  emit_decode_wrapper(ctx, name, fn_name, sig);
}

static void gen_decode_message_field_value(
    gen_ctx_t* ctx, const bebop_descriptor_def_t* owner, const bebop_descriptor_field_t* field
)
{
  const char* safe = safe_field_name(bebop_descriptor_field_name(field));
  emit(ctx, "v->%s.has_value = true;", safe);
  const bebop_descriptor_type_t* field_type = bebop_descriptor_field_type(field);
  if (fixed_array_recursive(ctx, owner, field_type)) {
    emit(ctx, "v->%s.value = bebop_context_alloc(ctx, sizeof(*v->%s.value));", safe, safe);
    emit(ctx, "if (BEBOP_WIRE_UNLIKELY(!v->%s.value)) return BEBOP_RESULT_OOM;", safe);
    char target[GEN_PATH_SIZE];
    snprintf(target, sizeof(target), "v->%s.value->data", safe);
    gen_decode_type(ctx, field_type, target);
  } else if (type_is_message_or_union(ctx, field_type)) {
    const char* field_type_name = type_name(ctx, bebop_descriptor_type_fqn(field_type));
    emit(ctx, "v->%s.value = bebop_context_alloc(ctx, sizeof(%s));", safe, field_type_name);
    emit(ctx, "if (BEBOP_WIRE_UNLIKELY(!v->%s.value)) return BEBOP_RESULT_OOM;", safe);
    char target[GEN_PATH_SIZE];
    snprintf(target, sizeof(target), "v->%s.value", safe);
    gen_decode_type_ex(ctx, field_type, target, true);
  } else {
    char target[GEN_PATH_SIZE];
    snprintf(target, sizeof(target), "v->%s.value", safe);
    gen_decode_type(ctx, field_type, target);
  }
}

static void gen_decode_message(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, fqn));
  uint32_t field_count = bebop_descriptor_def_field_count(def);
  ctx->is_mutable = true;

  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE];
  snprintf(fn_name, sizeof(fn_name), "%s_decode_reader", name);
  snprintf(sig, sizeof(sig), "Bebop_Context *ctx, Bebop_Reader *rd, %s *v", name);
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "#ifdef BEBOP_WIRE_GENERATED_IMPLEMENTATION");
    emit_fn_start_ex(ctx, "BEBOP_WIRE_HOT", "Bebop_Result", fn_name, sig);
    emit(ctx, "#endif");
    emit(
        ctx,
        "BEBOP_WIRE_HOT Bebop_Result %s_decode(Bebop_Context *ctx, Bebop_View encoded, %s " "*out)"
                                                                                            ";",
        name,
        name
    );
    return;
  }
  emit(ctx, "static Bebop_Result %s_decode_body(%s) {", name, sig);

  uint32_t sorted_count;
  message_field_entry_t* sorted = message_fields_by_tag(def, &sorted_count);
  uint32_t known_blocks[8] = {0};
  bool has_known_fields = false;
  bool has_high_tag = false;
  for (uint32_t i = 0; i < sorted_count; i++) {
    if (field_is_deprecated(sorted[i].field)) {
      continue;
    }
    const uint32_t tag = bebop_descriptor_field_index(sorted[i].field);
    known_blocks[(tag - 1u) >> 5] |= UINT32_C(1) << ((tag - 1u) & 31u);
    has_known_fields = true;
    if (tag > 32) {
      has_high_tag = true;
    }
  }

  ctx->indent++;
  if (!has_known_fields) {
    emit(ctx, "BEBOP_WIRE_UNUSED(ctx);");
  }
  if (field_count == 0) {
    emit(ctx, "BEBOP_WIRE_UNUSED(v);");
  }
  emit(ctx, "// @@bebop_insertion_point(decode_start:%s)", name);
  emit(ctx, "Bebop_Result r;");
  emit(ctx, "Bebop_MessageIndex index;");
  emit(
      ctx,
      "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_read_message_index(rd, &index)) != "
      "BEBOP_RESULT_OK)) return r;"
  );
  emit(ctx, "Bebop_Reader *message_reader = rd;");
  emit_nl(ctx);

  for (uint32_t i = 0; i < field_count; i++) {
    const bebop_descriptor_field_t* f = bebop_descriptor_def_field_at(def, i);
    emit(ctx, "BEBOP_CLEAR(v->%s);", safe_field_name(bebop_descriptor_field_name(f)));
  }
  emit(ctx, "if (index.directory_kind == BEBOP_MESSAGE_DIRECTORY_EMPTY) goto decoded;");
  emit_nl(ctx);

  ctx->loop_depth = 0;
  if (has_known_fields && !has_high_tag) {
    emit(ctx,
         "if (index.directory_kind >= BEBOP_MESSAGE_DIRECTORY_MASK8 && "
         "index.directory_kind <= BEBOP_MESSAGE_DIRECTORY_MASK32) {");
    ctx->indent++;
    emit(ctx, "uint32_t presence = index.directory[0];");
    emit(ctx,
         "if (index.directory_kind >= BEBOP_MESSAGE_DIRECTORY_MASK16) presence |= "
         "(uint32_t)index.directory[1] << 8;");
    emit(ctx,
         "if (index.directory_kind == BEBOP_MESSAGE_DIRECTORY_MASK32) presence |= "
         "(uint32_t)index.directory[2] << 16 | (uint32_t)index.directory[3] << 24;");
    emit(ctx, "if ((presence & ~UINT32_C(0x%08x)) == 0) {", known_blocks[0]);
    ctx->indent++;
    emit(ctx, "const uint8_t *payload = index.encoded.data + BEBOP_WIRE_SIZE_LEN;");
    emit(ctx, "const uint8_t *field_start = payload;");
    emit(ctx, "uint32_t field_rank = 0;");
    for (uint32_t i = 0; i < sorted_count; i++) {
      const bebop_descriptor_field_t* field = sorted[i].field;
      if (field_is_deprecated(field)) {
        continue;
      }
      const uint32_t tag = bebop_descriptor_field_index(field);
      const uint32_t bit = UINT32_C(1) << (tag - 1u);
      emit(ctx, "if ((presence & UINT32_C(0x%08x)) != 0) {", bit);
      ctx->indent++;
      emit(
          ctx,
          "const uint8_t *field_end = bebop_wire_message_field_end(&index, payload, field_rank++);"
      );
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY(field_end < field_start || field_end > index.boundaries)) "
          "return BEBOP_RESULT_MALFORMED;"
      );
      emit(ctx, "Bebop_Reader field_reader = {field_start, field_start, field_end, ctx};");
      emit(ctx, "rd = &field_reader;");
      gen_decode_message_field_value(ctx, def, field);
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY(bebop_wire_reader_remaining(rd) != 0)) return "
          "BEBOP_RESULT_MALFORMED;"
      );
      emit(ctx, "field_start = field_end;");
      ctx->indent--;
      emit(ctx, "}");
    }
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY(field_rank != index.field_count || field_start != "
        "index.boundaries)) return BEBOP_RESULT_MALFORMED;"
    );
    emit(ctx, "rd = message_reader;");
    emit(ctx, "goto decoded;");
    ctx->indent--;
    emit(ctx, "}");
    ctx->indent--;
    emit(ctx, "}");
  } else if (has_known_fields) {
    emit(ctx, "{");
    ctx->indent++;
    emit(ctx, "uint32_t masks[8] = {0};");
    emit(ctx, "bool fast_path = false;");
    emit(ctx,
         "if (index.directory_kind >= BEBOP_MESSAGE_DIRECTORY_MASK8 && "
         "index.directory_kind <= BEBOP_MESSAGE_DIRECTORY_MASK32) {");
    ctx->indent++;
    emit(ctx, "uint32_t presence = index.directory[0];");
    emit(ctx,
         "if (index.directory_kind >= BEBOP_MESSAGE_DIRECTORY_MASK16) presence |= "
         "(uint32_t)index.directory[1] << 8;");
    emit(ctx,
         "if (index.directory_kind == BEBOP_MESSAGE_DIRECTORY_MASK32) presence |= "
         "(uint32_t)index.directory[2] << 16 | (uint32_t)index.directory[3] << 24;");
    emit(ctx, "if ((presence & ~UINT32_C(0x%08x)) == 0) {", known_blocks[0]);
    ctx->indent++;
    emit(ctx, "masks[0] = presence;");
    emit(ctx, "fast_path = true;");
    ctx->indent--;
    emit(ctx, "}");
    ctx->indent--;
    emit(ctx, "} else if (index.directory_kind == BEBOP_MESSAGE_DIRECTORY_BLOCKS) {");
    ctx->indent++;
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY((r = bebop_message_index_block_masks(&index, masks)) != "
        "BEBOP_RESULT_OK)) return r;"
    );
    emit(ctx, "uint32_t unknown = 0;");
    for (uint32_t block = 0; block < 8; block++) {
      emit(ctx, "unknown |= masks[%u] & ~UINT32_C(0x%08x);", block, known_blocks[block]);
    }
    emit(ctx, "fast_path = (unknown == 0);");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "if (fast_path) {");
    ctx->indent++;
    emit(ctx, "const uint8_t *payload = index.encoded.data + BEBOP_WIRE_SIZE_LEN;");
    emit(ctx, "const uint8_t *field_start = payload;");
    emit(ctx, "uint32_t field_rank = 0;");
    for (uint32_t i = 0; i < sorted_count; i++) {
      const bebop_descriptor_field_t* field = sorted[i].field;
      if (field_is_deprecated(field)) {
        continue;
      }
      const uint32_t tag = bebop_descriptor_field_index(field);
      const uint32_t block = (tag - 1u) >> 5;
      const uint32_t bit = UINT32_C(1) << ((tag - 1u) & 31u);
      emit(ctx, "if ((masks[%u] & UINT32_C(0x%08x)) != 0) {", block, bit);
      ctx->indent++;
      emit(
          ctx,
          "const uint8_t *field_end = bebop_wire_message_field_end(&index, payload, field_rank++);"
      );
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY(field_end < field_start || field_end > index.boundaries)) "
          "return BEBOP_RESULT_MALFORMED;"
      );
      emit(ctx, "Bebop_Reader field_reader = {field_start, field_start, field_end, ctx};");
      emit(ctx, "rd = &field_reader;");
      gen_decode_message_field_value(ctx, def, field);
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY(bebop_wire_reader_remaining(rd) != 0)) return "
          "BEBOP_RESULT_MALFORMED;"
      );
      emit(ctx, "field_start = field_end;");
      ctx->indent--;
      emit(ctx, "}");
    }
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY(field_rank != index.field_count || field_start != "
        "index.boundaries)) return BEBOP_RESULT_MALFORMED;"
    );
    emit(ctx, "rd = message_reader;");
    emit(ctx, "goto decoded;");
    ctx->indent--;
    emit(ctx, "}");
    ctx->indent--;
    emit(ctx, "}");
  }

  if (has_known_fields) {
    ctx->loop_depth = 0;
    emit(ctx, "Bebop_MessageFieldIterator fields;");
    emit(ctx, "bebop_message_field_iterator_init(&fields, &index);");
    emit(ctx, "for (;;) {");
    ctx->indent++;
    emit(ctx, "uint8_t tag;");
    emit(ctx, "Bebop_View field;");
    emit(ctx, "bool present;");
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY((r = bebop_message_field_iterator_next(&fields, &tag, &field, "
        "&present)) != BEBOP_RESULT_OK)) return r;"
    );
    emit(ctx, "if (!present) break;");
    emit(ctx, "switch (tag) {");
    ctx->indent++;
    for (uint32_t i = 0; i < sorted_count; i++) {
      const bebop_descriptor_field_t* f = sorted[i].field;
      if (field_is_deprecated(f)) {
        continue;
      }
      emit(ctx, "case %u: {", bebop_descriptor_field_index(f));
      ctx->indent++;
      emit(ctx, "Bebop_Reader field_reader = {field.data, field.data, field.data + field.length, ctx};");
      emit(ctx, "rd = &field_reader;");
      gen_decode_message_field_value(ctx, def, f);
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY(bebop_wire_reader_remaining(rd) != 0)) return "
          "BEBOP_RESULT_MALFORMED;"
      );
      emit(ctx, "break;");
      ctx->indent--;
      emit(ctx, "}");
    }
    emit(ctx, "default:");
    ctx->indent++;
    emit(ctx, "break;");
    ctx->indent--;
    ctx->indent--;
    emit(ctx, "}");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "rd = message_reader;");
  }
  free(sorted);
  emit(ctx, "decoded:");
  emit(ctx, "// @@bebop_insertion_point(decode_end:%s)", name);
  emit(ctx, "BEBOP_WIRE_UNUSED(message_reader);");
  emit(ctx, "return BEBOP_RESULT_OK;");

  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  emit_decode_wrapper(ctx, name, fn_name, sig);
}

static void gen_decode_union(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const char* fqn = bebop_descriptor_def_fqn(def);
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, fqn));
  uint32_t branch_count = bebop_descriptor_def_branch_count(def);

  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE];
  snprintf(fn_name, sizeof(fn_name), "%s_decode_reader", name);
  snprintf(sig, sizeof(sig), "Bebop_Context *ctx, Bebop_Reader *rd, %s *v", name);
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "#ifdef BEBOP_WIRE_GENERATED_IMPLEMENTATION");
    emit_fn_start_ex(ctx, "BEBOP_WIRE_HOT", "Bebop_Result", fn_name, sig);
    emit(ctx, "#endif");
    emit(
        ctx,
        "BEBOP_WIRE_HOT Bebop_Result %s_decode(Bebop_Context *ctx, Bebop_View encoded, %s " "*out)"
                                                                                            ";",
        name,
        name
    );
    return;
  }
  emit(ctx, "static Bebop_Result %s_decode_body(%s) {", name, sig);

  ctx->indent++;
  emit(ctx, "// @@bebop_insertion_point(decode_start:%s)", name);
  emit(ctx, "Bebop_Result r;");
  emit(ctx, "uint32_t union_len;");
  emit(ctx, "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_read_length(rd, &union_len)) != BEBOP_RESULT_OK)) "
              "return r;");
  emit(ctx, "const uint8_t *_outer_end;");
  emit(ctx,
       "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_push_limit(rd, union_len, &_outer_end)) != "
       "BEBOP_RESULT_OK)) return r;");
  emit(ctx, "const uint8_t *end = bebop_wire_reader_data(rd) + union_len;");
  emit_nl(ctx);
  emit(ctx, "uint8_t disc;");
  emit(
      ctx,
      "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_read_byte(rd, &disc)) != BEBOP_RESULT_OK)) return "
      "r;"
  );
  emit(ctx, "v->discriminator = (%s_Disc)disc;", name);
  emit_nl(ctx);

  emit(ctx, "switch (v->discriminator) {");
  for (uint32_t i = 0; i < branch_count; i++) {
    const bebop_descriptor_branch_t* b = bebop_descriptor_def_branch_at(def, i);
    const char* bname = branch_name(b);
    if (!bname) {
      continue;
    }
    const char* type_fqn = bebop_descriptor_branch_type_ref_fqn(b);
    if (!type_fqn) {
      type_fqn = bebop_descriptor_branch_inline_fqn(b);
    }

    sb_indent(&ctx->out, ctx->indent);
    sb_union_case(&ctx->out, name, bname);
    sb_putc(&ctx->out, '\n');
    ctx->indent++;
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY((r = %s_decode_reader(ctx, rd, &v->%s)) != BEBOP_RESULT_OK)) "
        "return r;",
        type_name(ctx, type_fqn),
        branch_lower(b)
    );
    emit(ctx, "break;");
    ctx->indent--;
  }
  emit(ctx, "// @@bebop_insertion_point(decode_switch:%s)", name);
  emit(ctx, "default:");
  ctx->indent++;
  emit(ctx, "v->%s = bebop_bytes(bebop_wire_reader_data(rd), bebop_wire_reader_remaining(rd));",
       union_unknown_member(def));
  emit(ctx, "bebop_wire_reader_seek(rd, end);");
  emit(ctx, "break;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  emit(ctx, "// @@bebop_insertion_point(decode_end:%s)", name);
  emit(ctx, "if (rd->current != end) return BEBOP_RESULT_MALFORMED;");
  emit(ctx, "bebop_reader_pop_limit(rd, _outer_end);");
  emit(ctx, "return BEBOP_RESULT_OK;");

  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  emit_decode_wrapper(ctx, name, fn_name, sig);
}

static bool is_byte_sequence(const bebop_descriptor_type_t* type)
{
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  return (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY)
      && bebop_descriptor_type_kind(bebop_descriptor_type_element(type)) == BEBOP_TYPE_BYTE;
}

static void emit_nested_view_read(
    gen_ctx_t* ctx, const char* fqn, const char* output, bool unlikely
)
{
  const char* name = type_name(ctx, fqn);
  char call[GEN_PATH_SIZE * 2];
  const bebop_descriptor_def_t* def = find_def(ctx, fqn);
  const char* suffix = "";
  const char* args = "";
  if (ctx->in_view_check && def_has_view_cursor(ctx, def)) {
    suffix = "_index";
    args = ", check";
  }
  if (ctx->in_view_depth && definition_view_depth(ctx, def, 0) >= GEN_STACK_DEPTH) {
    snprintf(call, sizeof(call), "%s_view_read%s_depth(rd, %s%s, view_depth + 1)",
             name, suffix, output, args);
  } else {
    snprintf(call, sizeof(call), "%s_view_read%s(rd, %s%s)", name, suffix, output, args);
  }
  if (unlikely) {
    emit(ctx, "if (BEBOP_WIRE_UNLIKELY((r = %s) != BEBOP_RESULT_OK)) return r;", call);
  } else {
    emit(ctx, "if ((r = %s) != BEBOP_RESULT_OK) return r;", call);
  }
}

static void gen_view_check_table(
    gen_ctx_t* ctx, int id, const char* kind, const char* count
)
{
  emit(ctx, "Bebop_ViewIndexTable table%d;", id);
  emit(ctx, "if ((r = bebop_view_index_check_block(check, %s, %s, &table%d)) != BEBOP_RESULT_OK) return r;",
       kind, count, id);
}

static void gen_view_check_offset(
    gen_ctx_t* ctx, int id, const char* row, unsigned width, unsigned member, const char* payload
)
{
  emit(ctx, "if (!bebop_view_index_check_offset(check, table%d.entries.data + (size_t)(%s) * %u + %u, %s)) return BEBOP_RESULT_MALFORMED;",
       id, row, width, member, payload);
}

static void gen_view_check_child(
    gen_ctx_t* ctx, int id, const char* row, unsigned width, const char* present
)
{
  emit(ctx, "if (!bebop_view_index_check_child(check, table%d.entries.data + (size_t)(%s) * %u + %u, %s)) return BEBOP_RESULT_MALFORMED;",
       id, row, width, width - 4, present);
}

static void gen_view_skip_type(gen_ctx_t* ctx, const bebop_descriptor_type_t* type, int* unique)
{
  if (type_has_zero_wire_size(ctx, type)) {
    return;
  }
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  const uint32_t fixed_size = view_fixed_wire_size(ctx, type);
  if (fixed_size != 0) {
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY(bebop_wire_reader_remaining(rd) < %u)) return "
        "BEBOP_RESULT_MALFORMED;",
        fixed_size
    );
    emit(ctx, "bebop_wire_reader_skip(rd, %u);", fixed_size);
    return;
  }
  if (kind == BEBOP_TYPE_STRING) {
    const int id = (*unique)++;
    emit(ctx, "Bebop_String ignored%d;", id);
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_read_string(rd, &ignored%d)) != "
        "BEBOP_RESULT_OK)) " "return r;",
        id
    );
    return;
  }
  if (kind == BEBOP_TYPE_DEFINED) {
    if (type_is_enum(ctx, type)) {
      fprintf(stderr, "bebopc-gen-c: enum has an invalid base type\n");
      exit(1);
    } else {
      const int id = (*unique)++;
      emit(ctx, "%s_View ignored%d;", type_name(ctx, bebop_descriptor_type_fqn(type)), id);
      char output[GEN_PATH_SIZE];
      snprintf(output, sizeof(output), "&ignored%d", id);
      emit_nested_view_read(ctx, bebop_descriptor_type_fqn(type), output, true);
    }
    return;
  }
  if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY) {
    const int id = (*unique)++;
    if (kind == BEBOP_TYPE_ARRAY) {
      emit(ctx, "uint32_t count%d;", id);
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_read_u32(rd, &count%d)) != BEBOP_RESULT_OK)) "
          "return r;",
          id
      );
    } else {
      emit(ctx, "const uint32_t count%d = %u;", id, bebop_descriptor_type_fixed_size(type));
    }
    const bebop_descriptor_type_t* element = bebop_descriptor_type_element(type);
    if (type_has_zero_wire_size(ctx, element)) {
      return;
    }
    const uint32_t element_size = view_fixed_wire_size(ctx, element);
    if (element_size != 0) {
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY((size_t)count%d > bebop_wire_reader_remaining(rd) / %u)) return "
          "BEBOP_RESULT_MALFORMED;",
          id,
          element_size
      );
      emit(ctx, "bebop_wire_reader_skip(rd, (size_t)count%d * %u);", id, element_size);
      return;
    }
    char count[24];
    char row[24];
    snprintf(count, sizeof(count), "count%d", id);
    snprintf(row, sizeof(row), "i%d", id);
    const bool has_child = ctx->in_view_check && type_has_view_index(ctx, element);
    unsigned width = 4;
    if (ctx->in_view_check) {
      char entries[48];
      const char* block_kind = "BEBOP_VIEW_INDEX_OFFSETS";
      if (has_child) {
        block_kind = "BEBOP_VIEW_INDEX_RECORDS";
        width = 8;
      }
      if (kind == BEBOP_TYPE_ARRAY) {
        emit(ctx, "if (BEBOP_WIRE_UNLIKELY(%s == UINT32_MAX)) return BEBOP_RESULT_MALFORMED;", count);
      } else if (bebop_descriptor_type_fixed_size(type) == UINT32_MAX) {
        emit(ctx, "return BEBOP_RESULT_MALFORMED;");
      }
      snprintf(entries, sizeof(entries), "(size_t)%s + 1", count);
      gen_view_check_table(ctx, id, block_kind, entries);
    }
    emit(ctx, "for (uint32_t %s = 0; %s < %s; ++%s) {", row, row, count, row);
    ctx->indent++;
    if (ctx->in_view_check) {
      gen_view_check_offset(ctx, id, row, width, 0, "bebop_wire_reader_data(rd)");
      if (has_child) {
        gen_view_check_child(ctx, id, row, width, "true");
      }
    }
    gen_view_skip_type(ctx, element, unique);
    ctx->indent--;
    emit(ctx, "}");
    if (ctx->in_view_check) {
      gen_view_check_offset(ctx, id, count, width, 0, "bebop_wire_reader_data(rd)");
    }
    return;
  }
  if (kind == BEBOP_TYPE_MAP) {
    const int id = (*unique)++;
    emit(ctx, "uint32_t count%d;", id);
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY((r = bebop_reader_read_u32(rd, &count%d)) != BEBOP_RESULT_OK)) "
        "return " "r;",
        id
    );
    const bebop_descriptor_type_t* key = bebop_descriptor_type_key(type);
    const bebop_descriptor_type_t* value = bebop_descriptor_type_value(type);
    const uint32_t key_size = view_fixed_wire_size(ctx, key);
    const uint32_t value_size = view_fixed_wire_size(ctx, value);
    uint32_t fixed_stride = 0;
    if (key_size != 0 && (value_size != 0 || type_has_zero_wire_size(ctx, value))
        && value_size <= UINT32_MAX - key_size)
    {
      fixed_stride = key_size + value_size;
    }
    bebop_type_kind_t key_kind = bebop_descriptor_type_kind(key);
    if (key_kind == BEBOP_TYPE_DEFINED) {
      key_kind = enum_base_type(ctx, key);
    }
    const bool has_child = ctx->in_view_check && type_has_view_index(ctx, value);
    unsigned width = 4;
    char count[24];
    char row[24];
    snprintf(count, sizeof(count), "count%d", id);
    snprintf(row, sizeof(row), "i%d", id);
    if (ctx->in_view_read) {
      const uint32_t stride = map_index_stride(ctx, type);
      if (stride != 0) {
        if (ctx->in_view_check) {
          char entries[64];
          emit(ctx, "if (BEBOP_WIRE_UNLIKELY(%s == UINT32_MAX)) return BEBOP_RESULT_MALFORMED;", count);
          snprintf(entries, sizeof(entries), "(size_t)(((uint64_t)%s + 7) / 8)", count);
          gen_view_check_table(ctx, id, "BEBOP_VIEW_INDEX_FENCES", entries);
          emit(ctx, "if ((r = bebop_view_read_map_u32(rd, %s, %s, %u, &table%d)) != BEBOP_RESULT_OK) return r;",
               count, map_key(key_kind), stride, id);
          return;
        }
        emit(ctx, "if (rd->context) {");
        ctx->indent++;
        emit(ctx, "if ((r = bebop_view_read_map_u32(rd, count%d, %s, %u, NULL)) != BEBOP_RESULT_OK) return r;",
             id, map_key(key_kind), stride);
        ctx->indent--;
        emit(ctx, "} else {");
        ctx->indent++;
        emit(ctx, "if (BEBOP_WIRE_UNLIKELY((size_t)count%d > bebop_wire_reader_remaining(rd) / %u)) return BEBOP_RESULT_MALFORMED;",
             id, stride);
        emit(ctx, "bebop_wire_reader_skip(rd, (size_t)count%d * %u);", id, stride);
        ctx->indent--;
        emit(ctx, "}");
        return;
      }
      if (ctx->in_view_check) {
        char entries[48];
        const char* block_kind = "BEBOP_VIEW_INDEX_OFFSETS";
        if (has_child) {
          block_kind = "BEBOP_VIEW_INDEX_MAP_ENTRIES";
          width = 12;
        }
        emit(ctx, "if (BEBOP_WIRE_UNLIKELY(%s == UINT32_MAX)) return BEBOP_RESULT_MALFORMED;", count);
        snprintf(entries, sizeof(entries), "(size_t)%s + 1", count);
        gen_view_check_table(ctx, id, block_kind, entries);
        emit(ctx, "Bebop_ViewMapKey previous%d;", id);
      }
      emit(ctx, "Bebop_ViewMapTable *lookup%d = NULL;", id);
      emit(ctx, "if (rd->context && (r = bebop_view_prepare_map(rd, count%d, %s, %u, &lookup%d)) != BEBOP_RESULT_OK) return r;",
           id, map_key(key_kind), fixed_stride, id);
    }
    if (!ctx->in_view_check && fixed_stride != 0) {
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY((size_t)count%d > bebop_wire_reader_remaining(rd) / %u)) return "
          "BEBOP_RESULT_MALFORMED;",
          id,
          fixed_stride
      );
      if (ctx->in_view_read) {
        emit(ctx, "if (!lookup%d) {", id);
        ctx->indent++;
      }
      emit(ctx, "bebop_wire_reader_skip(rd, (size_t)count%d * %u);", id, fixed_stride);
      if (ctx->in_view_read) {
        ctx->indent--;
        emit(ctx, "} else {");
        ctx->indent++;
        emit(ctx, "for (uint32_t row = 0; row < count%d; ++row) {", id);
        ctx->indent++;
        emit(ctx, "if ((r = bebop_view_prepare_map_key(rd, lookup%d, row)) != BEBOP_RESULT_OK) return r;", id);
        if (value_size != 0) {
          emit(ctx, "bebop_wire_reader_skip(rd, %u);", value_size);
        }
        ctx->indent--;
        emit(ctx, "}");
        ctx->indent--;
        emit(ctx, "}");
        emit(ctx, "if (lookup%d && (r = bebop_view_finish_map(rd, lookup%d)) != BEBOP_RESULT_OK) return r;", id, id);
      }
      return;
    }
    emit(ctx, "for (uint32_t %s = 0; %s < %s; ++%s) {", row, row, count, row);
    ctx->indent++;
    if (ctx->in_view_check) {
      gen_view_check_offset(ctx, id, row, width, 0, "bebop_wire_reader_data(rd)");
      emit(ctx, "if ((r = bebop_view_index_read_ordered_key(rd, lookup%d, %s, %s, &previous%d)) != BEBOP_RESULT_OK) return r;",
           id, map_key(key_kind), row, id);
      if (has_child) {
        gen_view_check_offset(ctx, id, row, width, 4, "bebop_wire_reader_data(rd)");
        gen_view_check_child(ctx, id, row, width, "true");
      }
    } else {
      if (ctx->in_view_read) {
        emit(ctx, "if (lookup%d) {", id);
        ctx->indent++;
        emit(ctx, "if ((r = bebop_view_prepare_map_key(rd, lookup%d, %s)) != BEBOP_RESULT_OK) return r;", id, row);
        ctx->indent--;
        emit(ctx, "} else {");
        ctx->indent++;
      }
      gen_view_skip_type(ctx, key, unique);
      if (ctx->in_view_read) {
        ctx->indent--;
        emit(ctx, "}");
      }
    }
    gen_view_skip_type(ctx, value, unique);
    ctx->indent--;
    emit(ctx, "}");
    if (ctx->in_view_check) {
      gen_view_check_offset(ctx, id, count, width, 0, "bebop_wire_reader_data(rd)");
    }
    if (ctx->in_view_read) {
      emit(ctx, "if (lookup%d && (r = bebop_view_finish_map(rd, lookup%d)) != BEBOP_RESULT_OK) return r;", id, id);
    }
  }
}

static void gen_view_read(gen_ctx_t* ctx, const bebop_descriptor_def_t* def, bool checked_index)
{
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, bebop_descriptor_def_fqn(def)));
  const bebop_def_kind_t kind = bebop_descriptor_def_kind(def);
  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE * 2];
  const char* suffix = "";
  const char* args = "";
  if (checked_index) {
    suffix = "_index";
    args = ", Bebop_ViewIndexCheck *check";
  }
  snprintf(fn_name, sizeof(fn_name), "%s_view_read%s", name, suffix);
  snprintf(sig, sizeof(sig), "Bebop_Reader *rd, %s_View *out%s", name, args);
  const bool needs_guard = definition_view_depth(ctx, def, 0) >= GEN_STACK_DEPTH;
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "#ifdef BEBOP_WIRE_GENERATED_IMPLEMENTATION");
    emit(ctx, "BEBOP_WIRE_HOT Bebop_Result %s(%s);", fn_name, sig);
    if (needs_guard) {
      emit(ctx, "BEBOP_WIRE_HOT Bebop_Result %s_depth(%s, uint32_t view_depth);", fn_name, sig);
    }
    emit(ctx, "#endif");
    return;
  }
  if (needs_guard) {
    emit(ctx, "BEBOP_WIRE_HOT Bebop_Result %s_depth(%s, uint32_t view_depth) {", fn_name, sig);
  } else {
    if (!emit_fn_start_ex(ctx, "BEBOP_WIRE_HOT", "Bebop_Result", fn_name, sig)) {
      return;
    }
  }
  ctx->indent++;
  emit(ctx, "if (!rd || !out) return BEBOP_RESULT_NULL;");
  if (def_has_view_cursor(ctx, def)) {
    emit(ctx, "out->index = (Bebop_ViewIndexCursor) {0};");
  }
  if (needs_guard) {
    emit(ctx, "if (view_depth >= BEBOP_WIRE_DEFAULT_MAX_DECODE_DEPTH) {");
    ctx->indent++;
    emit(ctx, "return BEBOP_RESULT_MALFORMED;");
    ctx->indent--;
    emit(ctx, "}");
  }
  ctx->in_view_depth = needs_guard;
  ctx->in_view_read = true;
  ctx->in_view_check = checked_index;
  if (kind == BEBOP_DEF_MESSAGE) {
    emit(ctx, "const uint8_t *start = bebop_wire_reader_data(rd);");
    emit(ctx, "Bebop_MessageIndex index;");
    emit(ctx, "Bebop_Result r = bebop_reader_read_message_index(rd, &index);");
    emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
    emit(ctx, "Bebop_Reader *message_reader = rd;");
    int unique = 0;
    uint32_t field_count = bebop_descriptor_def_field_count(def);
    message_field_entry_t* sorted = NULL;
    char end_row[24];
    snprintf(end_row, sizeof(end_row), "%u", field_count);
    if (checked_index) {
      sorted = message_fields_by_tag(def, &field_count);
      char entries[24];
      snprintf(entries, sizeof(entries), "%u", field_count + 1);
      gen_view_check_table(ctx, 0, "BEBOP_VIEW_INDEX_RECORDS", entries);
      unique = 1;
    }
    for (uint32_t i = 0; i < field_count; i++) {
      const bebop_descriptor_field_t* field = bebop_descriptor_def_field_at(def, i);
      if (sorted) {
        field = sorted[i].field;
      }
      char row[24];
      snprintf(row, sizeof(row), "%u", i);
      if (field_is_deprecated(field)) {
        if (checked_index) {
          gen_view_check_offset(ctx, 0, row, 8, 0, "NULL");
          gen_view_check_child(ctx, 0, row, 8, "false");
        }
        continue;
      }
      emit(ctx, "Bebop_View field%u;", i);
      emit(ctx, "bool present%u;", i);
      emit(
          ctx,
          "if ((r = bebop_message_index_field(&index, %u, &field%u, &present%u)) != "
          "BEBOP_RESULT_OK) return r;",
          bebop_descriptor_field_index(field),
          i,
          i
      );
      if (checked_index) {
        char position[64];
        char present[24];
        snprintf(position, sizeof(position), "present%u ? field%u.data : NULL", i, i);
        snprintf(present, sizeof(present), "false");
        if (type_has_view_index(ctx, bebop_descriptor_field_type(field))) {
          snprintf(present, sizeof(present), "present%u", i);
        }
        gen_view_check_offset(ctx, 0, row, 8, 0, position);
        gen_view_check_child(ctx, 0, row, 8, present);
      }
      emit(ctx, "if (present%u) {", i);
      ctx->indent++;
      emit(ctx, "Bebop_Reader field_reader%u;", i);
      emit(
          ctx,
          "if ((r = bebop_reader_init(&field_reader%u, message_reader->context, field%u)) != "
          "BEBOP_RESULT_OK) return r;",
          i,
          i
      );
      emit(ctx, "rd = &field_reader%u;", i);
      gen_view_skip_type(ctx, bebop_descriptor_field_type(field), &unique);
      emit(ctx, "if (bebop_wire_reader_remaining(rd) != 0) return BEBOP_RESULT_MALFORMED;");
      emit(ctx, "rd = message_reader;");
      ctx->indent--;
      emit(ctx, "}");
    }
    emit(ctx, "out->data = start;");
    if (checked_index) {
      gen_view_check_offset(ctx, 0, end_row, 8, 0, "index.boundaries");
    }
    free(sorted);
    emit(ctx, "out->length = (size_t)(bebop_wire_reader_data(message_reader) - start);");
    emit(ctx, "return BEBOP_RESULT_OK;");
  } else if (kind == BEBOP_DEF_UNION) {
    emit(ctx, "const uint8_t *start = bebop_wire_reader_data(rd);");
    emit(ctx, "uint32_t body_length;");
    emit(ctx, "Bebop_Result r = bebop_reader_read_length(rd, &body_length);");
    emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
    emit(ctx, "if (body_length < 1) return BEBOP_RESULT_MALFORMED;");
    emit(ctx, "const uint8_t *outer_end;");
    emit(ctx, "if ((r = bebop_reader_push_limit(rd, body_length, &outer_end)) != BEBOP_RESULT_OK) "
              "return r;");
    emit(ctx, "uint8_t discriminator;");
    emit(ctx, "if ((r = bebop_reader_read_byte(rd, &discriminator)) != BEBOP_RESULT_OK) return r;");
    if (checked_index) {
      gen_view_check_table(ctx, 0, "BEBOP_VIEW_INDEX_RECORDS", "2");
      gen_view_check_offset(ctx, 0, "0", 8, 0, "bebop_wire_reader_data(rd)");
    }
    emit(ctx, "switch (discriminator) {");
    ctx->indent++;
    const uint32_t branch_count = bebop_descriptor_def_branch_count(def);
    for (uint32_t i = 0; i < branch_count; i++) {
      const bebop_descriptor_branch_t* branch = bebop_descriptor_def_branch_at(def, i);
      const char* type_fqn = bebop_descriptor_branch_type_ref_fqn(branch);
      if (!type_fqn) {
        type_fqn = bebop_descriptor_branch_inline_fqn(branch);
      }
      emit(ctx, "case %u: {", bebop_descriptor_branch_discriminator(branch));
      ctx->indent++;
      if (checked_index) {
        const bebop_descriptor_def_t* branch_def = find_def(ctx, type_fqn);
        const char* present = "false";
        if (def_has_view_cursor(ctx, branch_def)) {
          present = "true";
        }
        gen_view_check_child(ctx, 0, "0", 8, present);
      }
      emit(ctx, "%s_View branch;", type_name(ctx, type_fqn));
      emit_nested_view_read(ctx, type_fqn, "&branch", false);
      emit(ctx, "if (bebop_wire_reader_remaining(rd) != 0) return BEBOP_RESULT_MALFORMED;");
      emit(ctx, "break;");
      ctx->indent--;
      emit(ctx, "}");
    }
    emit(ctx, "default:");
    ctx->indent++;
    if (checked_index) {
      gen_view_check_child(ctx, 0, "0", 8, "false");
    }
    emit(ctx, "bebop_wire_reader_skip(rd, bebop_wire_reader_remaining(rd));");
    emit(ctx, "break;");
    ctx->indent--;
    ctx->indent--;
    emit(ctx, "}");
    if (checked_index) {
      gen_view_check_offset(ctx, 0, "1", 8, 0, "bebop_wire_reader_data(rd)");
    }
    emit(ctx, "bebop_reader_pop_limit(rd, outer_end);");
    emit(ctx, "out->data = start;");
    emit(ctx, "out->length = (size_t)body_length + BEBOP_WIRE_SIZE_LEN;");
    emit(ctx, "return BEBOP_RESULT_OK;");
  } else if (!checked_index && def_has_fixed_wire_size(ctx, def)) {
    const uint32_t fixed_size = bebop_descriptor_def_fixed_size(def);
    emit(ctx, "const uint8_t *start = bebop_wire_reader_data(rd);");
    if (fixed_size != 0) {
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY(bebop_wire_reader_remaining(rd) < %u)) return "
          "BEBOP_RESULT_MALFORMED;",
          fixed_size
      );
      emit(ctx, "bebop_wire_reader_skip(rd, %u);", fixed_size);
    }
    emit(ctx, "out->data = start;");
    emit(ctx, "out->length = %u;", fixed_size);
    emit(ctx, "return BEBOP_RESULT_OK;");
  } else {
    emit(ctx, "const uint8_t *start = bebop_wire_reader_data(rd);");
    emit(ctx, "Bebop_Result r;");
    emit(ctx, "BEBOP_WIRE_UNUSED(r);");
    int unique = 0;
    const uint32_t field_count = bebop_descriptor_def_field_count(def);
    if (checked_index) {
      char entries[24];
      snprintf(entries, sizeof(entries), "%u", field_count + 1);
      gen_view_check_table(ctx, 0, "BEBOP_VIEW_INDEX_RECORDS", entries);
      unique = 1;
    }
    for (uint32_t i = 0; i < field_count; i++) {
      const bebop_descriptor_type_t* type =
          bebop_descriptor_field_type(bebop_descriptor_def_field_at(def, i));
      if (checked_index) {
        char row[24];
        const char* present = "false";
        if (type_has_view_index(ctx, type)) {
          present = "true";
        }
        snprintf(row, sizeof(row), "%u", i);
        gen_view_check_offset(ctx, 0, row, 8, 0, "bebop_wire_reader_data(rd)");
        gen_view_check_child(ctx, 0, row, 8, present);
      }
      gen_view_skip_type(ctx, type, &unique);
    }
    if (checked_index) {
      char end_row[24];
      snprintf(end_row, sizeof(end_row), "%u", field_count);
      gen_view_check_offset(ctx, 0, end_row, 8, 0, "bebop_wire_reader_data(rd)");
    }
    emit(ctx, "out->data = start;");
    emit(ctx, "out->length = (size_t)(bebop_wire_reader_data(rd) - start);");
    emit(ctx, "return BEBOP_RESULT_OK;");
  }
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  ctx->in_view_depth = false;
  ctx->in_view_read = false;
  ctx->in_view_check = false;
  if (needs_guard) {
    emit(ctx, "BEBOP_WIRE_HOT Bebop_Result %s(%s) {", fn_name, sig);
    ctx->indent++;
    if (checked_index) {
      emit(ctx, "return %s_depth(rd, out, check, 0);", fn_name);
    } else {
      emit(ctx, "return %s_depth(rd, out, 0);", fn_name);
    }
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);
  }
}

static void gen_view_init(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, bebop_descriptor_def_fqn(def)));
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "//! Validate the encoded value and borrow its storage.");
    emit(ctx, "Bebop_Result %s_view(Bebop_View encoded, %s_View *out);", name, name);
    return;
  }
  emit(ctx, "Bebop_Result %s_view(Bebop_View encoded, %s_View *out) {", name, name);
  ctx->indent++;
  emit(ctx, "if ((!encoded.data && encoded.length != 0) || !out) {");
  ctx->indent++;
  emit(ctx, "return BEBOP_RESULT_NULL;");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "Bebop_Reader rd;");
  emit(ctx, "Bebop_Result r = bebop_reader_init(&rd, NULL, encoded);");
  emit(ctx, "if (r != BEBOP_RESULT_OK) {");
  ctx->indent++;
  emit(ctx, "return r;");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "%s_View view;", name);
  emit(ctx, "if ((r = %s_view_read(&rd, &view)) != BEBOP_RESULT_OK) {", name);
  ctx->indent++;
  emit(ctx, "return r;");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "if (bebop_wire_reader_remaining(&rd) != 0) {");
  ctx->indent++;
  emit(ctx, "return BEBOP_RESULT_MALFORMED;");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "*out = view;");
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_view_from_index(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  uint64_t id[2];
  if (!bebop_descriptor_def_view_index_id(def, id)) {
    return;
  }
  const char* name = type_name(ctx, bebop_descriptor_def_fqn(def));
  char fn_name[GEN_PATH_SIZE], signature[GEN_PATH_SIZE * 2];
  snprintf(fn_name, sizeof(fn_name), "%s_view_from_index", name);
  snprintf(signature, sizeof(signature),
           "Bebop_View payload, Bebop_ViewIndexInput metadata, Bebop_ViewIndexReader *index, %s_View *out", name);
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "//! Borrow payload and index storage. Keep index and both byte buffers alive.");
    emit(ctx, "//! Checked open validates that the index matches the payload.");
  }
  if (!emit_fn_start_ex(ctx, NULL, "Bebop_Result", fn_name, signature)) {
    return;
  }
  ctx->indent++;
  emit(ctx, "if (!index || !out) return BEBOP_RESULT_NULL;");
  gen_view_index_id(ctx, id);
  emit(ctx, "Bebop_ViewIndexReader parsed = {.payload = payload, .root_offset = BEBOP_VIEW_INDEX_NONE};");
  emit(ctx, "Bebop_Result r;");
  const bool fixed_struct = def_has_fixed_wire_size(ctx, def);
  emit(ctx, "if (metadata.bytes.data || metadata.bytes.length || !metadata.map_lookup) {");
  ctx->indent++;
  emit(ctx, "Bebop_ViewIndexInput header = metadata;");
  emit(ctx, "header.trusted = true;");
  emit(ctx, "r = bebop_view_index_open(&parsed, header, payload, schema_id);");
  emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
  if (fixed_struct) {
    emit(ctx, "if (parsed.root_offset != BEBOP_VIEW_INDEX_NONE) return BEBOP_RESULT_MALFORMED;");
  } else {
    emit(ctx, "if (parsed.root_offset == BEBOP_VIEW_INDEX_NONE) return BEBOP_RESULT_MALFORMED;");
  }
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "%s_View view;", name);
  if (fixed_struct) {
    emit(ctx, "Bebop_Reader reader;");
    emit(ctx, "if ((r = bebop_reader_init(&reader, NULL, parsed.payload)) != BEBOP_RESULT_OK) return r;");
    emit(ctx, "parsed.payload.data = reader.start;");
    emit(ctx, "if ((r = %s_view_read(&reader, &view)) != BEBOP_RESULT_OK) return r;", name);
    emit(ctx, "if (bebop_wire_reader_remaining(&reader) != 0) return BEBOP_RESULT_MALFORMED;");
    emit(ctx, "*index = parsed;");
    emit(ctx, "*out = view;");
    emit(ctx, "return BEBOP_RESULT_OK;");
  } else {
    emit(ctx, "if (metadata.map_lookup || !metadata.trusted) {");
    ctx->indent++;
    emit(ctx, "Bebop_Reader reader;");
    emit(ctx, "if ((r = bebop_reader_init(&reader, NULL, parsed.payload)) != BEBOP_RESULT_OK) return r;");
    emit(ctx, "parsed.payload.data = reader.start;");
    emit(ctx, "if (metadata.map_lookup && (r = bebop_view_prepare_maps(&parsed, &reader, metadata.map_lookup)) != BEBOP_RESULT_OK) return r;");
    emit(ctx, "if (!metadata.trusted && parsed.root_offset != BEBOP_VIEW_INDEX_NONE) {");
    ctx->indent++;
    emit(ctx, "Bebop_ViewIndexCheck check = {.reader = &parsed, .next = parsed.root_offset};");
    emit(ctx, "r = %s_view_read_index(&reader, &view, &check);", name);
    emit(ctx, "if (r == BEBOP_RESULT_OK) r = bebop_view_index_check_finish(&check);");
    ctx->indent--;
    emit(ctx, "} else {");
    ctx->indent++;
    emit(ctx, "r = %s_view_read(&reader, &view);", name);
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "if (metadata.map_lookup) bebop_view_finish_maps(&reader);");
    emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
    emit(ctx, "if (bebop_wire_reader_remaining(&reader) != 0) return BEBOP_RESULT_MALFORMED;");
    ctx->indent--;
    emit(ctx, "} else {");
    ctx->indent++;
    emit(ctx, "view = (%s_View) {.data = parsed.payload.data, .length = parsed.payload.length};", name);
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "*index = parsed;");
    emit(ctx, "if (parsed.root_offset != BEBOP_VIEW_INDEX_NONE || parsed.map_lookups) {");
    ctx->indent++;
    emit(ctx, "view.index = (Bebop_ViewIndexCursor) {.reader = index, .block = parsed.root_offset};");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "*out = view;");
    emit(ctx, "return BEBOP_RESULT_OK;");
  }
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static bool view_field_name_reserved(
    const bebop_descriptor_def_t* def, const bebop_descriptor_field_t* field, const char* name
)
{
  static const char* const record_names[] = {
      "view", "view_from_index", "view_read", "view_read_depth", "view_read_index",
      "view_read_index_depth", "encode", "encode_to", "encoded_size", "decode", "decode_body",
      "decode_reader", "read", "write_indexed", "type_info", "refl_descriptor",
  };
  for (size_t i = 0; i < sizeof(record_names) / sizeof(*record_names); ++i) {
    if (strcmp(name, record_names[i]) == 0) {
      return true;
    }
  }
  const bebop_descriptor_type_t* field_type = bebop_descriptor_field_type(field);
  const bebop_type_kind_t field_kind = bebop_descriptor_type_kind(field_type);
  if (!is_byte_sequence(field_type)
      && (field_kind == BEBOP_TYPE_ARRAY || field_kind == BEBOP_TYPE_FIXED_ARRAY
          || field_kind == BEBOP_TYPE_MAP))
  {
    const size_t name_len = strlen(name);
    for (size_t i = 0; i < sizeof(record_names) / sizeof(*record_names); ++i) {
      if (strncmp(record_names[i], name, name_len) == 0) {
        const char* suffix = record_names[i] + name_len;
        if (strcmp(suffix, "_index") == 0 || strcmp(suffix, "_iter") == 0
            || strcmp(suffix, "_next") == 0 || strcmp(suffix, "_at") == 0
            || (field_kind == BEBOP_TYPE_MAP
                && (strcmp(suffix, "_find") == 0 || strcmp(suffix, "_entry") == 0)))
        {
          return true;
        }
      }
    }
  }
  const bool message = bebop_descriptor_def_kind(def) == BEBOP_DEF_MESSAGE;
  const uint32_t count = bebop_descriptor_def_field_count(def);
  for (uint32_t i = 0; i < count; ++i) {
    const bebop_descriptor_field_t* other = bebop_descriptor_def_field_at(def, i);
    if (other == field) {
      continue;
    }
    const char* base = bebop_descriptor_field_name(other);
    if (strcmp(name, base) == 0 || (message && strncmp(name, "has_", 4) == 0
                                  && strcmp(name + 4, base) == 0)) {
      return true;
    }
    const bebop_descriptor_type_t* type = bebop_descriptor_field_type(other);
    const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
    const size_t length = strlen(base);
    if (strncmp(name, base, length) != 0 || is_byte_sequence(type)) {
      continue;
    }
    if (kind != BEBOP_TYPE_ARRAY && kind != BEBOP_TYPE_FIXED_ARRAY && kind != BEBOP_TYPE_MAP) {
      continue;
    }
    const char* suffix = name + length;
    if (strcmp(suffix, "_index") == 0 || strcmp(suffix, "_iter") == 0
        || strcmp(suffix, "_next") == 0 || strcmp(suffix, "_at") == 0
        || (kind == BEBOP_TYPE_MAP
            && (strcmp(suffix, "_find") == 0 || strcmp(suffix, "_entry") == 0))) {
      return true;
    }
  }
  return false;
}

static void view_field_name(
    const bebop_descriptor_def_t* def, const bebop_descriptor_field_t* field,
    char out[GEN_PATH_SIZE]
)
{
  const char* base = bebop_descriptor_field_name(field);
  snprintf(out, GEN_PATH_SIZE, "%s", base);
  if (!view_field_name_reserved(def, field, out)) {
    return;
  }
  snprintf(out, GEN_PATH_SIZE, "%.200s_field", base);
  for (unsigned i = 2; view_field_name_reserved(def, field, out); ++i) {
    snprintf(out, GEN_PATH_SIZE, "%.200s_field_%u", base, i);
  }
}

static void gen_message_view_getter(
    gen_ctx_t* ctx,
    const char* owner,
    const bebop_descriptor_field_t* field,
    bool indexed,
    uint32_t slot,
    const char* member
)
{
  const bebop_descriptor_type_t* type = bebop_descriptor_field_type(field);
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);

  char out_type[GEN_PATH_SIZE];
  if (is_byte_sequence(type)) {
    snprintf(out_type, sizeof(out_type), "Bebop_Bytes");
  } else if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY) {
    snprintf(out_type, sizeof(out_type), "Bebop_SequenceView");
  } else if (kind == BEBOP_TYPE_MAP) {
    snprintf(out_type, sizeof(out_type), "Bebop_MapView");
  } else if (kind == BEBOP_TYPE_DEFINED && !type_is_enum(ctx, type)) {
    snprintf(
        out_type, sizeof(out_type), "%s_View", type_name(ctx, bebop_descriptor_type_fqn(type))
    );
  } else {
    get_ctype_str(ctx, type, out_type, sizeof(out_type));
  }

  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE * 2];
  snprintf(fn_name, sizeof(fn_name), "%s_%s", owner, member);
  snprintf(sig, sizeof(sig), "%s_View view", owner);
  if (ctx->emit_mode == GEN_EMIT_DECL && !is_byte_sequence(type)
      && (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY || kind == BEBOP_TYPE_MAP))
  {
    emit(ctx, "BEBOP_WIRE_HOT %s %s(%s);", out_type, fn_name, sig);
    char has_name[GEN_PATH_SIZE];
    snprintf(has_name, sizeof(has_name), "%s_has_%s", owner, member);
    emit(ctx, "BEBOP_WIRE_HOT bool %s(%s_View view);", has_name, owner);
    return;
  }
  if (!emit_fn_start_ex(ctx, "BEBOP_WIRE_HOT", out_type, fn_name, sig)) {
    char has_name[GEN_PATH_SIZE];
    snprintf(has_name, sizeof(has_name), "%s_has_%s", owner, member);
    emit(ctx, "BEBOP_WIRE_HOT bool %s(%s_View view);", has_name, owner);
    return;
  }
  if (field_is_deprecated(field)) {
    ctx->indent++;
    emit(ctx, "BEBOP_WIRE_UNUSED(view);");
    emit(ctx, "return (%s) {0};", out_type);
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);
    snprintf(fn_name, sizeof(fn_name), "%s_has_%s", owner, member);
    if (emit_fn_start_ex(ctx, "BEBOP_WIRE_HOT", "bool", fn_name, sig)) {
      ctx->indent++;
      emit(ctx, "BEBOP_WIRE_UNUSED(view);");
      emit(ctx, "return false;");
      ctx->indent--;
      emit(ctx, "}");
      emit_nl(ctx);
    }
    return;
  }
  ctx->indent++;
  emit(ctx, "%s out = {0};", out_type);
  emit(ctx, "if (!view.data) return out;");
  emit(ctx, "Bebop_MessageIndex index;");
  emit(
      ctx,
      "if (bebop_message_index_begin(&index, (Bebop_View) {view.data, view.length}) != "
      "BEBOP_RESULT_OK) return out;"
  );
  emit(ctx, "Bebop_View field;");
  emit(ctx, "bool present;");
  emit(
      ctx,
      "Bebop_Result r = bebop_message_index_field(&index, %u, &field, &present);",
      bebop_descriptor_field_index(field)
  );
  emit(ctx, "if (r != BEBOP_RESULT_OK || !present) return out;");
  const bool indexed_field = indexed && type_has_view_index(ctx, type);
  if (indexed_field) {
    emit(ctx, "out.index = view.index;");
    emit(ctx, "if (bebop_view_has_portable_index(view.index)) {");
    ctx->indent++;
    emit(ctx, "r = bebop_view_index_message_field(view.index, field, %u, &out.index);", slot);
    emit(ctx, "if (r != BEBOP_RESULT_OK) return (%s) {0};", out_type);
    ctx->indent--;
    emit(ctx, "}");
  }

  if (is_byte_sequence(type)) {
    emit(ctx, "Bebop_Reader rd;");
    emit(
        ctx,
        "if ((r = bebop_reader_init(&rd, NULL, field)) != BEBOP_RESULT_OK) return (%s) {0};",
        out_type
    );
    if (kind == BEBOP_TYPE_ARRAY) {
      emit(ctx, "uint32_t count;");
      emit(
          ctx,
          "if ((r = bebop_reader_read_u32(&rd, &count)) != BEBOP_RESULT_OK) return (%s) {0};",
          out_type
      );
    } else {
      emit(ctx, "const uint32_t count = %u;", bebop_descriptor_type_fixed_size(type));
    }
    emit(ctx, "if (bebop_wire_reader_remaining(&rd) != count) return (%s) {0};", out_type);
    emit(ctx, "out.data = bebop_wire_reader_data(&rd);");
    emit(ctx, "out.length = count;");
    emit(ctx, "return out;");
  } else if (kind == BEBOP_TYPE_DEFINED && !type_is_enum(ctx, type)) {
    emit(ctx, "out.data = field.data;");
    emit(ctx, "out.length = field.length;");
    emit(ctx, "return out;");
  } else if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_MAP) {
    emit(ctx, "Bebop_Reader rd;");
    emit(
        ctx,
        "if ((r = bebop_reader_init(&rd, NULL, field)) != BEBOP_RESULT_OK) return (%s) {0};",
        out_type
    );
    emit(ctx, "uint32_t count;");
    emit(
        ctx,
        "if ((r = bebop_reader_read_u32(&rd, &count)) != BEBOP_RESULT_OK) return (%s) {0};",
        out_type
    );
    emit(
        ctx,
        "out.%s = (Bebop_View) {bebop_wire_reader_data(&rd), bebop_wire_reader_remaining(&rd)};",
        kind == BEBOP_TYPE_MAP ? "entries" : "elements"
    );
    emit(ctx, "out.count = count;");
    if (indexed_field) {
      const char* content = kind == BEBOP_TYPE_MAP ? "entries" : "elements";
      const char* map = kind == BEBOP_TYPE_MAP ? "true" : "false";
      emit(ctx, "if (bebop_view_has_portable_index(out.index) && bebop_view_index_sequence(&out.index, out.%s, out.count, %s, %u) != BEBOP_RESULT_OK) return (%s) {0};",
           content, map, map_index_stride(ctx, type), out_type);
      if (kind == BEBOP_TYPE_MAP) {
        emit(ctx, "if (out.index.reader && out.index.reader->map_lookups) {");
        ctx->indent++;
        emit(ctx, "out.map_lookup = bebop_view_map_lookup(out.index, out.entries);");
        ctx->indent--;
        emit(ctx, "}");
      }
    }
    emit(ctx, "return out;");
  } else if (kind == BEBOP_TYPE_FIXED_ARRAY) {
    emit(ctx, "out.elements = field;");
    emit(ctx, "out.count = %u;", bebop_descriptor_type_fixed_size(type));
    if (indexed_field) {
      emit(ctx, "if (bebop_view_has_portable_index(out.index) && bebop_view_index_sequence(&out.index, out.elements, out.count, false, 0) != BEBOP_RESULT_OK) return (%s) {0};", out_type);
    }
    emit(ctx, "return out;");
  } else {
    const type_info_t* info =
        kind == BEBOP_TYPE_DEFINED ? type_info(enum_base_type(ctx, type)) : type_info(kind);
    emit(ctx, "Bebop_Reader rd;");
    emit(
        ctx,
        "if ((r = bebop_reader_init(&rd, NULL, field)) != BEBOP_RESULT_OK) return (%s) {0};",
        out_type
    );
    if (kind == BEBOP_TYPE_DEFINED) {
      emit(ctx, "%s value;", info->ctype);
      emit(
          ctx,
          "if ((r = %s(&rd, &value)) != BEBOP_RESULT_OK) return (%s) {0};",
          info->wire_get,
          out_type
      );
      emit(ctx, "out = (%s)value;", out_type);
    } else {
      emit(
          ctx,
          "if ((r = %s(&rd, &out)) != BEBOP_RESULT_OK) return (%s) {0};",
          info->wire_get,
          out_type
      );
    }
    emit(ctx, "return bebop_wire_reader_remaining(&rd) == 0 ? out : (%s) {0};", out_type);
  }
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);

  snprintf(fn_name, sizeof(fn_name), "%s_has_%s", owner, member);
  snprintf(sig, sizeof(sig), "%s_View view", owner);
  if (!emit_fn_start_ex(ctx, "BEBOP_WIRE_HOT", "bool", fn_name, sig)) {
    return;
  }
  ctx->indent++;
  emit(ctx, "if (!view.data) return false;");
  emit(ctx, "Bebop_MessageIndex index;");
  emit(
      ctx,
      "if (bebop_message_index_begin(&index, (Bebop_View) {view.data, view.length}) != "
      "BEBOP_RESULT_OK) return false;"
  );
  emit(ctx, "Bebop_View field;");
  emit(ctx, "bool present;");
  emit(
      ctx,
      "return bebop_message_index_field(&index, %u, &field, &present) == BEBOP_RESULT_OK && "
      "present;",
      bebop_descriptor_field_index(field)
  );
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void view_output_type(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, char* out, size_t capacity
)
{
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (is_byte_sequence(type)) {
    snprintf(out, capacity, "Bebop_Bytes");
  } else if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY) {
    snprintf(out, capacity, "Bebop_SequenceView");
  } else if (kind == BEBOP_TYPE_MAP) {
    snprintf(out, capacity, "Bebop_MapView");
  } else if (kind == BEBOP_TYPE_DEFINED && !type_is_enum(ctx, type)) {
    snprintf(out, capacity, "%s_View", type_name(ctx, bebop_descriptor_type_fqn(type)));
  } else {
    get_ctype_str(ctx, type, out, capacity);
  }
}

static void gen_view_read_plain_value(
    gen_ctx_t* ctx, const bebop_descriptor_type_t* type, const char* out, int* unique
)
{
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (kind == BEBOP_TYPE_DEFINED && !type_is_enum(ctx, type)) {
    emit_nested_view_read(ctx, bebop_descriptor_type_fqn(type), out, false);
    return;
  }
  if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY) {
    const int id = (*unique)++;
    if (kind == BEBOP_TYPE_ARRAY) {
      emit(ctx, "uint32_t count%d;", id);
      emit(ctx, "if ((r = bebop_reader_read_u32(rd, &count%d)) != BEBOP_RESULT_OK) return r;", id);
    } else {
      emit(ctx, "const uint32_t count%d = %u;", id, bebop_descriptor_type_fixed_size(type));
    }
    emit(ctx, "const uint8_t *start%d = bebop_wire_reader_data(rd);", id);
    if (is_byte_sequence(type)) {
      emit(ctx, "if (bebop_wire_reader_remaining(rd) < count%d) return BEBOP_RESULT_MALFORMED;", id);
      emit(ctx, "bebop_wire_reader_skip(rd, count%d);", id);
      emit(ctx, "(%s)->data = start%d;", out, id);
      emit(ctx, "(%s)->length = count%d;", out, id);
      return;
    }
    const bebop_descriptor_type_t* element = bebop_descriptor_type_element(type);
    const uint32_t element_size = view_fixed_wire_size(ctx, element);
    if (element_size != 0) {
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY((size_t)count%d > bebop_wire_reader_remaining(rd) / %u)) "
          "return BEBOP_RESULT_MALFORMED;",
          id,
          element_size
      );
      emit(ctx, "bebop_wire_reader_skip(rd, (size_t)count%d * %u);", id, element_size);
    } else if (!type_has_zero_wire_size(ctx, element)) {
      emit(ctx, "for (uint32_t i%d = 0; i%d < count%d; i%d++) {", id, id, id, id);
      ctx->indent++;
      gen_view_skip_type(ctx, element, unique);
      ctx->indent--;
      emit(ctx, "}");
    }
    emit(
        ctx,
        "(%s)->elements = (Bebop_View) {start%d, (size_t)(bebop_wire_reader_data(rd) - start%d)};",
        out,
        id,
        id
    );
    emit(ctx, "(%s)->count = count%d;", out, id);
    emit(ctx, "(%s)->offsets = NULL;", out);
    emit(ctx, "(%s)->index = (Bebop_ViewIndexCursor) {0};", out);
    return;
  }
  if (kind == BEBOP_TYPE_MAP) {
    const int id = (*unique)++;
    emit(ctx, "uint32_t count%d;", id);
    emit(ctx, "if ((r = bebop_reader_read_u32(rd, &count%d)) != BEBOP_RESULT_OK) return r;", id);
    emit(ctx, "const uint8_t *start%d = bebop_wire_reader_data(rd);", id);
    const bebop_descriptor_type_t* key = bebop_descriptor_type_key(type);
    const bebop_descriptor_type_t* value = bebop_descriptor_type_value(type);
    const uint32_t key_size = view_fixed_wire_size(ctx, key);
    const uint32_t value_size = view_fixed_wire_size(ctx, value);
    if (key_size != 0 && (value_size != 0 || type_has_zero_wire_size(ctx, value))
        && value_size <= UINT32_MAX - key_size)
    {
      const uint32_t stride = key_size + value_size;
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY((size_t)count%d > bebop_wire_reader_remaining(rd) / %u)) "
          "return BEBOP_RESULT_MALFORMED;",
          id,
          stride
      );
      emit(ctx, "bebop_wire_reader_skip(rd, (size_t)count%d * %u);", id, stride);
    } else {
      emit(ctx, "for (uint32_t i%d = 0; i%d < count%d; i%d++) {", id, id, id, id);
      ctx->indent++;
      gen_view_skip_type(ctx, key, unique);
      gen_view_skip_type(ctx, value, unique);
      ctx->indent--;
      emit(ctx, "}");
    }
    emit(
        ctx,
        "(%s)->entries = (Bebop_View) {start%d, (size_t)(bebop_wire_reader_data(rd) - start%d)};",
        out,
        id,
        id
    );
    emit(ctx, "(%s)->count = count%d;", out, id);
    emit(ctx, "(%s)->offsets = NULL;", out);
    emit(ctx, "(%s)->map_lookup = NULL;", out);
    emit(ctx, "(%s)->index = (Bebop_ViewIndexCursor) {0};", out);
    return;
  }

  const type_info_t* info =
      kind == BEBOP_TYPE_DEFINED ? type_info(enum_base_type(ctx, type)) : type_info(kind);
  if (kind == BEBOP_TYPE_DEFINED) {
    const int id = (*unique)++;
    char output_type[GEN_PATH_SIZE];
    get_ctype_str(ctx, type, output_type, sizeof(output_type));
    emit(ctx, "%s value%d;", info->ctype, id);
    emit(ctx, "if ((r = %s(rd, &value%d)) != BEBOP_RESULT_OK) return r;", info->wire_get, id);
    emit(ctx, "*%s = (%s)value%d;", out, output_type, id);
  } else {
    emit(ctx, "if ((r = %s(rd, %s)) != BEBOP_RESULT_OK) return r;", info->wire_get, out);
  }
}

static void gen_view_read_value(
    gen_ctx_t* ctx,
    const bebop_descriptor_type_t* type,
    const char* out,
    int* unique,
    const char* cursor
)
{
  if (!cursor || !type_has_view_index(ctx, type)) {
    gen_view_read_plain_value(ctx, type, out, unique);
    return;
  }
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  emit(ctx, "if (bebop_view_has_portable_index(%s)) {", cursor);
  ctx->indent++;
  emit(ctx, "(%s)->index = %s;", out, cursor);
  if (kind == BEBOP_TYPE_DEFINED) {
    emit(ctx, "(%s)->data = bebop_wire_reader_data(rd);", out);
    emit(ctx, "(%s)->length = bebop_wire_reader_remaining(rd);", out);
  } else {
    const char* content = kind == BEBOP_TYPE_MAP ? "entries" : "elements";
    const char* map = kind == BEBOP_TYPE_MAP ? "true" : "false";
    if (kind == BEBOP_TYPE_FIXED_ARRAY) {
      emit(ctx, "(%s)->count = %u;", out, bebop_descriptor_type_fixed_size(type));
    } else {
      emit(ctx, "if ((r = bebop_reader_read_u32(rd, &(%s)->count)) != BEBOP_RESULT_OK) return r;", out);
    }
    emit(ctx, "(%s)->%s = bebop_view(bebop_wire_reader_data(rd), bebop_wire_reader_remaining(rd));", out, content);
    emit(ctx, "r = bebop_view_index_sequence(&(%s)->index, (%s)->%s, (%s)->count, %s, %u);",
         out, out, content, out, map, map_index_stride(ctx, type));
    emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
    emit(ctx, "(%s)->offsets = NULL;", out);
    if (kind == BEBOP_TYPE_MAP) {
      emit(ctx, "(%s)->map_lookup = NULL;", out);
      emit(ctx, "if (%s.reader->map_lookups) {", cursor);
      ctx->indent++;
      emit(ctx, "(%s)->map_lookup = bebop_view_map_lookup(%s, (%s)->entries);", out, cursor, out);
      ctx->indent--;
      emit(ctx, "}");
    }
  }
  emit(ctx, "bebop_wire_reader_skip(rd, bebop_wire_reader_remaining(rd));");
  ctx->indent--;
  emit(ctx, "} else {");
  ctx->indent++;
  if (kind == BEBOP_TYPE_MAP) {
    emit(ctx, "if (!%s.reader || !%s.reader->map_lookups || !bebop_view_read_prepared_map(rd, %s, %s)) {",
         cursor, cursor, cursor, out);
    ctx->indent++;
  }
  gen_view_read_plain_value(ctx, type, out, unique);
  emit(ctx, "(%s)->index = %s;", out, cursor);
  if (kind == BEBOP_TYPE_MAP) {
    ctx->indent--;
    emit(ctx, "}");
  }
  ctx->indent--;
  emit(ctx, "}");
}

static void gen_fixed_struct_view_getter(
    gen_ctx_t* ctx,
    const char* owner,
    const bebop_descriptor_def_t* def,
    uint32_t field_index,
    const char* member,
    const char* out_type
)
{
  const bebop_descriptor_field_t* field = bebop_descriptor_def_field_at(def, field_index);
  const bebop_descriptor_type_t* type = bebop_descriptor_field_type(field);
  uint32_t offset = 0;
  for (uint32_t i = 0; i < field_index; i++) {
    offset += view_fixed_wire_size(
        ctx, bebop_descriptor_field_type(bebop_descriptor_def_field_at(def, i))
    );
  }
  const uint32_t field_size = view_fixed_wire_size(ctx, type);
  const uint32_t end_offset = offset + field_size;
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);

  emit(ctx, "BEBOP_WIRE_HOT %s %s_%s(%s_View view) {", out_type, owner, member, owner);
  ctx->indent++;
  if (end_offset == 0) {
    emit(ctx, "if (!view.data) return (%s) {0};", out_type);
  } else {
    emit(ctx, "if (!view.data || view.length < %u) return (%s) {0};", end_offset, out_type);
  }
  if (is_byte_sequence(type)) {
    emit(ctx, "return (Bebop_Bytes) {view.data + %u, %u};", offset, field_size);
  } else if (kind == BEBOP_TYPE_FIXED_ARRAY) {
    emit(
        ctx,
        "return (Bebop_SequenceView) {.elements = bebop_view(view.data + %u, %u), .count = %u};",
        offset,
        field_size,
        bebop_descriptor_type_fixed_size(type)
    );
  } else if (kind == BEBOP_TYPE_DEFINED && !type_is_enum(ctx, type)) {
    emit(ctx, "return (%s) {.data = view.data + %u, .length = %u};", out_type, offset, field_size);
  } else {
    const bebop_type_kind_t base_kind =
        kind == BEBOP_TYPE_DEFINED ? enum_base_type(ctx, type) : kind;
    switch (base_kind) {
      case BEBOP_TYPE_BOOL:
        emit(ctx, "return view.data[%u] != 0;", offset);
        break;
      case BEBOP_TYPE_BYTE:
        emit(ctx, "return (%s)view.data[%u];", out_type, offset);
        break;
      case BEBOP_TYPE_INT8:
        emit(ctx, "return (%s)(int8_t)view.data[%u];", out_type, offset);
        break;
      case BEBOP_TYPE_UINT16:
        emit(ctx, "return (%s)bebop_wire_load_u16(view.data + %u);", out_type, offset);
        break;
      case BEBOP_TYPE_INT16:
        emit(ctx, "return (%s)(int16_t)bebop_wire_load_u16(view.data + %u);", out_type, offset);
        break;
      case BEBOP_TYPE_UINT32:
        emit(ctx, "return (%s)bebop_wire_load_u32(view.data + %u);", out_type, offset);
        break;
      case BEBOP_TYPE_INT32:
        emit(ctx, "return (%s)(int32_t)bebop_wire_load_u32(view.data + %u);", out_type, offset);
        break;
      case BEBOP_TYPE_UINT64:
        emit(ctx, "return (%s)bebop_wire_load_u64(view.data + %u);", out_type, offset);
        break;
      case BEBOP_TYPE_INT64:
        emit(ctx, "return (%s)(int64_t)bebop_wire_load_u64(view.data + %u);", out_type, offset);
        break;
      case BEBOP_TYPE_FLOAT32:
        emit(ctx, "return bebop_wire_load_f32(view.data + %u);", offset);
        break;
      case BEBOP_TYPE_FLOAT64:
        emit(ctx, "return bebop_wire_load_f64(view.data + %u);", offset);
        break;
      default: {
        const type_info_t* info = type_info(base_kind);
        if (!info) {
          break;
        }
        emit(ctx, "const uint8_t *p = view.data + %u;", offset);
        emit(ctx, "Bebop_Reader rd = {p, p, p + %u, NULL};", field_size);
        emit(ctx, "%s out = {0};", out_type);
        emit(ctx, "(void)%s(&rd, &out);", info->wire_get);
        emit(ctx, "return out;");
        break;
      }
    }
  }
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_struct_view_getter(
    gen_ctx_t* ctx, const char* owner, const bebop_descriptor_def_t* def,
    uint32_t field_index, const char* member
)
{
  const bebop_descriptor_field_t* field = bebop_descriptor_def_field_at(def, field_index);
  const bebop_descriptor_type_t* type = bebop_descriptor_field_type(field);
  char out_type[GEN_PATH_SIZE];
  view_output_type(ctx, type, out_type, sizeof(out_type));
  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE * 2];
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "BEBOP_WIRE_HOT %s %s_%s(%s_View view);", out_type, owner, member, owner);
    return;
  }
  if (def_has_fixed_wire_size(ctx, def)) {
    gen_fixed_struct_view_getter(ctx, owner, def, field_index, member, out_type);
    return;
  }
  snprintf(fn_name, sizeof(fn_name), "%s_view_%s", owner, member);
  snprintf(sig, sizeof(sig), "const %s_View *view, %s *out", owner, out_type);
  emit(ctx, "static Bebop_Result %s(%s) {", fn_name, sig);
  ctx->indent++;
  emit(ctx, "if (!view || !out) return BEBOP_RESULT_NULL;");
  const bool indexed = def_has_view_cursor(ctx, def);
  emit(ctx, "Bebop_View field = bebop_view(view->data, view->length);");
  if (indexed) {
    emit(ctx, "Bebop_ViewIndexCursor child = view->index;");
    emit(ctx, "if (bebop_view_has_portable_index(view->index)) {");
    ctx->indent++;
    emit(ctx, "Bebop_Result r = bebop_view_index_range(view->index, field, %u, &field, &child);", field_index);
    emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
    ctx->indent--;
    emit(ctx, "}");
  }
  emit(ctx, "Bebop_Reader reader;");
  emit(ctx, "Bebop_Result r = bebop_reader_init(&reader, NULL, field);");
  emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
  emit(ctx, "Bebop_Reader *rd = &reader;");
  int unique = 0;
  if (indexed && field_index != 0) {
    emit(ctx, "if (!bebop_view_has_portable_index(view->index)) {");
    ctx->indent++;
  }
  uint32_t fixed_skip = 0;
  for (uint32_t i = 0; i < field_index; i++) {
    const bebop_descriptor_type_t* ftype =
        bebop_descriptor_field_type(bebop_descriptor_def_field_at(def, i));
    if (type_has_zero_wire_size(ctx, ftype)) {
      continue;
    }
    const uint32_t fixed_size = view_fixed_wire_size(ctx, ftype);
    if (fixed_size != 0) {
      if (fixed_size > UINT32_MAX - fixed_skip) {
        emit(
            ctx,
            "if (BEBOP_WIRE_UNLIKELY(bebop_wire_reader_remaining(rd) < %u)) return "
            "BEBOP_RESULT_MALFORMED;",
            fixed_skip
        );
        emit(ctx, "bebop_wire_reader_skip(rd, %u);", fixed_skip);
        fixed_skip = 0;
      }
      fixed_skip += fixed_size;
      continue;
    }
    if (fixed_skip != 0) {
      emit(
          ctx,
          "if (BEBOP_WIRE_UNLIKELY(bebop_wire_reader_remaining(rd) < %u)) return "
          "BEBOP_RESULT_MALFORMED;",
          fixed_skip
      );
      emit(ctx, "bebop_wire_reader_skip(rd, %u);", fixed_skip);
      fixed_skip = 0;
    }
    gen_view_skip_type(ctx, ftype, &unique);
  }
  if (fixed_skip != 0) {
    emit(
        ctx,
        "if (BEBOP_WIRE_UNLIKELY(bebop_wire_reader_remaining(rd) < %u)) return "
        "BEBOP_RESULT_MALFORMED;",
        fixed_skip
    );
    emit(ctx, "bebop_wire_reader_skip(rd, %u);", fixed_skip);
  }
  if (indexed && field_index != 0) {
    ctx->indent--;
    emit(ctx, "}");
  }
  const char* cursor = NULL;
  if (indexed) {
    cursor = "child";
  }
  gen_view_read_value(ctx, type, "out", &unique, cursor);
  if (indexed) {
    emit(ctx, "if (bebop_view_has_portable_index(view->index) && bebop_wire_reader_remaining(rd) != 0) return BEBOP_RESULT_MALFORMED;");
  }
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  emit(ctx, "BEBOP_WIRE_HOT %s %s_%s(%s_View view) {", out_type, owner, member, owner);
  ctx->indent++;
  emit(ctx, "%s out = {0};", out_type);
  emit(ctx, "if (%s(&view, &out) != BEBOP_RESULT_OK) return (%s) {0};", fn_name, out_type);
  emit(ctx, "return out;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_collection_view_index(
    gen_ctx_t* ctx, const char* owner, const char* member, const bebop_descriptor_type_t* type
)
{
  const char* view_type = "Bebop_SequenceView";
  const char* data_member = "elements";
  const bebop_descriptor_type_t* first = bebop_descriptor_type_element(type);
  const bebop_descriptor_type_t* second = NULL;
  uint32_t width = 0;
  bool zero_width = false;
  if (bebop_descriptor_type_kind(type) == BEBOP_TYPE_MAP) {
    view_type = "Bebop_MapView";
    data_member = "entries";
    first = bebop_descriptor_type_key(type);
    second = bebop_descriptor_type_value(type);
    const uint32_t key_width = view_fixed_wire_size(ctx, first);
    const uint32_t value_width = view_fixed_wire_size(ctx, second);
    width = 0;
    zero_width = false;
    if (key_width != 0 && (value_width != 0 || type_has_zero_wire_size(ctx, second))
        && key_width <= UINT32_MAX - value_width)
    {
      width = key_width + value_width;
    }
  } else {
    width = view_fixed_wire_size(ctx, first);
    zero_width = type_has_zero_wire_size(ctx, first);
  }
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "//! Attach count + 1 offsets borrowed from caller-owned storage.");
    emit(
        ctx,
        "Bebop_Result %s_%s_index(%s *view, size_t *offsets, size_t capacity);",
        owner,
        member,
        view_type
    );
    return;
  }
  emit(
      ctx,
      "Bebop_Result %s_%s_index(%s *view, size_t *offsets, size_t capacity) {",
      owner,
      member,
      view_type
  );
  ctx->indent++;
  emit(ctx, "if (!view) {");
  ctx->indent++;
  emit(ctx, "return BEBOP_RESULT_NULL;");
  ctx->indent--;
  emit(ctx, "}");
  if (second) {
    emit(ctx,
         "if (bebop_view_has_portable_index(view->index) || view->map_lookup "
         "|| (view->index.reader && view->index.reader->map_lookups)) {");
  } else {
    emit(ctx, "if (bebop_view_has_portable_index(view->index)) {");
  }
  ctx->indent++;
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  if (width != 0 || zero_width) {
    emit(ctx, "BEBOP_WIRE_UNUSED(offsets);");
    emit(ctx, "BEBOP_WIRE_UNUSED(capacity);");
    if (zero_width) {
      emit(ctx, "if (view->%s.length != 0) {", data_member);
    } else {
      emit(
          ctx,
          "if (view->%s.length / %u != view->count || view->%s.length %% %u != 0) {",
          data_member,
          width,
          data_member,
          width
      );
    }
    ctx->indent++;
    emit(ctx, "return BEBOP_RESULT_MALFORMED;");
    ctx->indent--;
    emit(ctx, "}");
  } else {
    emit(ctx, "if (!offsets) {");
    ctx->indent++;
    emit(ctx, "return BEBOP_RESULT_NULL;");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "if (capacity <= view->count) {");
    ctx->indent++;
    emit(ctx, "return BEBOP_RESULT_INVALID;");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "Bebop_Reader reader;");
    emit(ctx, "Bebop_Result r = bebop_reader_init(&reader, NULL, view->%s);", data_member);
    emit(ctx, "if (r != BEBOP_RESULT_OK) {");
    ctx->indent++;
    emit(ctx, "return r;");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "Bebop_Reader *rd = &reader;");
    emit(ctx, "for (uint32_t i = 0; i < view->count; ++i) {");
    ctx->indent++;
    emit(ctx, "offsets[i] = bebop_wire_reader_position(rd);");
    int unique = 0;
    gen_view_skip_type(ctx, first, &unique);
    if (second) {
      gen_view_skip_type(ctx, second, &unique);
    }
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "if (bebop_wire_reader_remaining(rd) != 0) {");
    ctx->indent++;
    emit(ctx, "return BEBOP_RESULT_MALFORMED;");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "offsets[view->count] = view->%s.length;", data_member);
    emit(ctx, "view->offsets = offsets;");
  }
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_view_indexed_reader(
    gen_ctx_t* ctx, const char* data_member, uint32_t width, bool zero_width, bool fences
)
{
  emit(ctx, "Bebop_View slice = view->%s;", data_member);
  if (!fences) {
    emit(ctx, "Bebop_ViewIndexCursor child = view->index;");
    emit(ctx, "if (bebop_view_has_portable_index(view->index)) {");
    ctx->indent++;
    emit(ctx, "Bebop_Result r = bebop_view_index_range(view->index, slice, index, &slice, &child);");
    emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
    ctx->indent--;
    if (strcmp(data_member, "entries") == 0) {
      emit(ctx, "} else if (view->map_lookup) {");
      ctx->indent++;
      emit(ctx, "Bebop_Result r = bebop_view_map_range(view, index, &slice);");
      emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
      ctx->indent--;
    }
    emit(ctx, "} else {");
    ctx->indent++;
  }
  if (width != 0) {
    emit(ctx, "if (index >= slice.length / %u) {", width);
    ctx->indent++;
    emit(ctx, "return BEBOP_RESULT_MALFORMED;");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "slice.data += (size_t)index * %u;", width);
    emit(ctx, "slice.length = %u;", width);
  } else if (!zero_width) {
    emit(ctx, "if (view->offsets) {");
    ctx->indent++;
    emit(ctx, "const size_t start = view->offsets[index];");
    emit(ctx, "const size_t end = view->offsets[(size_t)index + 1];");
    emit(ctx, "if (!slice.data || start > end || end > slice.length) {");
    ctx->indent++;
    emit(ctx, "return BEBOP_RESULT_MALFORMED;");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "slice.data += start;");
    emit(ctx, "slice.length = end - start;");
    ctx->indent--;
    emit(ctx, "}");
  }
  if (!fences) {
    ctx->indent--;
    emit(ctx, "}");
  }
  emit(ctx, "Bebop_Reader reader;");
  emit(ctx, "Bebop_Result r = bebop_reader_init(&reader, NULL, slice);");
  emit(ctx, "if (r != BEBOP_RESULT_OK) {");
  ctx->indent++;
  emit(ctx, "return r;");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "Bebop_Reader *rd = &reader;");
}

static void gen_view_iterator_reader(gen_ctx_t* ctx)
{
  emit(ctx, "Bebop_View slice = iterator->remaining;");
  emit(ctx, "Bebop_ViewIndexCursor child = iterator->index;");
  emit(ctx, "if (bebop_view_has_portable_index(iterator->index)) {");
  ctx->indent++;
  emit(ctx, "Bebop_Result r = bebop_view_index_range(iterator->index, slice, iterator->row, &slice, &child);");
  emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "Bebop_Reader reader;");
  emit(ctx, "Bebop_Result r = bebop_reader_init(&reader, NULL, slice);");
  emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
  emit(ctx, "Bebop_Reader *rd = &reader;");
}

static void gen_view_iterator_advance(gen_ctx_t* ctx)
{
  emit(ctx, "if (bebop_view_has_portable_index(iterator->index)) {");
  ctx->indent++;
  emit(ctx, "if (bebop_wire_reader_remaining(rd) != 0) return BEBOP_RESULT_MALFORMED;");
  emit(ctx, "iterator->row++;");
  ctx->indent--;
  emit(ctx, "} else {");
  ctx->indent++;
  emit(ctx, "iterator->remaining = bebop_view(bebop_wire_reader_data(rd), bebop_wire_reader_remaining(rd));");
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "iterator->remaining_count--;");
}

static void gen_container_view_accessors(
    gen_ctx_t* ctx, const char* owner, const bebop_descriptor_field_t* field, const char* member
)
{
  const bebop_descriptor_type_t* type = bebop_descriptor_field_type(field);
  const bebop_type_kind_t kind = bebop_descriptor_type_kind(type);
  if (is_byte_sequence(type)) {
    return;
  }
  if (kind != BEBOP_TYPE_ARRAY && kind != BEBOP_TYPE_FIXED_ARRAY && kind != BEBOP_TYPE_MAP) {
    return;
  }
  gen_collection_view_index(ctx, owner, member, type);
  char fn_name[GEN_PATH_SIZE], sig[GEN_PATH_SIZE * 2];
  if (kind == BEBOP_TYPE_ARRAY || kind == BEBOP_TYPE_FIXED_ARRAY) {
    const bebop_descriptor_type_t* element = bebop_descriptor_type_element(type);
    char element_type[GEN_PATH_SIZE];
    view_output_type(ctx, element, element_type, sizeof(element_type));
    if (ctx->emit_mode == GEN_EMIT_DECL) {
      emit(
          ctx,
          "BEBOP_WIRE_HOT Bebop_ViewIterator %s_%s_iter(Bebop_SequenceView view);",
          owner,
          member
      );
      emit(
          ctx,
          "BEBOP_WIRE_HOT bool %s_%s_next(Bebop_ViewIterator *iterator, %s *out);",
          owner,
          member,
          element_type
      );
      emit(
          ctx,
          "BEBOP_WIRE_HOT %s %s_%s_at(Bebop_SequenceView view, uint32_t index);",
          element_type,
          owner,
          member
      );
      return;
    }

    snprintf(fn_name, sizeof(fn_name), "%s_view_%s_next", owner, member);
    snprintf(sig, sizeof(sig), "Bebop_ViewIterator *iterator, %s *out", element_type);
    emit(ctx, "static Bebop_Result %s(%s) {", fn_name, sig);
    ctx->indent++;
    gen_view_iterator_reader(ctx);
    int iterator_unique = 0;
    gen_view_read_value(ctx, element, "out", &iterator_unique, "child");
    gen_view_iterator_advance(ctx);
    emit(ctx, "return BEBOP_RESULT_OK;");
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);

    emit(
        ctx, "BEBOP_WIRE_HOT Bebop_ViewIterator %s_%s_iter(Bebop_SequenceView view) {", owner, member
    );
    ctx->indent++;
    emit(
        ctx,
        "return (Bebop_ViewIterator) {.remaining = view.elements, "
        ".remaining_count = view.count, .result = BEBOP_RESULT_OK, .index = view.index};"
    );
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);

    emit(
        ctx,
        "BEBOP_WIRE_HOT bool %s_%s_next(Bebop_ViewIterator *iterator, %s *out) {",
        owner,
        member,
        element_type
    );
    ctx->indent++;
    emit(ctx, "if (!iterator || !out) {");
    ctx->indent++;
    emit(ctx, "if (iterator) iterator->result = BEBOP_RESULT_NULL;");
    emit(ctx, "return false;");
    ctx->indent--;
    emit(ctx, "}");
    emit(
        ctx,
        "if (iterator->result != BEBOP_RESULT_OK || iterator->remaining_count == 0) return false;"
    );
    emit(ctx, "iterator->result = %s(iterator, out);", fn_name);
    emit(ctx, "return iterator->result == BEBOP_RESULT_OK;");
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);

    snprintf(fn_name, sizeof(fn_name), "%s_view_%s_at", owner, member);
    snprintf(
        sig, sizeof(sig), "const Bebop_SequenceView *view, uint32_t index, %s *out", element_type
    );
    emit(ctx, "static Bebop_Result %s(%s) {", fn_name, sig);
    ctx->indent++;
    emit(ctx, "if (!view || !out) return BEBOP_RESULT_NULL;");
    emit(ctx, "if (index >= view->count) return BEBOP_RESULT_INVALID;");
    const uint32_t element_size = view_fixed_wire_size(ctx, element);
    gen_view_indexed_reader(ctx, "elements", element_size, type_has_zero_wire_size(ctx, element), false);
    int unique = 0;
    if (element_size == 0 && !type_has_zero_wire_size(ctx, element)) {
      emit(ctx, "if (!view->offsets && !bebop_view_has_portable_index(view->index)) {");
      ctx->indent++;
      emit(ctx, "for (uint32_t i = 0; i < index; i++) {");
      ctx->indent++;
      gen_view_skip_type(ctx, element, &unique);
      ctx->indent--;
      emit(ctx, "}");
      ctx->indent--;
      emit(ctx, "}");
    }
    gen_view_read_value(ctx, element, "out", &unique, "child");
    emit(ctx, "return BEBOP_RESULT_OK;");
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);
    emit(
        ctx,
        "BEBOP_WIRE_HOT %s %s_%s_at(Bebop_SequenceView view, uint32_t index) {",
        element_type,
        owner,
        member
    );
    ctx->indent++;
    emit(ctx, "%s out = {0};", element_type);
    emit(ctx, "if (%s(&view, index, &out) != BEBOP_RESULT_OK) {", fn_name);
    ctx->indent++;
    emit(ctx, "return (%s) {0};", element_type);
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "return out;");
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);
    return;
  }

  const bebop_descriptor_type_t* key = bebop_descriptor_type_key(type);
  const bebop_descriptor_type_t* value = bebop_descriptor_type_value(type);
  char key_type[GEN_PATH_SIZE], value_type[GEN_PATH_SIZE];
  view_output_type(ctx, key, key_type, sizeof(key_type));
  view_output_type(ctx, value, value_type, sizeof(value_type));
  char entry_type[GEN_PATH_SIZE];
  snprintf(entry_type, sizeof(entry_type), "%s_%s_entry", owner, member);
  const bool enum_key = type_is_enum(ctx, key);
  bebop_type_kind_t key_kind = bebop_descriptor_type_kind(key);
  if (enum_key) {
    key_kind = enum_base_type(ctx, key);
  }
  const char* key_flag = map_key(key_kind);
  const uint32_t fence_stride = map_index_stride(ctx, type);
  if (!key_flag) {
    ctx->error = "unsupported map view key type";
    return;
  }
  char find_signature[GEN_PATH_SIZE * 4];
  snprintf(find_signature, sizeof(find_signature),
           "Bebop_MapView view, %s key, %s *out, bool *found", key_type, value_type);
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "typedef struct {");
    ctx->indent++;
    emit(ctx, "%s key;", key_type);
    emit(ctx, "%s value;", value_type);
    ctx->indent--;
    emit(ctx, "} %s;", entry_type);
    emit(ctx, "BEBOP_WIRE_HOT Bebop_ViewIterator %s_%s_iter(Bebop_MapView view);", owner, member);
    emit(
        ctx,
        "BEBOP_WIRE_HOT bool %s_%s_next(Bebop_ViewIterator *iterator, %s *out);",
        owner,
        member,
        entry_type
    );
    emit(
        ctx,
        "BEBOP_WIRE_HOT %s %s_%s_at(Bebop_MapView view, uint32_t index);",
        entry_type,
        owner,
        member
    );
    emit(ctx, "BEBOP_WIRE_HOT Bebop_Result %s_%s_find(%s);", owner, member, find_signature);
    return;
  }

  snprintf(fn_name, sizeof(fn_name), "%s_view_%s_next", owner, member);
  snprintf(sig, sizeof(sig), "Bebop_ViewIterator *iterator, %s *out", entry_type);
  emit(ctx, "static Bebop_Result %s(%s) {", fn_name, sig);
  ctx->indent++;
  emit(ctx, "%s key = {0};", key_type);
  emit(ctx, "%s value = {0};", value_type);
  gen_view_iterator_reader(ctx);
  int iterator_unique = 0;
  gen_view_read_value(ctx, key, "&key", &iterator_unique, NULL);
  gen_view_read_value(ctx, value, "&value", &iterator_unique, "child");
  emit(ctx, "out->key = key;");
  emit(ctx, "out->value = value;");
  gen_view_iterator_advance(ctx);
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);

  emit(ctx, "BEBOP_WIRE_HOT Bebop_ViewIterator %s_%s_iter(Bebop_MapView view) {", owner, member);
  ctx->indent++;
  if (fence_stride != 0) {
    emit(ctx, "return (Bebop_ViewIterator) {.remaining = view.entries, .remaining_count = view.count, .result = BEBOP_RESULT_OK};");
  } else {
    emit(ctx, "return (Bebop_ViewIterator) {.remaining = view.entries, .remaining_count = view.count, .result = BEBOP_RESULT_OK, .index = view.index};");
  }
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);

  emit(
      ctx,
      "BEBOP_WIRE_HOT bool %s_%s_next(Bebop_ViewIterator *iterator, %s *out) {",
      owner,
      member,
      entry_type
  );
  ctx->indent++;
  emit(ctx, "if (!iterator || !out) {");
  ctx->indent++;
  emit(ctx, "if (iterator) iterator->result = BEBOP_RESULT_NULL;");
  emit(ctx, "return false;");
  ctx->indent--;
  emit(ctx, "}");
  emit(
      ctx,
      "if (iterator->result != BEBOP_RESULT_OK || iterator->remaining_count == 0) return false;"
  );
  emit(ctx, "iterator->result = %s(iterator, out);", fn_name);
  emit(ctx, "return iterator->result == BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);

  snprintf(fn_name, sizeof(fn_name), "%s_view_%s_at", owner, member);
  snprintf(sig, sizeof(sig), "const Bebop_MapView *view, uint32_t index, %s *out, bool read_key", entry_type);
  emit(ctx, "static Bebop_Result %s(%s) {", fn_name, sig);
  ctx->indent++;
  emit(ctx, "if (!view || !out) return BEBOP_RESULT_NULL;");
  emit(ctx, "if (index >= view->count) return BEBOP_RESULT_INVALID;");
  emit(ctx, "%s key = {0};", key_type);
  emit(ctx, "%s value = {0};", value_type);
  const uint32_t key_width = view_fixed_wire_size(ctx, key);
  const uint32_t value_width = view_fixed_wire_size(ctx, value);
  uint32_t entry_width = 0;
  if (key_width != 0 && (value_width != 0 || type_has_zero_wire_size(ctx, value))
      && key_width <= UINT32_MAX - value_width)
  {
    entry_width = key_width + value_width;
  }
  gen_view_indexed_reader(ctx, "entries", entry_width, false, fence_stride != 0);
  int unique = 0;
  if (entry_width == 0) {
    emit(ctx, "if (!bebop_view_has_portable_index(view->index) && !view->map_lookup && !view->offsets) {");
    ctx->indent++;
    emit(ctx, "for (uint32_t i = 0; i < index; i++) {");
    ctx->indent++;
    gen_view_skip_type(ctx, key, &unique);
    gen_view_skip_type(ctx, value, &unique);
    ctx->indent--;
    emit(ctx, "}");
    ctx->indent--;
    emit(ctx, "}");
  }
  emit(ctx, "if (read_key) {");
  ctx->indent++;
  gen_view_read_value(ctx, key, "&key", &unique, NULL);
  ctx->indent--;
  emit(ctx, "} else {");
  ctx->indent++;
  gen_view_skip_type(ctx, key, &unique);
  ctx->indent--;
  emit(ctx, "}");
  gen_view_read_value(ctx, value, "&value", &unique, "child");
  emit(ctx, "out->key = key;");
  emit(ctx, "out->value = value;");
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
  emit(
      ctx,
      "BEBOP_WIRE_HOT %s %s_%s_at(Bebop_MapView view, uint32_t index) {",
      entry_type,
      owner,
      member
  );
  ctx->indent++;
  emit(ctx, "%s out = {0};", entry_type);
  emit(ctx, "if (%s(&view, index, &out, true) != BEBOP_RESULT_OK) {", fn_name);
  ctx->indent++;
  emit(ctx, "return (%s) {0};", entry_type);
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "return out;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);

  emit(ctx, "BEBOP_WIRE_HOT Bebop_Result %s_%s_find(%s) {", owner, member, find_signature);
  ctx->indent++;
  emit(ctx, "if (!out || !found) return BEBOP_RESULT_NULL;");
  emit(ctx, "*found = false;");
  const type_info_t* base = type_info(key_kind);
  const char* search_key = "key";
  if (enum_key) {
    emit(ctx, "const %s target = (%s)key;", base->ctype, base->ctype);
    search_key = "target";
  }
  const bool value_has_index = type_has_view_index(ctx, value);
  if (fence_stride == 0) {
    emit(ctx, "if (bebop_view_has_portable_index(view.index) || view.map_lookup) {");
    ctx->indent++;
  }
  emit(ctx, "uint32_t row;");
  emit(ctx, "bool present;");
  if (fence_stride == 0) {
    emit(ctx, "Bebop_View indexed_value = {0};");
    if (value_has_index) {
      emit(ctx, "Bebop_ViewIndexCursor value_cursor = {0};");
    }
  }
  if (fence_stride != 0) {
    const char* sign_bit = "0";
    if (key_kind == BEBOP_TYPE_INT32) {
      sign_bit = "UINT32_C(0x80000000)";
    }
    emit(ctx, "Bebop_Result r;");
    emit(ctx, "if (view.map_lookup) {");
    ctx->indent++;
    emit(ctx, "r = bebop_view_index_map_key(&view, %s, &%s, %u, &row, &present);",
         key_flag, search_key, fence_stride);
    ctx->indent--;
    emit(ctx, "} else if (bebop_view_has_portable_index(view.index) && view.index.kind == BEBOP_VIEW_INDEX_FENCES) {");
    ctx->indent++;
    emit(ctx, "r = bebop_view_index_search_fences(&view, (uint32_t)%s, %s, %u, &row, &present);",
         search_key, sign_bit, fence_stride);
    ctx->indent--;
    emit(ctx, "} else {");
    ctx->indent++;
    emit(ctx, "r = bebop_view_map_scan_u32(&view, (uint32_t)%s, %u, &row, &present);",
         search_key, fence_stride);
    ctx->indent--;
    emit(ctx, "}");
  } else {
    emit(
        ctx,
        "Bebop_Result r = bebop_view_index_map_value(&view, %s, &%s, 0, &row, &present, "
        "&indexed_value, %s);",
        key_flag,
        search_key,
        value_has_index ? "&value_cursor" : "NULL"
    );
  }
  emit(ctx, "if (r != BEBOP_RESULT_OK || !present) return r;");
  int find_unique = 0;
  if (fence_stride != 0) {
    emit(ctx, "if (!view.entries.data || row >= view.entries.length / %u) return BEBOP_RESULT_MALFORMED;", fence_stride);
    emit(ctx, "const uint8_t *entry = view.entries.data + (size_t)row * %u;", fence_stride);
    if (map_index_word_value(ctx, value)) {
      emit(ctx, "const uint32_t bits = bebop_view_index_word(entry + 4);");
      emit(ctx, "memcpy(out, &bits, sizeof(bits));");
    } else {
      emit(ctx, "Bebop_Reader reader = {entry + 4, entry + 4, entry + %u, NULL};", fence_stride);
      emit(ctx, "Bebop_Reader *rd = &reader;");
      emit(ctx, "%s value = {0};", value_type);
      gen_view_read_value(ctx, value, "&value", &find_unique, NULL);
      emit(ctx, "*out = value;");
    }
  } else {
    emit(ctx, "if (indexed_value.data) {");
    ctx->indent++;
    emit(ctx, "const uint8_t *start = indexed_value.data;");
    emit(ctx, "Bebop_Reader reader = {start, start, start + indexed_value.length, NULL};");
    emit(ctx, "Bebop_Reader *rd = &reader;");
    emit(ctx, "%s value = {0};", value_type);
    gen_view_read_value(ctx, value, "&value", &find_unique, value_has_index ? "value_cursor" : NULL);
    emit(ctx, "if (bebop_wire_reader_remaining(rd) != 0) return BEBOP_RESULT_MALFORMED;");
    emit(ctx, "*out = value;");
    emit(ctx, "*found = true;");
    emit(ctx, "return BEBOP_RESULT_OK;");
    ctx->indent--;
    emit(ctx, "}");
    emit(ctx, "%s entry;", entry_type);
    emit(ctx, "r = %s(&view, row, &entry, false);", fn_name);
    emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
    emit(ctx, "*out = entry.value;");
  }
  emit(ctx, "*found = true;");
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  if (fence_stride != 0) {
    emit_nl(ctx);
    return;
  }
  emit(ctx, "Bebop_Reader reader;");
  emit(ctx, "Bebop_Result r = bebop_reader_init(&reader, NULL, view.entries);");
  emit(ctx, "if (r != BEBOP_RESULT_OK) return r;");
  emit(ctx, "Bebop_Reader *rd = &reader;");
  emit(ctx, "for (uint32_t row = 0; row < view.count; ++row) {");
  ctx->indent++;
  emit(ctx, "%s candidate;", base->ctype);
  emit(ctx, "if ((r = %s(rd, &candidate)) != BEBOP_RESULT_OK) return r;", base->wire_get);
  if (key_kind == BEBOP_TYPE_INT128 || key_kind == BEBOP_TYPE_UINT128
      || key_kind == BEBOP_TYPE_STRING || key_kind == BEBOP_TYPE_UUID)
  {
    emit(ctx, "if (bebop_view_compare_map_key(%s, &candidate, &%s) == 0) {", key_flag, search_key);
  } else {
    emit(ctx, "if (candidate == %s) {", search_key);
  }
  ctx->indent++;
  gen_view_read_value(ctx, value, "out", &unique, NULL);
  emit(ctx, "*found = true;");
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  gen_view_skip_type(ctx, value, &unique);
  ctx->indent--;
  emit(ctx, "}");
  emit(ctx, "return BEBOP_RESULT_OK;");
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);
}

static void gen_union_view_getters(
    gen_ctx_t* ctx, const char* owner, const bebop_descriptor_def_t* def
)
{
  const uint32_t branch_count = bebop_descriptor_def_branch_count(def);
  if (ctx->emit_mode == GEN_EMIT_DECL) {
    emit(ctx, "BEBOP_WIRE_HOT %s_Disc %s_discriminator(%s_View view);", owner, owner, owner);
    for (uint32_t i = 0; i < branch_count; i++) {
      const bebop_descriptor_branch_t* branch = bebop_descriptor_def_branch_at(def, i);
      const char* branch_label = branch_name(branch);
      if (!branch_label) {
        continue;
      }
      const char* type_fqn = bebop_descriptor_branch_type_ref_fqn(branch);
      if (!type_fqn) {
        type_fqn = bebop_descriptor_branch_inline_fqn(branch);
      }
      const char* member = branch_accessor_name(branch);
      const char* branch_type = type_name(ctx, type_fqn);
      emit(ctx, "BEBOP_WIRE_HOT bool %s_has_%s(%s_View view);", owner, member, owner);
      emit(ctx, "BEBOP_WIRE_HOT %s_View %s_%s(%s_View view);", branch_type, owner, member, owner);
    }
    return;
  }

  emit(ctx, "BEBOP_WIRE_HOT %s_Disc %s_discriminator(%s_View view) {", owner, owner, owner);
  ctx->indent++;
  emit(ctx, "Bebop_Reader rd;");
  emit(ctx, "uint8_t discriminator = 0;");
  emit(ctx, "uint32_t body_length;");
  emit(
      ctx,
      "if (bebop_reader_init(&rd, NULL, bebop_view(view.data, view.length)) != "
      "BEBOP_RESULT_OK) return "
      "(%s_Disc)0;",
      owner
  );
  emit(
      ctx,
      "if (bebop_reader_read_length(&rd, &body_length) != BEBOP_RESULT_OK) return (%s_Disc)0;",
      owner
  );
  emit(
      ctx,
      "if (body_length < 1 || body_length != bebop_wire_reader_remaining(&rd)) return (%s_Disc)0;",
      owner
  );
  emit(
      ctx,
      "if (bebop_reader_read_byte(&rd, &discriminator) != BEBOP_RESULT_OK) return (%s_Disc)0;",
      owner
  );
  emit(ctx, "return (%s_Disc)discriminator;", owner);
  ctx->indent--;
  emit(ctx, "}");
  emit_nl(ctx);

  for (uint32_t i = 0; i < branch_count; i++) {
    const bebop_descriptor_branch_t* branch = bebop_descriptor_def_branch_at(def, i);
    const char* branch_label = branch_name(branch);
    if (!branch_label) {
      continue;
    }
    const char* type_fqn = bebop_descriptor_branch_type_ref_fqn(branch);
    if (!type_fqn) {
      type_fqn = bebop_descriptor_branch_inline_fqn(branch);
    }
    const char* member = branch_accessor_name(branch);
    char branch_type[GEN_PATH_SIZE];
    snprintf(branch_type, sizeof(branch_type), "%s", type_name(ctx, type_fqn));
    emit(ctx, "BEBOP_WIRE_HOT bool %s_has_%s(%s_View view) {", owner, member, owner);
    ctx->indent++;
    emit(
        ctx,
        "return %s_discriminator(view) == %u;",
        owner,
        bebop_descriptor_branch_discriminator(branch)
    );
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);
    emit(ctx, "BEBOP_WIRE_HOT %s_View %s_%s(%s_View view) {", branch_type, owner, member, owner);
    ctx->indent++;
    emit(ctx, "%s_View out = {0};", branch_type);
    emit(ctx, "Bebop_Reader rd;");
    emit(ctx, "Bebop_Result r = bebop_reader_init(&rd, NULL, bebop_view(view.data, view.length));");
    emit(ctx, "if (r != BEBOP_RESULT_OK) return out;");
    emit(ctx, "uint32_t body_length;");
    emit(ctx, "uint8_t discriminator;");
    emit(
        ctx, "if ((r = bebop_reader_read_length(&rd, &body_length)) != BEBOP_RESULT_OK) return out;"
    );
    emit(
        ctx,
        "if (body_length < 1 || body_length != bebop_wire_reader_remaining(&rd)) return out;"
    );
    emit(
        ctx, "if ((r = bebop_reader_read_byte(&rd, &discriminator)) != BEBOP_RESULT_OK) return out;"
    );
    emit(
        ctx, "if (discriminator != %u) return out;", bebop_descriptor_branch_discriminator(branch)
    );
    const bebop_descriptor_def_t* branch_def = find_def(ctx, type_fqn);
    if (def_has_view_index(def) && def_has_view_cursor(ctx, branch_def)) {
      emit(ctx, "if (view.index.reader) {");
      ctx->indent++;
      emit(ctx, "Bebop_View bytes = bebop_view(bebop_wire_reader_data(&rd), bebop_wire_reader_remaining(&rd));");
      emit(ctx, "out.index = view.index;");
      emit(ctx, "if (bebop_view_has_portable_index(view.index) && bebop_view_index_union(view.index, bytes, &out.index) != BEBOP_RESULT_OK) return (%s_View) {0};", branch_type);
      emit(ctx, "out.data = bytes.data;");
      emit(ctx, "out.length = bytes.length;");
      emit(ctx, "return out;");
      ctx->indent--;
      emit(ctx, "}");
    }
    emit(
        ctx,
        "if ((r = %s_view_read(&rd, &out)) != BEBOP_RESULT_OK || bebop_wire_reader_remaining(&rd) != 0) return (%s_View) {0};",
        branch_type,
        branch_type
    );
    emit(ctx, "return out;");
    ctx->indent--;
    emit(ctx, "}");
    emit_nl(ctx);
  }
}

static void gen_view(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  const bebop_def_kind_t kind = bebop_descriptor_def_kind(def);
  gen_view_read(ctx, def, false);
  if (def_has_view_cursor(ctx, def)) {
    gen_view_read(ctx, def, true);
  }
  gen_view_init(ctx, def);
  gen_view_from_index(ctx, def);
  if (kind == BEBOP_DEF_STRUCT) {
    char name[GEN_PATH_SIZE];
    snprintf(name, sizeof(name), "%s", type_name(ctx, bebop_descriptor_def_fqn(def)));
    const uint32_t field_count = bebop_descriptor_def_field_count(def);
    for (uint32_t i = 0; i < field_count; i++) {
      const bebop_descriptor_field_t* field = bebop_descriptor_def_field_at(def, i);
      char member[GEN_PATH_SIZE];
      view_field_name(def, field, member);
      gen_struct_view_getter(ctx, name, def, i, member);
      gen_container_view_accessors(ctx, name, field, member);
    }
    return;
  }
  if (kind == BEBOP_DEF_UNION) {
    char name[GEN_PATH_SIZE];
    snprintf(name, sizeof(name), "%s", type_name(ctx, bebop_descriptor_def_fqn(def)));
    gen_union_view_getters(ctx, name, def);
    return;
  }
  if (kind != BEBOP_DEF_MESSAGE) {
    return;
  }
  char name[GEN_PATH_SIZE];
  snprintf(name, sizeof(name), "%s", type_name(ctx, bebop_descriptor_def_fqn(def)));
  uint32_t field_count;
  message_field_entry_t* sorted = message_fields_by_tag(def, &field_count);
  for (uint32_t i = 0; i < field_count; i++) {
    const bebop_descriptor_field_t* field = sorted[i].field;
    char member[GEN_PATH_SIZE];
    view_field_name(def, field, member);
    gen_message_view_getter(ctx, name, field, def_has_view_index(def), i, member);
    gen_container_view_accessors(ctx, name, field, member);
  }
  free(sorted);
}

static void gen_functions(gen_ctx_t* ctx, const bebop_descriptor_def_t* def)
{
  gen_definition_iterator_t iterator;
  gen_definition_iterator_init(&iterator, def);
  const bebop_descriptor_def_t* d;
  while ((d = gen_definition_next(&iterator)) != NULL) {
    bebop_def_kind_t kind = bebop_descriptor_def_kind(d);
    switch (kind) {
      case BEBOP_DEF_STRUCT:
        gen_size_struct(ctx, d);
        gen_encode_struct(ctx, d, false);
        if (def_has_view_index(d)) {
          gen_encode_struct(ctx, d, true);
          gen_encode_to(ctx, d);
        }
        gen_decode_struct(ctx, d);
        gen_view(ctx, d);
        gen_type_info(ctx, d);
        break;
      case BEBOP_DEF_MESSAGE:
        gen_size_message(ctx, d);
        gen_encode_message(ctx, d, false);
        if (def_has_view_index(d)) {
          gen_encode_message(ctx, d, true);
          gen_encode_to(ctx, d);
        }
        gen_decode_message(ctx, d);
        gen_view(ctx, d);
        gen_type_info(ctx, d);
        break;
      case BEBOP_DEF_UNION:
        gen_size_union(ctx, d);
        gen_encode_union(ctx, d, false);
        if (def_has_view_index(d)) {
          gen_encode_union(ctx, d, true);
          gen_encode_to(ctx, d);
        }
        gen_decode_union(ctx, d);
        gen_view(ctx, d);
        gen_type_info(ctx, d);
        break;
      case BEBOP_DEF_CONST:
        gen_const(ctx, d);
        break;
      default:
        break;
    }
  }
}

static uint8_t* read_stdin(size_t* out_len)
{
  size_t cap = 4096, len = 0;
  uint8_t* buf = malloc(cap);
  if (!buf) {
    return NULL;
  }

  while (1) {
    if (len + 1024 > cap) {
      cap *= 2;
      uint8_t* new_buf = realloc(buf, cap);
      if (!new_buf) {
        free(buf);
        return NULL;
      }
      buf = new_buf;
    }
    size_t n = fread(buf + len, 1, cap - len, stdin);
    if (n == 0) {
      break;
    }
    len += n;
  }
  *out_len = len;
  return buf;
}

static bool write_stdout(const uint8_t* data, size_t len)
{
  return fwrite(data, 1, len, stdout) == len;
}

static void* plugin_alloc(void* ptr, size_t old_size, size_t new_size, void* ctx)
{
  (void)old_size;
  (void)ctx;
  if (new_size == 0) {
    free(ptr);
    return NULL;
  }
  return realloc(ptr, new_size);
}

static bebop_file_result_t plugin_file_read(const char* path, void* ctx)
{
  (void)ctx;
  (void)path;
  return (bebop_file_result_t) {.error = "file reading not supported"};
}

static bool plugin_file_exists(const char* path, void* ctx)
{
  (void)ctx;
  (void)path;
  return false;
}

static int send_error(bebop_context_t* ctx, bebop_host_allocator_t* alloc, const char* msg)
{
  bebop_plugin_response_builder_t* b = bebop_plugin_response_builder_create(alloc);
  if (!b) {
    return 1;
  }
  bebop_plugin_response_builder_set_error(b, msg);
  bebop_plugin_response_t* resp = bebop_plugin_response_builder_finish(b);
  if (!resp) {
    return 1;
  }
  const uint8_t* buf = NULL;
  size_t len = 0;
  bebop_status_t status = bebop_plugin_response_encode(ctx, resp, &buf, &len);
  bebop_plugin_response_free(resp);
  if (status != BEBOP_OK) {
    return 1;
  }
  write_stdout(buf, len);
  return 1;
}

static const char* get_basename(const char* path)
{
  if (!path) {
    return NULL;
  }
  const char* slash = strrchr(path, '/');
#ifdef _WIN32
  const char* backslash = strrchr(path, '\\');
  if (backslash && (!slash || backslash > slash)) {
    slash = backslash;
  }
#endif
  return slash ? slash + 1 : path;
}

static char* make_output_name(bebop_host_allocator_t* alloc, const char* path, const char* ext)
{
  if (!path) {
    return NULL;
  }
  const char* basename = get_basename(path);
  size_t len = strlen(basename);
  const char* dot = strrchr(basename, '.');
  size_t base_len = dot ? (size_t)(dot - basename) : len;
  size_t ext_len = strlen(ext);
  size_t out_len = base_len + 1 + ext_len + 1;
  char* out = alloc->alloc(NULL, 0, out_len, alloc->ctx);
  if (!out) {
    return NULL;
  }
  memcpy(out, basename, base_len);
  out[base_len] = '.';
  memcpy(out + base_len + 1, ext, ext_len);
  out[base_len + 1 + ext_len] = '\0';
  return out;
}

static bool path_ends_with(const char* path, const char* suffix)
{
  size_t path_len = strlen(path);
  size_t suffix_len = strlen(suffix);
  if (suffix_len > path_len) {
    return false;
  }
  return strcmp(path + path_len - suffix_len, suffix) == 0;
}

static bool should_generate(const bebop_plugin_request_t* req, const char* schema_path)
{
  if (!schema_path) {
    return false;
  }
  uint32_t file_count = bebop_plugin_request_file_count(req);
  if (file_count == 0) {
    return true;
  }
  for (uint32_t i = 0; i < file_count; i++) {
    const char* file = bebop_plugin_request_file_at(req, i);
    if (!file) {
      continue;
    }
    if (strcmp(schema_path, file) == 0 || path_ends_with(schema_path, file)
        || path_ends_with(file, schema_path))
    {
      return true;
    }
  }
  return false;
}

static void add_file(
    bebop_plugin_response_builder_t* b, bebop_host_allocator_t* alloc, char* name, char* content
)
{
  if (content) {
    size_t length = strlen(content);
    while (length > 0 && content[length - 1] == '\n') {
      length--;
    }
    content[length++] = '\n';
    content[length] = '\0';
  }
  bebop_plugin_response_builder_add_file(b, name ? name : "output.h", content);
  if (name && alloc->alloc) {
    alloc->alloc(name, strlen(name) + 1, 0, alloc->ctx);
  }
  if (content && alloc->alloc) {
    alloc->alloc(content, strlen(content) + 1, 0, alloc->ctx);
  }
}

static void emit_schema_declarations(
    gen_ctx_t* ctx, const bebop_descriptor_schema_t* schema, uint32_t def_count
)
{
  for (uint32_t j = 0; j < def_count; j++) {
    gen_forward_decls(ctx, bebop_descriptor_schema_def_at(schema, j));
  }
  emit_nl(ctx);
  for (uint32_t j = 0; j < def_count; j++) {
    gen_enums_only(ctx, bebop_descriptor_schema_def_at(schema, j));
  }
  for (uint32_t j = 0; j < def_count; j++) {
    gen_container_typedef(ctx, bebop_descriptor_schema_def_at(schema, j));
  }
  for (uint32_t j = 0; j < def_count; j++) {
    gen_typedef(ctx, bebop_descriptor_schema_def_at(schema, j));
  }
  emit_fixed_array_definitions(ctx);
  ctx->emit_mode = GEN_EMIT_DECL;
  for (uint32_t j = 0; j < def_count; j++) {
    gen_functions(ctx, bebop_descriptor_schema_def_at(schema, j));
  }
  if (!ctx->opts.no_reflection) {
    emit_nl(ctx);
    for (uint32_t j = 0; j < def_count; j++) {
      gen_reflection_decl(ctx, bebop_descriptor_schema_def_at(schema, j));
    }
  }
}

static void emit_schema_implementations(
    gen_ctx_t* ctx, const bebop_descriptor_schema_t* schema, uint32_t def_count
)
{
  ctx->emit_mode = GEN_EMIT_IMPL;
  for (uint32_t j = 0; j < def_count; j++) {
    gen_functions(ctx, bebop_descriptor_schema_def_at(schema, j));
  }
  if (!ctx->opts.no_reflection) {
    emit_nl(ctx);
    for (uint32_t j = 0; j < def_count; j++) {
      gen_reflection(ctx, bebop_descriptor_schema_def_at(schema, j));
    }
  }
}

static int generate(
    bebop_context_t* bctx, bebop_host_allocator_t* alloc, const bebop_plugin_request_t* req
)
{
  uint32_t schema_count = bebop_plugin_request_schema_count(req);
  gen_ctx_t ctx;
  ctx_init(&ctx, req);
  if (ctx.error) {
    const char* error = ctx.error;
    ctx_free(&ctx);
    return send_error(bctx, alloc, error);
  }
  ctx.suppress_deprecation = request_has_deprecation(req);

  bebop_plugin_response_builder_t* b = bebop_plugin_response_builder_create(alloc);
  if (!b) {
    return send_error(bctx, alloc, "out of memory");
  }

  for (uint32_t i = 0; i < schema_count; i++) {
    const bebop_descriptor_schema_t* schema = bebop_plugin_request_schema_at(req, i);
    const char* path = bebop_descriptor_schema_path(schema);
    if (!should_generate(req, path)) {
      continue;
    }

    ctx.schema = schema;
    type_set_free(&ctx.array_types);
    ctx.fixed_array_count = 0;
    sb_free(&ctx.out);
    sb_init(&ctx.out);
    ctx.indent = 0;

    uint32_t def_count = bebop_descriptor_schema_def_count(schema);

    switch (ctx.opts.output_mode) {
      case GEN_OUT_UNITY:
        emit_file_header(&ctx, schema);
        emit_schema_declarations(&ctx, schema, def_count);
        emit_schema_implementations(&ctx, schema, def_count);
        emit_file_footer(&ctx);
        add_file(b, alloc, make_output_name(alloc, path, "bb.c"), sb_steal(&ctx.out));
        break;
      case GEN_OUT_SINGLE_HEADER:
        emit_file_header(&ctx, schema);
        emit_schema_declarations(&ctx, schema, def_count);
        emit_single_header_impl_start(&ctx, schema);
        emit_schema_implementations(&ctx, schema, def_count);
        emit_single_header_impl_end(&ctx);
        emit_file_footer(&ctx);
        add_file(b, alloc, make_output_name(alloc, path, "bb.h"), sb_steal(&ctx.out));
        break;
      case GEN_OUT_SPLIT:
      default:
        emit_file_header(&ctx, schema);
        emit_schema_declarations(&ctx, schema, def_count);
        emit_file_footer(&ctx);
        add_file(b, alloc, make_output_name(alloc, path, "bb.h"), sb_steal(&ctx.out));

        sb_init(&ctx.out);
        emit_source_header(&ctx, schema);
        emit_schema_implementations(&ctx, schema, def_count);
        emit_deprecation_pop(&ctx);
        add_file(b, alloc, make_output_name(alloc, path, "bb.c"), sb_steal(&ctx.out));
        break;
    }
  }

  if (ctx.error) {
    const char* err = ctx.error;
    ctx_free(&ctx);
    bebop_plugin_response_builder_free(b);
    return send_error(bctx, alloc, err);
  }

  ctx_free(&ctx);

  bebop_plugin_response_t* resp = bebop_plugin_response_builder_finish(b);
  if (!resp) {
    return send_error(bctx, alloc, "failed to build response");
  }

  const uint8_t* buf = NULL;
  size_t len = 0;
  bebop_status_t status = bebop_plugin_response_encode(bctx, resp, &buf, &len);
  bebop_plugin_response_free(resp);
  if (status != BEBOP_OK) {
    return 1;
  }

  write_stdout(buf, len);
  return 0;
}

int main(void)
{
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif

  bebop_host_allocator_t alloc = {.alloc = plugin_alloc};
  bebop_file_reader_t reader = {.read = plugin_file_read, .exists = plugin_file_exists};
  bebop_host_t host = {.allocator = alloc, .file_reader = reader};

  bebop_context_t* ctx = bebop_context_create(&host);
  if (!ctx) {
    fprintf(stderr, "[bebopc-gen-c] failed to create context\n");
    return 1;
  }

  size_t req_len = 0;
  uint8_t* req_buf = read_stdin(&req_len);
  if (!req_buf || req_len == 0) {
    fprintf(stderr, "[bebopc-gen-c] failed to read request\n");
    bebop_context_destroy(ctx);
    return 1;
  }

  bebop_plugin_request_t* req = NULL;
  bebop_status_t status = bebop_plugin_request_decode(ctx, req_buf, req_len, &req);

  if (status != BEBOP_OK || !req) {
    fprintf(stderr, "[bebopc-gen-c] failed to decode request\n");
    free(req_buf);
    bebop_context_destroy(ctx);
    return 1;
  }

  int result = generate(ctx, &alloc, req);

  bebop_plugin_request_free(req);
  free(req_buf);
  bebop_context_destroy(ctx);

  return result;
}
