import { BFloat16, BFloat16Array } from "./bfloat16.js";
import { BebopRuntimeError } from "./error.js";
import {
  BebopColumn,
  compareKeys,
  maxWireSize,
  orderKey,
  type BebopBoundaryWriter,
  type BebopKeyOrder,
  type BebopWireKey,
} from "./boundary.js";
export type { BebopColumn } from "./boundary.js";
import { BebopMessageView, messageEncodedSize, messageWireSize } from "./message.js";
import { BebopDuration, BebopTimestamp } from "./temporal.js";

const emptyBytes = new Uint8Array(0);
const emptyArrayBuffer = new ArrayBuffer(0);
const emptyString = "";
const textDecoderThreshold = 300;
const defaultMaxCollectionLength = 1_000_000;
const defaultReaderOptions = Object.freeze({
  copyArrays: true,
  maxCollectionLength: defaultMaxCollectionLength,
  maxDepth: 128,
});
const defaultViewOptions = Object.freeze({
  ...defaultReaderOptions,
  copyArrays: false,
});
let sharedFatalTextDecoder: TextDecoder | undefined;

export type BebopTypedArray =
  | Int8Array | Uint8Array | Int16Array | Uint16Array | Int32Array | Uint32Array
  | BigInt64Array | BigUint64Array | Float16Array | Float32Array | Float64Array;

type BebopTypedArrayConstructor<T extends BebopTypedArray> = {
  readonly BYTES_PER_ELEMENT: number;
  new (buffer: ArrayBufferLike, byteOffset: number, length: number): T;
};

export type BebopReaderOptions = {
  /**
   * When `false`, byte/typed-array reads return zero-copy views over the input
   * buffer instead of copies. Only set this when the input buffer outlives every
   * decoded value and is never mutated or reused. Default `true`.
   */
  readonly copyArrays?: boolean;
  /** Reject dynamic arrays and maps larger than this many elements. */
  readonly maxCollectionLength?: number;
  /** Maximum nesting of aggregate values. Default 128. */
  readonly maxDepth?: number;
};

export type ResolvedBebopReaderOptions = {
  readonly copyArrays: boolean;
  readonly maxCollectionLength: number;
  readonly maxDepth: number;
};

export function resolveBebopReaderOptions(
  options: BebopReaderOptions = defaultReaderOptions,
): ResolvedBebopReaderOptions {
  if (options === defaultReaderOptions) {
    return defaultReaderOptions;
  }
  if (options === defaultViewOptions) {
    return defaultViewOptions;
  }
  const maxCollectionLength = options.maxCollectionLength ?? defaultMaxCollectionLength;
  if (
    maxCollectionLength !== Number.POSITIVE_INFINITY
    && (!Number.isSafeInteger(maxCollectionLength) || maxCollectionLength < 0)
  ) {
    throw new RangeError(
      `maxCollectionLength must be a non-negative safe integer: ${maxCollectionLength}`,
    );
  }
  const maxDepth = options.maxDepth ?? 128;
  if (!Number.isSafeInteger(maxDepth) || maxDepth < 0) {
    throw new RangeError(`maxDepth must be a non-negative safe integer: ${maxDepth}`);
  }
  const copyArrays = options.copyArrays !== false;
  if (
    Object.isFrozen(options)
    && options.copyArrays === copyArrays
    && options.maxCollectionLength === maxCollectionLength
    && options.maxDepth === maxDepth
  ) {
    return options as ResolvedBebopReaderOptions;
  }
  if (
    !copyArrays
    && maxCollectionLength === defaultViewOptions.maxCollectionLength
    && maxDepth === defaultViewOptions.maxDepth
  ) {
    return defaultViewOptions;
  }
  return Object.freeze({
    copyArrays,
    maxCollectionLength,
    maxDepth,
  });
}

type NestedCodec<Value> = {
  readFrom(reader: BebopReader): Value;
};

function invalidUtf8(cause?: TypeError): never {
  throw new BebopRuntimeError("malformed UTF-8 string", cause === undefined ? undefined : { cause });
}

function requireLength(length: number): void {
  if (!Number.isInteger(length) || length < 0) {
    throw new BebopRuntimeError(`array length must be a non-negative integer: ${length}`);
  }
}

function requireInteger(value: number, minimum: number, maximum: number, type: string): void {
  if (!Number.isInteger(value) || value < minimum || value > maximum) {
    throw new BebopRuntimeError(`${type} value is out of range: ${value}`);
  }
}

function requireBigInt(value: bigint, minimum: bigint, maximum: bigint, type: string): void {
  if (value < minimum || value > maximum) {
    throw new BebopRuntimeError(`${type} value is out of range: ${value}`);
  }
}

function fatalTextDecoder(): TextDecoder {
  return (sharedFatalTextDecoder ??= new TextDecoder("utf-8", { fatal: true }));
}

