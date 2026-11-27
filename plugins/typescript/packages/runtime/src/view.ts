import { compareKeyBytes, type BebopColumn, type BebopWireKey } from "./boundary.js";
import { BebopRuntimeError } from "./error.js";
import { BebopMessageView } from "./message.js";
import {
  BebopReader,
  decodeUtf8,
  resolveBebopReaderOptions,
  validateUtf8,
  type BebopReaderOptions,
  type ResolvedBebopReaderOptions,
} from "./wire.js";
import { BebopUUID, encodeUuidBytes, readUuidBytes, type BebopUUID as BebopUUIDValue } from "./uuid.js";

/** A validated UTF-8 value that remains backed by the encoded input. */
export class BebopStringView {
  private decoded: string | undefined;

  /** The bytes remain owned by the input buffer and must not be mutated. */
  constructor(readonly bytes: Uint8Array, validate = true) {
    if (validate) {
      validateUtf8(bytes);
    }
  }

  toString(): string {
    return (this.decoded ??= decodeUtf8(this.bytes));
  }

  get string(): string {
    return this.toString();
  }

  equals(other: string | BebopStringView): boolean {
    if (typeof other === "string") return this.string === other;
    if (this.bytes.length !== other.bytes.length) return false;
    for (let index = 0; index < this.bytes.length; index++) {
      if (this.bytes[index] !== other.bytes[index]) return false;
    }
    return true;
  }
}

type ViewDecoder<Value> = (reader: BebopViewReader) => Value;
type ViewCodec<Value> = { readFrom(reader: BebopViewReader): Value };
type ViewSkipper = { skip(reader: BebopViewReader): void };
type BebopViewContext = {
  readonly options: ResolvedBebopReaderOptions;
  readonly depth: number;
};

const defaultViewOptions = resolveBebopReaderOptions({ copyArrays: false });

/** A zero-copy cursor used by generated aggregate views. */
export class BebopViewReader extends BebopReader {
  constructor(
    encoded: Uint8Array | BebopColumn,
    options: BebopReaderOptions = defaultViewOptions,
    depth = 0,
    readonly validates = true,
  ) {
    super(encoded, resolveViewOptions(options), depth);
  }

  get encoded(): Uint8Array { return this.buffer; }
  get position(): number { return this.index; }
  get remaining(): number { return this.length - this.index; }

  finish(): void {
    if (this.remaining !== 0) throw new BebopRuntimeError("Bebop value contains trailing data");
  }

  encodedFrom(from: number): Uint8Array {
    return this.encoded.subarray(from, this.position);
  }

  readUUID(): BebopUUIDValue { return BebopUUID.readFrom(this); }

  skipString(): void {
    this.skipStringBytes(this.readUint32());
  }

  skipStringBody(): void {
    this.skipStringBytes(this.remaining - 1);
  }

  private skipStringBytes(length: number): void {
    const start = this.index;
    const end = this.consumeStringBytes(length);
    if (this.validates) {
      this.validateStringBytes(start, end);
    }
  }

  skipMessage(): void {
    this.readMessage(this.validates);
  }

  skipLengthPrefixed(): void {
    this.skip(this.readUint32());
  }

  readStringView(): BebopStringView {
    return new BebopStringView(this.readStringBytes(this.readUint32()), this.validates);
  }

  readStringBodyView(): BebopStringView {
    return new BebopStringView(this.readStringBytes(this.remaining - 1), this.validates);
  }

  readViewSlot<T>(bytes: Uint8Array, decode: ViewDecoder<T>): T {
    return readSlot(bytes, decode, this.context, this.validates);
  }

  private get context(): BebopViewContext {
    return { options: this.options, depth: this.nestingDepth };
  }

  readNestedView<Value>(codec: ViewCodec<Value>): Value {
    return super.readNested({ readFrom: () => codec.readFrom(this) });
  }

  skipNestedView(codec: ViewSkipper): void {
    super.readNested({
      readFrom: () => {
        codec.skip(this);
      },
    });
  }

