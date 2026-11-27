# Bebop wire format

All multi-byte values are little-endian. Counts, lengths, and offsets are unsigned
32-bit integers. An encoded value, including its metadata, occupies at most
`UINT32_MAX` bytes. Values have no alignment padding. The schema identifies
the types, field order, and which types have a fixed wire size.

This revision changes the binary representation of variable-size values. The
producer and consumer must agree on the wire revision before exchanging bytes.

## Primitive types

| Type | Wire size | Encoding |
|------|-----------|----------|
| `bool` | 1 byte | `0x00` = false, any non-zero = true |
| `byte` | 1 byte | Unsigned 8-bit integer |
| `int8` | 1 byte | Signed 8-bit integer, two's complement |
| `int16` | 2 bytes | Signed 16-bit integer, little-endian |
| `uint16` | 2 bytes | Unsigned 16-bit integer, little-endian |
| `int32` | 4 bytes | Signed 32-bit integer, little-endian |
| `uint32` | 4 bytes | Unsigned 32-bit integer, little-endian |
| `int64` | 8 bytes | Signed 64-bit integer, little-endian |
| `uint64` | 8 bytes | Unsigned 64-bit integer, little-endian |
| `int128` | 16 bytes | Signed 128-bit integer, low 8 bytes first |
| `uint128` | 16 bytes | Unsigned 128-bit integer, low 8 bytes first |
| `float16` | 2 bytes | IEEE 754 binary16, little-endian |
| `float32` | 4 bytes | IEEE 754 binary32, little-endian |
| `float64` | 8 bytes | IEEE 754 binary64, little-endian |
| `bfloat16` | 2 bytes | Brain floating point format, little-endian |
| `uuid` | 16 bytes | Raw bytes, RFC 4122 byte order |
| `timestamp` | 16 bytes | See below |
| `duration` | 12 bytes | See below |

### 128-bit integers

128-bit integers are stored as two 64-bit halves:

```
offset 0: low 64 bits (uint64, little-endian)
offset 8: high 64 bits (uint64/int64, little-endian)
```

### timestamp

16 bytes representing a point in time since the Unix epoch (1970-01-01 00:00:00 UTC), with a timezone
offset in signed milliseconds. 

```
offset 0: seconds (int64, little-endian)
offset 8: nanoseconds (int32, little-endian)
offset 12: timezone offset in milliseconds (int32, little-endian)
```

The nanoseconds field should be in the range [0, 999999999].
The offset signed milliseconds should be in the range [-86400000, 86400000]. 

### duration

12 bytes representing a signed time span:

```
offset 0: seconds (int64, little-endian)
offset 8: nanoseconds (int32, little-endian)
```

For negative durations, both seconds and nanoseconds are negative or zero.

## Boundary tables

A boundary table locates values in a contiguous payload. The byte length of the
payload is known before reading it. Each explicit boundary is a four-byte end
offset from the start of the payload. The start of the first slot is zero. The
end of the final slot is the payload length.

For `n` consecutive slots, encode `max(n - 1, 0)` boundaries. They must be
nondecreasing and within the payload. Two equal boundaries describe a slot
that occupies zero bytes. An empty table with no slots has an empty payload.

A slot supplies the exact byte range to its decoder. A decoder must consume
the whole range when decoding a known slot. Its contents never refer to bytes
outside the slot.

## Strings and bytes

A standalone string is `[byte count:u32][bytes][00]`. Its count excludes the
terminator. A string in a boundary-delimited slot omits its byte count and uses
the slot length minus one. The final byte must be zero. Embedded zeros belong
to the string and do not affect its length.

A dynamic byte array in a boundary-delimited slot contains only the bytes.
Its count is the slot length. A standalone dynamic byte array retains its
four-byte count. Fixed byte arrays always contain exactly their declared
number of bytes.

## Enums

An enum occupies the wire width of its declared underlying integer type.
The default underlying type is `uint32`. Flag values have the same layout.

## Arrays

A dynamic array starts with its element count. A fixed array omits this count.
If the element has a fixed wire size, the array then contains the consecutive
elements. This includes zero-size elements and fixed-size structs and arrays.

For variable-size elements and a nonzero count, write:

```text
payload_bytes:u32 | end_offsets:u32[count - 1] | elements
```

Each element is a boundary-delimited slot. An empty dynamic array contains only
its zero count. Fixed array lengths are limited to 65535 elements.