/** Validates UTF-8 without allocating a JavaScript string. */
export function validateUtf8(bytes: Uint8Array, start = 0, end = bytes.length): void {
  let index = start;
  while (index < end) {
    const a = bytes[index++]!;
    if (a < 0x80) continue;
    if (a >= 0xc2 && a < 0xe0) {
      continuation(bytes, index++, end);
      continue;
    }
    if (a >= 0xe0 && a < 0xf0) {
      const b = continuation(bytes, index++, end);
      continuation(bytes, index++, end);
      if ((a === 0xe0 && b < 0xa0) || (a === 0xed && b >= 0xa0)) invalidUtf8();
      continue;
    }
    if (a >= 0xf0 && a < 0xf5) {
      const b = continuation(bytes, index++, end);
      continuation(bytes, index++, end);
      continuation(bytes, index++, end);
      if ((a === 0xf0 && b < 0x90) || (a === 0xf4 && b >= 0x90)) invalidUtf8();
      continue;
    }
    invalidUtf8();
  }
}

/** Decodes validated UTF-8 with the optimized small-string path used by Bebop. */
export function decodeUtf8(bytes: Uint8Array): string {
  if (bytes.length === 0) return emptyString;
  if (bytes.length >= textDecoderThreshold) {
    try {
      return fatalTextDecoder().decode(bytes);
    } catch (error) {
      if (error instanceof TypeError) invalidUtf8(error);
      throw error;
    }
  }

  let result = "";
  let index = 0;
  while (index < bytes.length) {
    const a = bytes[index++]!;
    let codePoint: number;
    if (a < 0x80) {
      codePoint = a;
    } else if (a >= 0xc2 && a < 0xe0) {
      const b = continuation(bytes, index++);
      codePoint = ((a & 0x1f) << 6) | (b & 0x3f);
    } else if (a >= 0xe0 && a < 0xf0) {
      const b = continuation(bytes, index++);
      const c = continuation(bytes, index++);
      if ((a === 0xe0 && b < 0xa0) || (a === 0xed && b >= 0xa0)) invalidUtf8();
      codePoint = ((a & 0x0f) << 12) | ((b & 0x3f) << 6) | (c & 0x3f);
    } else if (a >= 0xf0 && a < 0xf5) {
      const b = continuation(bytes, index++);
      const c = continuation(bytes, index++);
      const d = continuation(bytes, index++);
      if ((a === 0xf0 && b < 0x90) || (a === 0xf4 && b >= 0x90)) invalidUtf8();
      codePoint = ((a & 0x07) << 18) | ((b & 0x3f) << 12) | ((c & 0x3f) << 6) | (d & 0x3f);
    } else {
      invalidUtf8();
    }
    if (codePoint < 0x10000) {
      result += String.fromCharCode(codePoint);
    } else {
      codePoint -= 0x10000;
      result += String.fromCharCode(
        (codePoint >>> 10) + 0xd800,
        (codePoint & 0x03ff) + 0xdc00,
      );
    }
  }
  return result;
}

function continuation(bytes: Uint8Array, index: number, end = bytes.length): number {
  if (index >= end) invalidUtf8();
  const byte = bytes[index]!;
  if ((byte & 0xc0) !== 0x80) invalidUtf8();
  return byte;
}

/** Returns the exact UTF-8 byte length without allocating an encoded buffer. */
export function utf8ByteLength(value: string): number {
  let byteLength = 0;
  for (let index = 0; index < value.length; index++) {
    const first = value.charCodeAt(index);
    if (first < 0x80) {
      byteLength += 1;
    } else if (first < 0x800) {
      byteLength += 2;
    } else if (first >= 0xd800 && first <= 0xdbff) {
      const second = index + 1 < value.length ? value.charCodeAt(index + 1) : 0;
      if (second >= 0xdc00 && second <= 0xdfff) {
        index++;
        byteLength += 4;
      } else {
        byteLength += 3;
      }
    } else {
      byteLength += 3;
    }
  }
  return byteLength;
}

export class BebopReader {
  private readonly storage: Uint8Array;
  private readonly sourceColumn: BebopColumn | undefined;
  private dataView: DataView | undefined;
  private slice: Uint8Array | undefined;
  private start = 0;
  private end: number;
  readonly copyArrays: boolean;
  readonly maxCollectionLength: number;
  readonly maxDepth: number;
  readonly options: ResolvedBebopReaderOptions;
  protected nestingDepth: number;
  index = 0;

  constructor(
    source: Uint8Array | BebopColumn,
    options?: BebopReaderOptions,
    depth = 0,
  ) {
    let buffer: Uint8Array;
    if (source instanceof BebopColumn) {
      this.sourceColumn = source;
      buffer = source.payload;
    } else {
      buffer = source;
    }
    if (buffer.byteLength > maxWireSize) {
      throw new BebopRuntimeError("reader length overflow");
    }
    const resolved = resolveBebopReaderOptions(options);
    this.storage = buffer;
    this.end = buffer.length;
    this.copyArrays = resolved.copyArrays;
    this.maxCollectionLength = resolved.maxCollectionLength;
    this.maxDepth = resolved.maxDepth;
    this.options = resolved;
    this.nestingDepth = depth;
  }