  readLengthPrefixedValue<Value>(decode: ViewDecoder<Value>): {
    readonly encoded: Uint8Array;
    readonly value: Value;
  } {
    const start = this.position;
    const body = this.readLengthPrefixedView();
    const nested = new BebopViewReader(body, this.options, this.nestingDepth, this.validates);
    const value = decode(nested);
    nested.finish();
    return { encoded: this.encodedFrom(start), value };
  }

  readArrayView<Value>(
    decode: ViewDecoder<Value>,
    elementSize?: number,
    skip: ViewDecoder<void> = (reader) => { decode(reader); },
  ): BebopArrayView<Value> {
    const start = this.position;
    const column = this.readColumn(this.readCollectionCount(), elementSize);
    if (elementSize === undefined) {
      this.validateColumn(column, skip);
    }
    return new ArrayView(this.encodedFrom(start), column, decode, this.context);
  }

  readFixedArrayView<Value>(
    count: number,
    decode: ViewDecoder<Value>,
    elementSize?: number,
    skip: ViewDecoder<void> = (reader) => { decode(reader); },
  ): BebopArrayView<Value> {
    const start = this.position;
    const column = this.readColumn(count, elementSize);
    if (elementSize === undefined) {
      this.validateColumn(column, skip);
    }
    return new ArrayView(this.encodedFrom(start), column, decode, this.context);
  }

  readMapView<Kind extends keyof MapKeys, Value>(
    kind: Kind,
    valueSize: number | undefined,
    decodeValue: ViewDecoder<Value>,
    skipValue: ViewDecoder<void> = (reader) => { decodeValue(reader); },
  ): BebopMapView<MapKeys[Kind], Value> {
    const start = this.position;
    const count = this.readCollectionCount();
    const key = mapKeys[kind];
    const keys = this.readColumn(count, key.width);
    const values = this.readColumn(count, valueSize);
    if (this.validates) {
      key.validate(keys);
      if (valueSize === undefined) {
        this.validateColumn(values, skipValue);
      }
    }
    return new MapView(this.encodedFrom(start), keys, values, key, decodeValue, this.context);
  }

  skipArray(skip: ViewDecoder<void>, elementSize?: number): void {
    this.skipFixedArray(this.readCollectionCount(), skip, elementSize);
  }

  skipFixedArray(count: number, skip: ViewDecoder<void>, elementSize?: number): void {
    const column = this.readColumn(count, elementSize);
    if (elementSize === undefined) {
      this.validateColumn(column, skip);
    }
  }

  private validateColumn(column: BebopColumn, skip: ViewDecoder<void>): void {
    if (this.validates && column.count > 0) {
      const reader = new ColumnReader(column, this.options, this.nestingDepth);
      for (let i = 0; i < column.count; i++) {
        reader.readSlotAt(i, skip);
      }
    }
  }
}

class ColumnReader extends BebopViewReader {
  readSlotAt<Value>(index: number, decode: ViewDecoder<Value>): Value {
    return this.readColumnSlot(index, decode);
  }
}

/** An immutable view over an encoded Bebop array. */
export interface BebopArrayView<Value> extends Iterable<Value> {
  readonly encoded: Uint8Array;
  readonly length: number;
  readonly size: number;
  at(index: number): Value | undefined;
  get(index: number): Value;
  toArray(): Value[];
}

class ArrayView<Value> implements BebopArrayView<Value> {
  constructor(
    readonly encoded: Uint8Array,
    private readonly column: BebopColumn,
    private readonly decode: ViewDecoder<Value>,
    private readonly context: BebopViewContext,
  ) {}

  get length(): number { return this.column.count; }
  get size(): number { return this.column.count; }

  at(index: number): Value | undefined {
    const normalized = index < 0 ? this.length + index : index;
    if (!Number.isInteger(normalized) || normalized < 0 || normalized >= this.length) {
      return undefined;
    }
    return this.get(normalized);
  }

  get(index: number): Value {
    if (!Number.isInteger(index) || index < 0 || index >= this.length) {
      throw new RangeError(`array index is out of bounds: ${index}`);
    }
    return readColumnSlot(this.column, index, this.decode, this.context);
  }

  *[Symbol.iterator](): Iterator<Value> {
    for (let index = 0; index < this.length; index++) {
      yield this.get(index);
    }
  }