For `string[] = ["cat", "elephant"]`:

```text
02 00 00 00                         # count = 2
0d 00 00 00                         # payload size = 13
04 00 00 00                         # end of element 0
63 61 74 00 65 6c 65 70 68 61 6e 74 00
```

## Structs

A fixed-size struct is the concatenation of its fields in declaration order.
An empty struct has size zero. A primitive scalar, enum, fixed-size struct,
or fixed array of a fixed-size type has a compile-time wire size.

For a struct with `v > 0` variable-size fields, write:

```text
payload_bytes:u32 | end_offsets:u32[v - 1] | fields in declaration order
```

The explicit offsets mark the ends of the variable-size fields except the last.
The compiler uses field widths to account for intervening fixed fields and to
subtract trailing fixed fields from the last variable field’s end. Each
variable-size field has a boundary-delimited slot. Mutability does not affect
any of these bytes.

```bebop
struct Profile {
    id: uint32;
    name: string;
    title: string;
    active: bool;
}
```

For `{id: 7, name: "Ada", title: "Hi", active: true}`:

```text
0c 00 00 00 08 00 00 00             # payload size = 12, name ends at 8
07 00 00 00 41 64 61 00 48 69 00 01 # fields
```

## Messages

Messages use tagged, optional fields. Write:

```text
payload_bytes:u32 | present_count:u8 | block_mask:u8 | blocks
| end_offsets:u32[max(present_count - 1, 0)] | fields
```

Tags 1–255 are divided into eight blocks of 32. Bit `i` in `block_mask` indicates
a nonempty block. Blocks are written in increasing block order. Each block
consists of a `u8` count of fields in earlier blocks and a `u32` presence bitmap
for that block. The top bit of the final block is reserved and must be zero.
The prefix counts and `present_count` must match the set bits. The set of blocks
may be empty, in which case the payload is empty.

Present fields are written in ascending tag order and occupy individual
boundary-delimited slots. Absent fields consume no payload or boundary entry.
An encoded empty value is distinct from absence. Unknown fields can be skipped
by their slot bounds. The directory represents sparse tags directly.

For `message Status { name(1): string; active(8): bool; }` with a present
`name = "Ada"` and a present `active = false`:

```text
05 00 00 00                         # payload size = 5
02 01                               # two fields, block zero present
00 81 00 00 00                      # zero preceding fields, tags 1 and 8
04 00 00 00                         # end of field 1
41 64 61 00 00                      # "Ada" + NUL, false
```

## Maps

Write the entry count followed by a key column and a value column. Each column
uses the array layout for that type, without its count prefix. An empty map
consists of a zero count. Values and keys at the same index belong to the same
entry. Keys must be strictly increasing under the following order:

- Boolean keys order false before true.
- Integer keys order by mathematical value, using the key's declared
  signedness and width.
- UUID keys order lexicographically by their 16 wire bytes.
- String keys order lexicographically by their unsigned content bytes,
  excluding the final terminator. A prefix sorts before a longer key that
  starts with that prefix. Embedded zeros participate in the comparison.

Strict order rules out duplicates. The decoder can validate each pair of
adjacent keys and use binary search on the resulting view. Owning map types
may use their native lookup structures.

For `map[string, uint32] = {"elephant": 9, "cat": 7}`:

```text
02 00 00 00                         # count = 2
0d 00 00 00 04 00 00 00             # key payload size = 13, end of first key
63 61 74 00 65 6c 65 70 68 61 6e 74 00
07 00 00 00 09 00 00 00             # values in key order
```

## Unions

A union is `[body_bytes:u32][discriminator:u8][branch]`. The body count includes
the discriminator and must be at least one. Discriminators 0–255 are supported.
The branch uses the encoding of its named or inline record. Unknown branches
can be skipped or preserved as a discriminator and opaque branch bytes.

## Validation and evolution

Checked readers validate size arithmetic and ranges before reading data.
Boundary validation checks offsets in order. Known nested values must stay
within their slots and respect the reader's depth and collection limits.
Fixed-size scalar arrays can be checked as a single byte range. Views borrow
the input buffer.

Struct field layout and fixed array lengths require an unchanged schema.
Messages allow adding fields with previously unused tags and removing fields
without reusing their tags. Adding union branches does not change existing
discriminators. Changing the type associated with a tag or discriminator
breaks wire compatibility for that value.