  get buffer(): Uint8Array {
    if (this.start === 0 && this.end === this.storage.length) {
      return this.storage;
    }
    return (this.slice ??= this.storage.subarray(this.start, this.end));
  }

  get view(): DataView {
    return (this.dataView ??= new DataView(
      this.buffer.buffer, this.buffer.byteOffset, this.buffer.byteLength,
    ));
  }

  protected readColumnSlot<Value>(index: number, decode: (reader: this) => Value): Value {
    const column = this.sourceColumn!;
    const start = column.startAt(index);
    this.end = column.endAt(index, start);
    this.start = start;
    this.index = 0;
    this.slice = undefined;
    this.dataView = undefined;
    const value = decode(this);
    if (this.index !== this.length) {
      throw new BebopRuntimeError("slot contains trailing data");
    }
    return value;
  }

  private get sourceView(): DataView {
    return this.sourceColumn?.view ?? this.view;
  }

  private sliceBytes(start: number, end: number): Uint8Array {
    return this.storage.subarray(this.start + start, this.start + end);
  }

  get length(): number {
    return this.end - this.start;
  }

  private require(byteCount: number): void {
    if (byteCount < 0 || this.index < 0 || this.index + byteCount > this.length) {
      throw new BebopRuntimeError("unexpected end of Bebop data");
    }
  }

  protected validateCollectionLength(count: number): number {
    requireLength(count);
    if (count > this.maxCollectionLength) {
      throw new BebopRuntimeError("collection exceeds configured limit");
    }
    return count;
  }

  seek(index: number): void {
    if (index < 0 || index > this.length) {
      throw new BebopRuntimeError(`reader seek out of bounds: ${index}`);
    }
    this.index = index;
  }

  skip(byteCount: number): void {
    this.require(byteCount);
    this.index += byteCount;
  }

  readByte(): number {
    this.require(1);
    return this.storage[this.start + this.index++]!;
  }

  readTag(): number {
    return this.readByte();
  }

  readBool(): boolean {
    return this.readByte() !== 0;
  }

  readInt8(): number {
    this.require(1);
    return this.sourceView.getInt8(this.start + this.index++);
  }

  readUint16(): number {
    this.require(2);
    const v = this.sourceView.getUint16(this.start + this.index, true);
    this.index += 2;
    return v;
  }

  readInt16(): number {
    this.require(2);
    const v = this.sourceView.getInt16(this.start + this.index, true);
    this.index += 2;
    return v;
  }

  readUint32(): number {
    this.require(4);
    const v = this.sourceView.getUint32(this.start + this.index, true);
    this.index += 4;
    return v;
  }

  readInt32(): number {
    this.require(4);
    const v = this.sourceView.getInt32(this.start + this.index, true);
    this.index += 4;
    return v;
  }

  readUint64(): bigint {
    this.require(8);
    const v = this.sourceView.getBigUint64(this.start + this.index, true);
    this.index += 8;
    return v;
  }

  readInt64(): bigint {
    this.require(8);
    const v = this.sourceView.getBigInt64(this.start + this.index, true);
    this.index += 8;
    return v;
  }

  readUint128(): bigint {
    const low = this.readUint64();
    const high = this.readUint64();
    return (high << 64n) | low;
  }

  readInt128(): bigint {
    return BigInt.asIntN(128, this.readUint128());
  }

  readFloat16(): number {
    this.require(2);
    if (typeof this.sourceView.getFloat16 !== "function") {
      throw new BebopRuntimeError("DataView.getFloat16 is not available in this JavaScript runtime");
    }
    const v = this.sourceView.getFloat16(this.start + this.index, true);
    this.index += 2;
    return v;
  }

  readFloat32(): number {
    this.require(4);
    const v = this.sourceView.getFloat32(this.start + this.index, true);
    this.index += 4;
    return v;
  }

  readFloat64(): number {
    this.require(8);
    const v = this.sourceView.getFloat64(this.start + this.index, true);
    this.index += 8;
    return v;
  }

  readBFloat16(): BFloat16 {
    return BFloat16.readFrom(this);
  }

  readTimestamp(): BebopTimestamp {
    const seconds = this.readInt64();
    const nanoseconds = this.readInt32();
    const offsetMs = this.readInt32();
    return BebopTimestamp.fromWire(seconds, nanoseconds, offsetMs);
  }

  readDuration(): BebopDuration {
    const seconds = this.readInt64();
    const nanoseconds = this.readInt32();
    return BebopDuration.fromWire(seconds, nanoseconds);
  }

  /**
   * Reads `byteCount` bytes. Copies by default; returns a view when the reader
   * was constructed with `copyArrays: false`.
   */
  readBytes(byteCount: number): Uint8Array {
    if (byteCount === 0) {
      return emptyBytes;
    }
    this.require(byteCount);
    const start = this.index;
    const end = start + byteCount;
    this.index = end;
    return this.copyArrays
      ? new Uint8Array(this.sliceBytes(start, end))
      : this.sliceBytes(start, end);
  }