  toArray(): Value[] {
    return Array.from(this);
  }
}

type SearchKey<Key> = Key | (Key extends BebopStringView ? string : never);

/** An immutable view over sorted Bebop map entries. */
export interface BebopMapView<Key, Value> extends Iterable<readonly [Key, Value]> {
  readonly encoded: Uint8Array;
  readonly size: number;
  get(key: SearchKey<Key>): Value | undefined;
  has(key: SearchKey<Key>): boolean;
  toMap(): Map<Key, Value>;
}

class MapView<Key extends BebopWireKey | BebopStringView, Value> implements BebopMapView<Key, Value> {
  private search?: (key: SearchKey<Key>) => number | undefined;

  constructor(
    readonly encoded: Uint8Array,
    private readonly keys: BebopColumn,
    private readonly values: BebopColumn,
    private readonly key: MapKeyCodec<Key>,
    private readonly decodeValue: ViewDecoder<Value>,
    private readonly context: BebopViewContext,
  ) {}

  get size(): number { return this.keys.count; }

  private valueAt(index: number): Value {
    return readColumnSlot(this.values, index, this.decodeValue, this.context);
  }

  private find(key: SearchKey<Key>): number | undefined {
    const search = this.search ??= this.key.search(this.keys);
    return search(key);
  }

  get(key: SearchKey<Key>): Value | undefined {
    const index = this.find(key);
    if (index !== undefined) {
      return this.valueAt(index);
    }
    return undefined;
  }

  has(key: SearchKey<Key>): boolean {
    return this.find(key) !== undefined;
  }

  *[Symbol.iterator](): Iterator<readonly [Key, Value]> {
    for (let index = 0; index < this.size; index++) {
      yield [this.key.read(this.keys, index), this.valueAt(index)] as const;
    }
  }

  toMap(): Map<Key, Value> {
    return new Map(this);
  }
}

type MapKeyCodec<Key> = {
  readonly width: number | undefined;
  read(keys: BebopColumn, index: number): Key;
  validate(keys: BebopColumn): void;
  search(keys: BebopColumn): (key: SearchKey<Key>) => number | undefined;
};

function fixedMapKey<Key extends number | bigint | boolean>(
  width: number, load: (wire: DataView, offset: number) => Key,
  searchSparse?: (wire: DataView, count: number) => (key: SearchKey<Key>) => number | undefined,
): MapKeyCodec<Key> {
  return {
    width,
    read(keys, index) {
      return load(keys.view, index * width);
    },
    validate(keys) {
      if (keys.count < 2) {
        return;
      }
      const wire = keys.view;
      let previous = load(wire, 0);
      for (let index = 1; index < keys.count; index++) {
        const key = load(wire, index * width);
        if (previous >= key) {
          throw new BebopRuntimeError("map keys must be strictly increasing");
        }
        previous = key;
      }
    },
    search(keys) {
      const count = keys.count;
      if (count === 0) {
        return () => undefined;
      }
      const wire = keys.view;
      const first = load(wire, 0);
      const last = load(wire, (count - 1) * width);
      if (typeof first === "number" && typeof last === "number" && last - first === count - 1) {
        return (key) => {
          if (typeof key !== "number") {
            return undefined;
          }
          const position = key - first;
          if (Number.isInteger(position) && position >= 0 && position < count) {
            return position;
          }
          return undefined;
        };
      }
      if (typeof first === "bigint" && typeof last === "bigint" && last - first === BigInt(count - 1)) {
        return (key) => {
          if (typeof key === "bigint" && key >= first && key <= last) {
            return Number(key - first);
          }
          return undefined;
        };
      }
      if (searchSparse !== undefined) {
        return searchSparse(wire, count);
      }
      return (key) => {
        let lower = 0;
        let upper = count;
        while (lower < upper) {
          const middle = lower + ((upper - lower) >>> 1);
          const candidate = load(wire, middle * width);
          if (candidate === key) {
            return middle;
          }
          if (candidate < key) {
            lower = middle + 1;
          } else {
            upper = middle;
          }
        }
        return undefined;
      };
    },
  };
}

