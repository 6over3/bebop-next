import { compareKeyBytes, compareKeys, orderKey, type BebopColumn, type BebopKeyOrder, type BebopWireKey } from "./boundary.js";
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
import { BebopUUID, type BebopUUID as BebopUUIDValue } from "./uuid.js";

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

  readMapView<Key extends BebopWireKey | BebopStringView, Value>(
    kind: BebopKeyOrder,
    keySize: number | undefined,
    valueSize: number | undefined,
    decodeKey: ViewDecoder<Key>,
    decodeValue: ViewDecoder<Value>,
    skipValue: ViewDecoder<void> = (reader) => { decodeValue(reader); },
  ): BebopMapView<Key, Value> {
    const start = this.position;
    const count = this.readCollectionCount();
    const keys = this.readColumn(count, keySize);
    const values = this.readColumn(count, valueSize);
    if (this.validates) {
      const keyReader = new ColumnReader(keys, this.options, this.nestingDepth);
      let previous: ReturnType<typeof viewKey> | undefined;
      for (let i = 0; i < count; i++) {
        const key = viewKey(keyReader.readSlotAt(i, decodeKey), kind);
        if (previous !== undefined && compareKeys(previous, key) >= 0) {
          throw new BebopRuntimeError("map keys must be strictly increasing");
        }
        previous = key;
      }
      if (valueSize === undefined) {
        this.validateColumn(values, skipValue);
      }
    }
    return new MapView(this.encodedFrom(start), keys, values, decodeKey, decodeValue, kind, this.context);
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
  constructor(
    readonly encoded: Uint8Array,
    private readonly keys: BebopColumn,
    private readonly values: BebopColumn,
    private readonly decodeKey: ViewDecoder<Key>,
    private readonly decodeValue: ViewDecoder<Value>,
    private readonly kind: BebopKeyOrder,
    private readonly context: BebopViewContext,
  ) {}

  get size(): number { return this.keys.count; }

  private keyAt(index: number): Key {
    return readColumnSlot(this.keys, index, this.decodeKey, this.context);
  }

  private valueAt(index: number): Value {
    return readColumnSlot(this.values, index, this.decodeValue, this.context);
  }

  private find(key: SearchKey<Key>): number | undefined {
    if (this.size === 0) {
      return undefined;
    }
    const target = viewKey(key, this.kind);
    if (this.kind === "string" && target instanceof Uint8Array) {
      return this.search(index => {
        const start = this.keys.startAt(index);
        const end = this.keys.endAt(index, start);
        return compareKeyBytes(this.keys.payload, start, end - 1, target);
      });
    }
    const reader = new ColumnReader(this.keys, this.context.options, this.context.depth, false);
    return this.search(index => {
      const candidate = reader.readSlotAt(index, this.decodeKey);
      return compareKeys(viewKey(candidate, this.kind), target);
    });
  }

  private search(compare: (index: number) => number): number | undefined {
    let first = 0;
    let last = this.size;
    while (first < last) {
      const middle = first + Math.floor((last - first) / 2);
      const order = compare(middle);
      if (order === 0) {
        return middle;
      }
      if (order < 0) {
        first = middle + 1;
      } else {
        last = middle;
      }
    }
    return undefined;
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
      yield [this.keyAt(index), this.valueAt(index)] as const;
    }
  }

  toMap(): Map<Key, Value> {
    return new Map(this);
  }
}

function viewKey(key: BebopWireKey | BebopStringView, kind: BebopKeyOrder): ReturnType<typeof orderKey> {
  if (key instanceof BebopStringView) {
    return key.bytes;
  }
  return orderKey(key, kind);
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