  /** Reads an immutable slice of the input regardless of `copyArrays`. */
  readView(byteCount: number): Uint8Array {
    if (byteCount === 0) return emptyBytes;
    this.require(byteCount);
    const start = this.index;
    this.index += byteCount;
    return this.sliceBytes(start, this.index);
  }

  /** Reads a length-prefixed byte array, or exactly `length` bytes for fixed arrays. */
  readUint8Array(length?: number): Uint8Array {
    const count = this.validateCollectionLength(length ?? this.readUint32());
    return this.readBytes(count);
  }

  readInt8Array(length?: number): Int8Array {
    return this.readTypedArray(length ?? this.readUint32(), Int8Array);
  }

  readUint16Array(length?: number): Uint16Array {
    return this.readTypedArray(length ?? this.readUint32(), Uint16Array);
  }

  readInt16Array(length?: number): Int16Array {
    return this.readTypedArray(length ?? this.readUint32(), Int16Array);
  }

  readUint32Array(length?: number): Uint32Array {
    return this.readTypedArray(length ?? this.readUint32(), Uint32Array);
  }

  readInt32Array(length?: number): Int32Array {
    return this.readTypedArray(length ?? this.readUint32(), Int32Array);
  }

  readBigUint64Array(length?: number): BigUint64Array {
    return this.readTypedArray(length ?? this.readUint32(), BigUint64Array);
  }

  readBigInt64Array(length?: number): BigInt64Array {
    return this.readTypedArray(length ?? this.readUint32(), BigInt64Array);
  }

  readFloat16Array(length?: number): Float16Array {
    if (typeof Float16Array === "undefined") {
      throw new BebopRuntimeError("Float16Array is not available in this JavaScript runtime");
    }
    return this.readTypedArray(length ?? this.readUint32(), Float16Array);
  }

  readFloat32Array(length?: number): Float32Array {
    return this.readTypedArray(length ?? this.readUint32(), Float32Array);
  }

  readFloat64Array(length?: number): Float64Array {
    return this.readTypedArray(length ?? this.readUint32(), Float64Array);
  }

  readBFloat16Array(length?: number): BFloat16Array {
    return BFloat16Array.from(this.readUint16Array(length), { as: "bit-patterns", copy: false });
  }

  readString(): string {
    return decodeUtf8(this.readStringBytes(this.readUint32()));
  }

  readStringBody(): string {
    return decodeUtf8(this.readStringBytes(this.length - this.index - 1));
  }

  protected readStringBytes(lengthBytes: number): Uint8Array {
    const start = this.index;
    const end = this.consumeStringBytes(lengthBytes);
    return this.sliceBytes(start, end);
  }

  protected consumeStringBytes(lengthBytes: number): number {
    if (lengthBytes < 0) {
      throw new BebopRuntimeError("string missing NUL terminator");
    }
    this.require(lengthBytes + 1);
    const start = this.index;
    const end = start + lengthBytes;
    if (this.storage[this.start + end] !== 0) {
      throw new BebopRuntimeError("string missing NUL terminator");
    }
    this.index = end + 1;
    return end;
  }

  protected validateStringBytes(start: number, end: number): void {
    validateUtf8(this.storage, this.start + start, this.start + end);
  }

  /** Reads one length-prefixed aggregate body without copying it. */
  readLengthPrefixedView(): Uint8Array {
    const lengthBytes = this.readUint32();
    return this.readView(lengthBytes);
  }

  readLengthPrefixed<Value>(decode: (reader: BebopReader) => Value): Value {
    const reader = new BebopReader(this.readLengthPrefixedView(), this.options, this.nestingDepth);
    const value = decode(reader);
    if (reader.index !== reader.length) {
      throw new BebopRuntimeError("length-prefixed value contains trailing data");
    }
    return value;
  }

  readMessage(validate = true): BebopMessageView {
    const size = messageWireSize(this.view, this.index);
    return new BebopMessageView(this.readView(size), this.options, this.nestingDepth, validate);
  }

  readBoundaries(count: number): BebopColumn {
    const bytes = this.readUint32();
    const offsetBytes = Math.max(count - 1, 0) * 4;
    if (bytes + offsetBytes + 4 > maxWireSize || (count === 0 && bytes !== 0)) {
      throw new BebopRuntimeError("invalid boundary table size");
    }
    const offsets = this.readView(offsetBytes);
    return new BebopColumn(
      count,
      this.readView(bytes),
      undefined,
      new DataView(offsets.buffer, offsets.byteOffset, offsets.byteLength),
    );
  }

  readColumn(count: number, stride: number | undefined): BebopColumn {
    this.validateCollectionLength(count);
    if (count === 0) {
      return new BebopColumn(0, emptyBytes, 0);
    }
    if (stride !== undefined) {
      const bytes = stride * count;
      if (bytes > maxWireSize) {
        throw new BebopRuntimeError("collection exceeds uint32 size");
      }
      return new BebopColumn(count, this.readView(bytes), stride);
    }
    return this.readBoundaries(count);
  }