function wideMapKey(width: 8 | 16, signed: boolean): MapKeyCodec<bigint> {
  function load(wire: DataView, offset: number): bigint {
    if (width === 8) {
      if (signed) return wire.getBigInt64(offset, true);
      return wire.getBigUint64(offset, true);
    }
    const high = signed ? wire.getBigInt64(offset + 8, true) : wire.getBigUint64(offset + 8, true);
    return (high << 64n) | wire.getBigUint64(offset, true);
  }

  return fixedMapKey(width, load, (wire, count) => {
    const highOffset = width - 4;
    return (key) => {
      const high = key >> BigInt(highOffset * 8);
      const limit = signed ? 0x8000_0000n : 0x1_0000_0000n;
      if (high >= limit || high < (signed ? -limit : 0n)) {
        return undefined;
      }
      const mostSignificant = Number(high);
      const low = Number(BigInt.asUintN(32, key));
      let middleLow = 0;
      let middleHigh = 0;
      if (width === 16) {
        middleLow = Number(BigInt.asUintN(32, key >> 32n));
        middleHigh = Number(BigInt.asUintN(32, key >> 64n));
      }
      return searchKeyColumn(count, (index) => {
        const offset = index * width;
        const at = offset + highOffset;
        let difference = (signed ? wire.getInt32(at, true) : wire.getUint32(at, true)) - mostSignificant;
        if (difference === 0 && width === 16) {
          difference = wire.getUint32(offset + 8, true) - middleHigh;
          if (difference === 0) {
            difference = wire.getUint32(offset + 4, true) - middleLow;
          }
        }
        if (difference !== 0) {
          return difference;
        }
        return wire.getUint32(offset, true) - low;
      });
    };
  });
}

const stringMapKey: MapKeyCodec<BebopStringView> = {
  width: undefined,
  read(keys, index) {
    const start = keys.startAt(index);
    return new BebopStringView(keys.payload.subarray(start, keys.endAt(index, start) - 1), false);
  },
  validate(keys) {
    let previousStart = 0;
    let previousEnd = 0;
    for (let index = 0; index < keys.count; index++) {
      const start = keys.startAt(index);
      const end = keys.endAt(index, start) - 1;
      if (end < start || keys.payload[end] !== 0) {
        throw new BebopRuntimeError("string missing NUL terminator");
      }
      validateUtf8(keys.payload, start, end);
      if (index > 0 && compareKeyBytes(keys.payload, start, end, keys.payload, previousStart, previousEnd) <= 0) {
        throw new BebopRuntimeError("map keys must be strictly increasing");
      }
      previousStart = start;
      previousEnd = end;
    }
  },
  search(keys) {
    const find = byteMapSearch(keys, 1);
    return (key) => {
      if (typeof key !== "string") {
        return find(key.bytes, key.bytes.length);
      }
      const encoded = mapKeyEncoder.encodeInto(key, mapKeyScratch);
      if (encoded.read === key.length) {
        return find(mapKeyScratch, encoded.written);
      }
      const bytes = mapKeyEncoder.encode(key);
      return find(bytes, bytes.length);
    };
  },
};

const uuidMapKey: MapKeyCodec<BebopUUIDValue> = {
  width: 16,
  read(keys, index) {
    return readUuidBytes(keys.payload, index * 16);
  },
  validate(keys) {
    const data = keys.payload;
    for (let index = 1; index < keys.count; index++) {
      const start = index * 16;
      if (compareKeyBytes(data, start, start + 16, data, start - 16, start) <= 0) {
        throw new BebopRuntimeError("map keys must be strictly increasing");
      }
    }
  },
  search(keys) {
    if (keys.count === 0) {
      return () => undefined;
    }
    const find = byteMapSearch(keys, 0);
    return (key) => find(encodeUuidBytes(key), 16);
  },
};

const mapKeyEncoder = new TextEncoder();
const mapKeyScratch = new Uint8Array(256);