  readSlot<T>(bytes: Uint8Array, decode: (reader: BebopReader) => T): T {
    const reader = new BebopReader(bytes, this.options, this.nestingDepth);
    const value = decode(reader);
    if (reader.index !== reader.length) {
      throw new BebopRuntimeError("slot contains trailing data");
    }
    return value;
  }

  readNested<Value>(codec: NestedCodec<Value>): Value {
    if (this.nestingDepth >= this.maxDepth) {
      throw new BebopRuntimeError("Bebop aggregate nesting exceeds configured limit");
    }
    this.nestingDepth++;
    try {
      return codec.readFrom(this);
    } finally {
      this.nestingDepth--;
    }
  }

  readDynamicArray<T>(
    readElement: (reader: BebopReader) => T,
    elementSize?: number,
  ): T[] {
    return this.readFixedArray(this.readCollectionCount(), readElement, elementSize);
  }

  readFixedArray<T>(
    count: number,
    readElement: (reader: BebopReader) => T,
    elementSize?: number,
  ): T[] {
    const column = this.readColumn(count, elementSize);
    const values: T[] = new Array(count);
    if (elementSize !== undefined) {
      const reader = new BebopReader(column.payload, this.options, this.nestingDepth);
      for (let i = 0; i < count; i++) {
        values[i] = readElement(reader);
      }
      return values;
    }
    for (let i = 0; i < count; i++) {
      const reader = new BebopReader(column, this.options, this.nestingDepth);
      values[i] = reader.readColumnSlot(i, readElement);
    }
    return values;
  }

  readDynamicMap<K extends BebopWireKey, V>(
    kind: BebopKeyOrder,
    keySize: number | undefined,
    valueSize: number | undefined,
    readKey: (reader: BebopReader) => K,
    readValue: (reader: BebopReader) => V,
  ): Map<K, V> {
    const count = this.readCollectionCount();
    const keys = this.readColumn(count, keySize);
    const column = this.readColumn(count, valueSize);
    const values = new Map<K, V>();
    const keyReader = new BebopReader(keys, this.options, this.nestingDepth);
    let previous: ReturnType<typeof orderKey> | undefined;
    for (let i = 0; i < count; i++) {
      const key = keyReader.readColumnSlot(i, readKey);
      let ordered: ReturnType<typeof orderKey> = key;
      if (kind === "string") {
        const slot = keyReader.buffer;
        ordered = slot.subarray(0, slot.length - 1);
      }
      if (previous !== undefined && compareKeys(previous, ordered) >= 0) {
        throw new BebopRuntimeError("map keys must be strictly increasing");
      }
      previous = ordered;
      const valueReader = new BebopReader(column, this.options, this.nestingDepth);
      values.set(key, valueReader.readColumnSlot(i, readValue));
    }
    return values;
  }

  private readTypedArray<T extends BebopTypedArray>(
    count: number,
    ctor: BebopTypedArrayConstructor<T>,
  ): T {
    this.validateCollectionLength(count);
    const byteCount = count * ctor.BYTES_PER_ELEMENT;
    if (byteCount === 0) {
      return new ctor(emptyArrayBuffer, 0, 0);
    }
    this.require(byteCount);

    const start = this.index;
    this.index += byteCount;

    if (this.copyArrays) {
      const bytes = new Uint8Array(this.sliceBytes(start, start + byteCount));
      return new ctor(bytes.buffer, 0, count);
    }
    const byteOffset = this.storage.byteOffset + this.start + start;
    if (byteOffset % ctor.BYTES_PER_ELEMENT === 0) {
      return new ctor(this.storage.buffer, byteOffset, count);
    }
    const bytes = new Uint8Array(this.sliceBytes(start, start + byteCount));
    return new ctor(bytes.buffer, 0, count);
  }

  readCollectionCount(): number {
    return this.validateCollectionLength(this.readUint32());
  }
}

export class BebopWriter {
  private buffer: Uint8Array;
  private view: DataView;
  private readonly fixed: boolean;
  length: number;

  /**
   * @param storage Initial capacity (number), or a caller-owned buffer to write
   *   into. When a buffer is supplied, the writer never reallocates: a message
   *   that exceeds the supplied capacity throws instead of growing.
   */
  constructor(storage: number | Uint8Array | ArrayBuffer = 256) {
    if (typeof storage === "number") {
      if (!Number.isSafeInteger(storage) || storage < 0) {
        throw new RangeError(`writer capacity must be a non-negative safe integer: ${storage}`);
      }
      this.buffer = new Uint8Array(Math.max(16, storage));
      this.fixed = false;
    } else if (storage instanceof Uint8Array) {
      this.buffer = storage;
      this.fixed = true;
    } else {
      this.buffer = new Uint8Array(storage);
      this.fixed = true;
    }
    this.view = new DataView(this.buffer.buffer, this.buffer.byteOffset, this.buffer.byteLength);
    this.length = 0;
  }

  private reserve(byteCount: number): number {
    if (!Number.isSafeInteger(byteCount) || byteCount < 0) {
      throw new BebopRuntimeError(`invalid write length: ${byteCount}`);
    }
    const index = this.length;
    const next = index + byteCount;
    if (next > maxWireSize) throw new BebopRuntimeError("writer length overflow");
    this.guaranteeBufferLength(next);
    this.length = next;
    return index;
  }

  private guaranteeBufferLength(length: number): void {
    if (length > maxWireSize) {
      throw new BebopRuntimeError("writer length overflow");
    }
    if (length <= this.buffer.length) {
      return;
    }
    if (this.fixed) {
      throw new BebopRuntimeError(
        `supplied buffer is too small: need ${length} bytes, have ${this.buffer.length}`,
      );
    }
    let nextLength = this.buffer.length;
    while (nextLength < length) nextLength = Math.min(nextLength * 2, maxWireSize);
    const next = new Uint8Array(nextLength);
    next.set(this.buffer);
    this.buffer = next;
    this.view = new DataView(next.buffer);
  }

  /** Returns a copy of the written bytes. Safe to retain and reuse. */
  toArray(): Uint8Array {
    return this.buffer.slice(0, this.length);
  }

  /**
   * Returns a no-copy view over the written bytes.
   *
   * @remarks Valid only until the next write or {@link reset} on this writer.
   * Do not store it, hold it across `await`, or use it as a byte-array field of
   * another message encoded with this or a pooled writer.
   */
  toArrayView(): Uint8Array {
    return this.buffer.subarray(0, this.length);
  }

  /**
   * Resets the write cursor to reuse this writer.
   *
   * @remarks Any view from {@link toArrayView} is unsafe to retain after this.
   */
  reset(): void {
    this.length = 0;
  }

  writeByte(value: number): void {
    requireInteger(value, 0, 0xff, "byte");
    const index = this.reserve(1);
    this.buffer[index] = value;
  }

  writeTag(value: number): void {
    this.writeByte(value);
  }

  writeBool(value: boolean): void {
    this.writeByte(value ? 1 : 0);
  }

  writeInt8(value: number): void {
    requireInteger(value, -0x80, 0x7f, "int8");
    const index = this.reserve(1);
    this.view.setInt8(index, value);
  }

  writeUint16(value: number): void {
    requireInteger(value, 0, 0xffff, "uint16");
    const index = this.reserve(2);
    this.view.setUint16(index, value, true);
  }

  writeInt16(value: number): void {
    requireInteger(value, -0x8000, 0x7fff, "int16");
    const index = this.reserve(2);
    this.view.setInt16(index, value, true);
  }

  writeUint32(value: number): void {
    requireInteger(value, 0, 0xffff_ffff, "uint32");
    const index = this.reserve(4);
    this.view.setUint32(index, value, true);
  }

  writeInt32(value: number): void {
    requireInteger(value, -0x8000_0000, 0x7fff_ffff, "int32");
    const index = this.reserve(4);
    this.view.setInt32(index, value, true);
  }

  writeUint64(value: bigint): void {
    requireBigInt(value, 0n, 0xffff_ffff_ffff_ffffn, "uint64");
    const index = this.reserve(8);
    this.view.setBigUint64(index, value, true);
  }

  writeInt64(value: bigint): void {
    requireBigInt(value, -0x8000_0000_0000_0000n, 0x7fff_ffff_ffff_ffffn, "int64");
    const index = this.reserve(8);
    this.view.setBigInt64(index, value, true);
  }

  writeUint128(value: bigint): void {
    requireBigInt(value, 0n, 0xffff_ffff_ffff_ffff_ffff_ffff_ffff_ffffn, "uint128");
    this.writeUint64(value & 0xffff_ffff_ffff_ffffn);
    this.writeUint64(value >> 64n);
  }

  writeInt128(value: bigint): void {
    requireBigInt(
      value,
      -0x8000_0000_0000_0000_0000_0000_0000_0000n,
      0x7fff_ffff_ffff_ffff_ffff_ffff_ffff_ffffn,
      "int128",
    );
    const encoded = value < 0n ? value + (1n << 128n) : value;
    this.writeUint64(encoded & 0xffff_ffff_ffff_ffffn);
    this.writeUint64(encoded >> 64n);
  }

  writeFloat16(value: number): void {
    if (typeof this.view.setFloat16 !== "function") {
      throw new BebopRuntimeError("DataView.setFloat16 is not available in this JavaScript runtime");
    }
    const index = this.reserve(2);
    this.view.setFloat16(index, value, true);
  }

  writeFloat32(value: number): void {
    const index = this.reserve(4);
    this.view.setFloat32(index, value, true);
  }

  writeFloat64(value: number): void {
    const index = this.reserve(8);
    this.view.setFloat64(index, value, true);
  }