function byteMapSearch(
  keys: BebopColumn, suffixBytes: number,
): (target: Uint8Array, length: number) => number | undefined {
  const count = keys.count;
  if (count === 0) {
    return () => undefined;
  }
  const data = keys.payload;
  const wire = keys.view;
  const last = keys.boundaryAt(count - 1);
  const limit = Math.min(keys.boundaryAt(1), data.length - last) - suffixBytes;
  let prefix = 0;
  while (prefix < limit && data[prefix] === data[last + prefix]) {
    prefix++;
  }
  return (target, length) => {
    if (length < prefix || compareKeyBytes(data, 0, prefix, target, 0, prefix) !== 0) {
      return undefined;
    }
    let firstWord: number | undefined;
    if (length >= prefix + 4) {
      firstWord = ((target[prefix]! << 24) | (target[prefix + 1]! << 16)
        | (target[prefix + 2]! << 8) | target[prefix + 3]!) >>> 0;
    }
    return searchKeyColumn(count, (index) => {
      const start = keys.boundaryAt(index) + prefix;
      const end = keys.boundaryAt(index + 1) - suffixBytes;
      if (firstWord !== undefined && end >= start + 4) {
        const order = wire.getUint32(start) - firstWord;
        if (order !== 0) {
          return order;
        }
        return compareKeyBytes(data, start + 4, end, target, prefix + 4, length);
      }
      return compareKeyBytes(data, start, end, target, prefix, length);
    });
  };
}

type MapKeys = {
  bool: boolean;
  byte: number;
  int8: number;
  int16: number;
  uint16: number;
  int32: number;
  uint32: number;
  int64: bigint;
  uint64: bigint;
  int128: bigint;
  uint128: bigint;
  string: BebopStringView;
  uuid: BebopUUIDValue;
};

const mapKeys: { [Kind in keyof MapKeys]: MapKeyCodec<MapKeys[Kind]> } = {
  bool: fixedMapKey(1, (wire, offset) => wire.getUint8(offset) !== 0),
  byte: fixedMapKey(1, (wire, offset) => wire.getUint8(offset)),
  int8: fixedMapKey(1, (wire, offset) => wire.getInt8(offset)),
  int16: fixedMapKey(2, (wire, offset) => wire.getInt16(offset, true)),
  uint16: fixedMapKey(2, (wire, offset) => wire.getUint16(offset, true)),
  int32: fixedMapKey(4, (wire, offset) => wire.getInt32(offset, true)),
  uint32: fixedMapKey(4, (wire, offset) => wire.getUint32(offset, true)),
  int64: wideMapKey(8, true),
  uint64: wideMapKey(8, false),
  int128: wideMapKey(16, true),
  uint128: wideMapKey(16, false),
  string: stringMapKey,
  uuid: uuidMapKey,
};

function searchKeyColumn(count: number, compare: (index: number) => number): number | undefined {
  let lower = 0;
  let upper = count;
  while (lower < upper) {
    const middle = lower + ((upper - lower) >>> 1);
    const order = compare(middle);
    if (order === 0) {
      return middle;
    }
    if (order < 0) {
      lower = middle + 1;
    } else {
      upper = middle;
    }
  }
  return undefined;
}

function readSlot<Value>(
  bytes: Uint8Array,
  decode: ViewDecoder<Value>,
  context: BebopViewContext,
  validate: boolean,
): Value {
  const reader = new BebopViewReader(bytes, context.options, context.depth, validate);
  const value = decode(reader);
  reader.finish();
  return value;
}

function readColumnSlot<Value>(
  column: BebopColumn, index: number, decode: ViewDecoder<Value>, context: BebopViewContext,
): Value {
  const reader = new ColumnReader(column, context.options, context.depth, false);
  return reader.readSlotAt(index, decode);
}

export function readMessageField<Value>(
  message: BebopMessageView,
  tag: number,
  decode: ViewDecoder<Value>,
): Value | undefined {
  const field = message.field(tag);
  if (field === undefined) {
    return undefined;
  }
  const reader = new BebopViewReader(field, message.readerOptions, message.readerDepth, false);
  const value = decode(reader);
  reader.finish();
  return value;
}

function resolveViewOptions(options: BebopReaderOptions): ResolvedBebopReaderOptions {
  if (options === defaultViewOptions) {
    return defaultViewOptions;
  }
  const resolved = resolveBebopReaderOptions(options);
  return resolved.copyArrays
    ? Object.freeze({ ...resolved, copyArrays: false })
    : resolved;
}