  writeBFloat16(value: BFloat16): void {
    BFloat16.writeInto(this, value);
  }

  writeTimestamp(value: BebopTimestamp): void {
    const wire = BebopTimestamp.toWire(value);
    this.writeInt64(wire.seconds);
    this.writeInt32(wire.nanoseconds);
    this.writeInt32(wire.offsetMs);
  }

  writeDuration(value: BebopDuration): void {
    const wire = BebopDuration.toWire(value);
    this.writeInt64(wire.seconds);
    this.writeInt32(wire.nanoseconds);
  }

  writeBytes(value: Uint8Array): void {
    if (value.length === 0) return;
    const index = this.reserve(value.length);
    this.buffer.set(value, index);
  }

  /** Writes a length-prefixed byte array, or exactly `length` bytes for fixed arrays. */
  writeUint8Array(value: Uint8Array, length?: number): void {
    if (length === undefined) {
      this.writeUint32(value.length);
    } else {
      requireLength(length);
      if (value.length !== length) {
        throw new BebopRuntimeError(`expected fixed length ${length}, got ${value.length}`);
      }
    }
    this.writeBytes(value);
  }

  writeInt8Array(value: Int8Array, length?: number): void { this.writeTypedArray(value, length); }
  writeUint16Array(value: Uint16Array, length?: number): void { this.writeTypedArray(value, length); }
  writeInt16Array(value: Int16Array, length?: number): void { this.writeTypedArray(value, length); }
  writeUint32Array(value: Uint32Array, length?: number): void { this.writeTypedArray(value, length); }
  writeInt32Array(value: Int32Array, length?: number): void { this.writeTypedArray(value, length); }
  writeBigUint64Array(value: BigUint64Array, length?: number): void { this.writeTypedArray(value, length); }
  writeBigInt64Array(value: BigInt64Array, length?: number): void { this.writeTypedArray(value, length); }
  writeFloat16Array(value: Float16Array, length?: number): void { this.writeTypedArray(value, length); }
  writeFloat32Array(value: Float32Array, length?: number): void { this.writeTypedArray(value, length); }
  writeFloat64Array(value: Float64Array, length?: number): void { this.writeTypedArray(value, length); }

  writeBFloat16Array(value: BFloat16Array, length?: number): void {
    this.writeUint16Array(value.toBitPatterns({ copy: false }), length);
  }

  writeString(value: string): void {
    const start = this.reserve(4);
    this.writeStringBody(value);
    this.view.setUint32(start, this.length - start - 5, true);
  }

  writeStringBody(value: string): void {
    const stringLength = value.length;
    const writeStart = this.length;
    let writeIndex = writeStart;

    for (let i = 0; i < stringLength; i++) {
      const a = value.charCodeAt(i);
      let codePoint = a;
      if (a >= 0xd800 && a <= 0xdbff) {
        const b = i + 1 < stringLength ? value.charCodeAt(i + 1) : 0;
        if (b >= 0xdc00 && b <= 0xdfff) {
          i++;
          codePoint = (a << 10) + b + (0x10000 - (0xd800 << 10) - 0xdc00);
        } else {
          codePoint = 0xfffd;
        }
      } else if (a >= 0xdc00 && a <= 0xdfff) {
        codePoint = 0xfffd;
      }

      if (codePoint < 0x80) {
        if (writeIndex === this.buffer.length) this.guaranteeBufferLength(writeIndex + 1);
        this.buffer[writeIndex++] = codePoint;
      } else if (codePoint < 0x800) {
        if (writeIndex + 2 > this.buffer.length) this.guaranteeBufferLength(writeIndex + 2);
        this.buffer[writeIndex++] = ((codePoint >> 6) & 0x1f) | 0xc0;
        this.buffer[writeIndex++] = (codePoint & 0x3f) | 0x80;
      } else if (codePoint < 0x10000) {
        if (writeIndex + 3 > this.buffer.length) this.guaranteeBufferLength(writeIndex + 3);
        this.buffer[writeIndex++] = ((codePoint >> 12) & 0x0f) | 0xe0;
        this.buffer[writeIndex++] = ((codePoint >> 6) & 0x3f) | 0x80;
        this.buffer[writeIndex++] = (codePoint & 0x3f) | 0x80;
      } else {
        if (writeIndex + 4 > this.buffer.length) this.guaranteeBufferLength(writeIndex + 4);
        this.buffer[writeIndex++] = ((codePoint >> 18) & 0x07) | 0xf0;
        this.buffer[writeIndex++] = ((codePoint >> 12) & 0x3f) | 0x80;
        this.buffer[writeIndex++] = ((codePoint >> 6) & 0x3f) | 0x80;
        this.buffer[writeIndex++] = (codePoint & 0x3f) | 0x80;
      }
    }

    if (writeIndex === this.buffer.length) this.guaranteeBufferLength(writeIndex + 1);
    this.buffer[writeIndex++] = 0;
    this.length = writeIndex;
  }

  beginLengthPrefixed(): number {
    return this.reserve(4);
  }

  endLengthPrefixed(position: number): void {
    if (!Number.isInteger(position) || position < 0 || position + 4 > this.length) {
      throw new BebopRuntimeError(`invalid length-prefix position: ${position}`);
    }
    const bodyLength = this.length - position - 4;
    if (bodyLength > 0xffff_ffff) {
      throw new BebopRuntimeError("length-prefixed value exceeds uint32 length");
    }
    this.view.setUint32(position, bodyLength, true);
  }

  beginBoundaries(count: number): BebopBoundaryWriter {
    const lengthPosition = this.reserve(4 + Math.max(count - 1, 0) * 4);
    return { lengthPosition, payloadPosition: this.length, count };
  }

  markBoundary(table: BebopBoundaryWriter, index: number): void {
    this.view.setUint32(
      table.payloadPosition - (table.count - 1 - index) * 4,
      this.length - table.payloadPosition,
      true,
    );
  }

  endBoundaries(table: BebopBoundaryWriter): void {
    this.view.setUint32(table.lengthPosition, this.length - table.payloadPosition, true);
  }

  beginMessage(tags: readonly number[]): BebopBoundaryWriter {
    let blockMask = 0;
    let previous = 0;
    for (const tag of tags) {
      if (!Number.isInteger(tag) || tag <= previous || tag > 255) {
        throw new BebopRuntimeError("message tags must be strictly increasing");
      }
      blockMask |= 1 << ((tag - 1) >>> 5);
      previous = tag;
    }
    const start = this.reserve(messageEncodedSize(0, tags.length, blockMask));
    this.view.setUint8(start + 4, tags.length);
    this.view.setUint8(start + 5, blockMask);
    let cursor = start + 6;
    let rank = 0;
    while (rank < tags.length) {
      const preceding = rank;
      const first = tags[rank]!;
      const block = (first - 1) >>> 5;
      let mask = 0;
      while (rank < tags.length && ((tags[rank]! - 1) >>> 5) === block) {
        mask |= 1 << ((tags[rank]! - 1) & 31);
        rank++;
      }
      this.view.setUint8(cursor, preceding);
      this.view.setUint32(cursor + 1, mask, true);
      cursor += 5;
    }
    return { lengthPosition: start, payloadPosition: this.length, count: tags.length };
  }

  writeDynamicArray<T>(
    values: readonly T[],
    writeElement: (writer: BebopWriter, value: T) => void,
    elementSize?: number,
  ): void {
    this.writeUint32(values.length);
    this.writeColumn(values.length, (index) => writeElement(this, values[index]!), elementSize);
  }

  writeColumn(count: number, write: (index: number) => void, stride?: number): void {
    if (count === 0) {
      return;
    }
    if (stride !== undefined) {
      for (let i = 0; i < count; i++) {
        write(i);
      }
      return;
    }
    const table = this.beginBoundaries(count);
    for (let i = 0; i < count - 1; i++) {
      write(i);
      this.markBoundary(table, i);
    }
    write(count - 1);
    this.endBoundaries(table);
  }

  writeDynamicMap<K extends BebopWireKey, V>(
    values: ReadonlyMap<K, V>,
    kind: BebopKeyOrder,
    keySize: number | undefined,
    valueSize: number | undefined,
    writeKey: (writer: BebopWriter, key: K) => void,
    writeValue: (writer: BebopWriter, value: V) => void,
  ): void {
    this.writeUint32(values.size);
    if (values.size === 0) {
      return;
    }
    const entries: { key: K; value: V; sortable: ReturnType<typeof orderKey> }[] = [];
    let ordered = true;
    let previous: ReturnType<typeof orderKey> | undefined;
    for (const [key, value] of values) {
      const sortable = orderKey(key, kind);
      if (previous !== undefined && compareKeys(previous, sortable) >= 0) {
        ordered = false;
      }
      entries.push({ key, value, sortable });
      previous = sortable;
    }
    if (!ordered) {
      entries.sort((left, right) => compareKeys(left.sortable, right.sortable));
      for (let i = 1; i < entries.length; i++) {
        if (compareKeys(entries[i - 1]!.sortable, entries[i]!.sortable) === 0) {
          throw new BebopRuntimeError("map contains a duplicate key");
        }
      }
    }
    this.writeColumn(entries.length, (index) => {
      const entry = entries[index]!;
      if (entry.sortable instanceof Uint8Array) {
        this.writeBytes(entry.sortable);
        this.writeByte(0);
      } else {
        writeKey(this, entry.key);
      }
    }, keySize);
    this.writeColumn(entries.length, (index) => writeValue(this, entries[index]!.value), valueSize);
  }

  private writeTypedArray(value: BebopTypedArray, length?: number): void {
    if (length === undefined) {
      this.writeUint32(value.length);
    } else {
      requireLength(length);
      if (value.length !== length) {
        throw new BebopRuntimeError(`expected fixed length ${length}, got ${value.length}`);
      }
    }
    this.writeBytes(new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
  }
}
