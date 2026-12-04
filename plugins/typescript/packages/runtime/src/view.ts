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
import { BebopIndexReader, compareIndexBytes, fencedKey, viewIndexNone, type BebopIndexBlock } from "./view-index.js";

import { normalizeUUIDKey } from "./uuid.js";

export type { BebopIndexBlock } from "./view-index.js";

/** A validated UTF-8 value that remains backed by the encoded input. */
export class BebopStringView {
  private decoded: string | undefined;

  /** The bytes remain owned by the input buffer and must not be mutated. */
  constructor(readonly bytes: Uint8Array, checked = true) {
    if (checked) validateUtf8(bytes);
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
type PlainMapTable = { readonly end: number; readonly keys: ReadonlyMap<unknown, number> };
type PlainMapLookups = {
  readonly tables: Map<number, PlainMapTable>;
  readonly data: DataView;
  preparing: boolean;
};
type BebopViewContext = {
  readonly options: ResolvedBebopReaderOptions;
  readonly depth: number;
  readonly mapLookups?: PlainMapLookups | undefined;
};

export type BebopViewOptions = BebopReaderOptions & {
  /** Index bytes produced for this exact payload. Keep both buffers immutable while viewing. */
  readonly index?: Uint8Array;
  /** Select trusted access for immutable byte pairs from the same encode call. */
  readonly indexValidation?: "checked" | "trusted";
  /** Build hash lookups for every map while opening the view. */
  readonly mapLookup?: "hash";
};

type ViewIndexCursor = {
  readonly index: BebopIndexReader;
  readonly block: number;
  readonly base: number;
};

type IndexedCollection = {
  readonly index: BebopIndexReader;
  readonly block: BebopIndexBlock;
  readonly start: number;
  readonly end: number;
};

type MapFences<Value> = {
  readonly stride: number;
  readonly signed: boolean;
  readonly readScalar?: (data: DataView, offset: number) => Value;
};

type MapIndexShape<Value> = {
  readonly leafValues: boolean;
  readonly stringKeys: boolean;
  readonly uuidKeys?: boolean;
  readonly fences?: MapFences<Value>;
};

const indexKeyEncoder = new TextEncoder();
const defaultViewOptions = resolveBebopReaderOptions({ copyArrays: false });
let indexKeyScratch: Uint8Array | undefined;

/** A zero-copy cursor used by generated aggregate views. */
export class BebopViewReader extends BebopReader {
  readonly encoded: Uint8Array;

  constructor(
    encoded: Uint8Array,
    options?: BebopReaderOptions,
    depth = 0,
    private readonly cursor?: ViewIndexCursor,
    private readonly verifiedStrings = false,
    readonly plainMapLookups?: PlainMapLookups,
  ) {
    super(encoded, resolveViewOptions(options), depth);
    this.encoded = encoded;
  }

  /** @internal */
  static indexed(encoded: Uint8Array, options: BebopViewOptions | undefined, id: bigint): BebopViewReader {
    if (options === undefined) return new BebopViewReader(encoded);
    if (options.index === undefined) {
      if (options.mapLookup === "hash") {
        const data = new DataView(encoded.buffer, encoded.byteOffset, encoded.byteLength);
        const lookups: PlainMapLookups = { tables: new Map(), data, preparing: true };
        return new BebopViewReader(encoded, options, 0, undefined, false, lookups);
      }
      return new BebopViewReader(encoded, options);
    }
    const index = new BebopIndexReader(
      encoded, options.index, id, options.indexValidation !== "trusted", options.mapLookup === "hash",
    );
    return new BebopViewReader(encoded, options, 0, { index, block: index.root, base: 0 });
  }

  /** @internal */
  recordIndex(fields: number): BebopIndexBlock | undefined {
    return this.indexBlock(fields + 1, 2);
  }

  /** @internal */
  indexedField<Value>(block: BebopIndexBlock, field: number, decode: ViewDecoder<Value>): Value {
    const cursor = this.cursor!;
    const start = block.word(field);
    const end = block.word(field + 1);
    if (start !== cursor.base + this.position || end < start) return malformedIndex();
    return decodeRange(cursor.index, this.readView(end - start), start, block.child(field, 1), {
      options: this.options, depth: this.nestingDepth,
    }, decode);
  }

  /** @internal */
  indexedMessageField<Value>(
    message: BebopMessageView, block: BebopIndexBlock, tag: number, slot: number, decode: ViewDecoder<Value>,
  ): Value | undefined {
    const field = message.field(tag);
    const start = block.word(slot);
    const child = block.child(slot, 1);
    if (field === undefined) {
      if (start !== viewIndexNone || child !== viewIndexNone) return malformedIndex();
      return undefined;
    }
    const index = this.cursor!.index;
    if (start !== field.byteOffset - index.payload.byteOffset) return malformedIndex();
    return decodeRange(index, field, start, child, {
      options: resolveViewOptions(message.readerOptions), depth: message.readerDepth,
    }, decode);
  }

  /** @internal */
  indexedUnionValue<Value>(decode: ViewDecoder<Value>): Value {
    return this.indexedUnion === undefined ? decode(this) : this.indexedField(this.indexedUnion, 0, decode);
  }

  private indexedUnion?: BebopIndexBlock | undefined;

  private indexBlock(count: number, kind?: number): BebopIndexBlock | undefined {
    const cursor = this.cursor;
    if (cursor === undefined || cursor.block === viewIndexNone) return undefined;
    return cursor.index.block(cursor.block, count, kind);
  }

  private readIndexedCollection(count: number, kind?: number): IndexedCollection | undefined {
    const block = this.indexBlock(count + 1, kind);
    if (block === undefined) return undefined;
    if (kind === undefined && block.kind !== 1 && block.kind !== 2) return malformedIndex();
    const cursor = this.cursor!;
    const start = block.word(0);
    const end = block.word(count);
    if (start !== cursor.base + this.position || end < start) return malformedIndex();
    this.skip(end - start);
    return { index: cursor.index, block, start, end };
  }

  get position(): number { return this.index; }
  get remaining(): number { return this.length - this.index; }

  finish(): void {
    if (this.remaining !== 0) throw new BebopRuntimeError("Bebop value contains trailing data");
  }

  /** @internal */
  finishIndexed(): void {
    this.finish();
    if (this.cursor !== undefined) {
      this.cursor.index.checked = false;
      this.cursor.index.preparingMaps = false;
    }
    if (this.plainMapLookups !== undefined) this.plainMapLookups.preparing = false;
  }

  /** @internal */
  get needsIndexValidation(): boolean {
    const index = this.cursor?.index;
    if (index !== undefined) {
      return index.checked || index.preparingMaps;
    }
    return this.plainMapLookups?.preparing === true;
  }

  encodedFrom(from: number): Uint8Array {
    return this.encoded.subarray(from, this.position);
  }

  readUUID(): BebopUUIDValue { return BebopUUID.readFrom(this); }

  skipString(): void {
    const bytes = this.readStringBytes();
    if (!this.verifiedStrings) validateUtf8(bytes);
  }

  skipMessage(): void {
    const bodyLength = this.readUint32();
    if (bodyLength === 0) throw new BebopRuntimeError("message body is empty");
    this.skip(bodyLength);
  }

  skipLengthPrefixed(): void {
    this.skip(this.readUint32());
  }

  readStringView(): BebopStringView {
    return new BebopStringView(this.readStringBytes(), !this.verifiedStrings);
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
    const cursor = this.cursor;
    const block = this.recordIndex(1);
    let nested: BebopViewReader;
    if (cursor === undefined || block === undefined) {
      nested = new BebopViewReader(body, this.options, this.nestingDepth, undefined, false, this.plainMapLookups);
    } else {
      const base = cursor.base + start + 4;
      if (block.word(0) !== base + 1 || block.word(1) !== base + body.length) return malformedIndex();
      nested = new BebopViewReader(body, this.options, this.nestingDepth, { ...cursor, base });
      nested.indexedUnion = block;
    }
    const value = decode(nested);
    nested.finish();
    return { encoded: this.encoded.subarray(start, this.position), value };
  }

  readArrayView<Value>(
    decode: ViewDecoder<Value>,
    elementSize?: number,
    skip: (reader: BebopViewReader) => void = decode,
  ): BebopArrayView<Value> {
    const start = this.position;
    const count = this.readCollectionCount();
    const bodyStart = this.position;
    const portable = this.readIndexedCollection(count);
    if (portable !== undefined) {
      if (elementSize !== undefined) return malformedIndex();
    } else if (elementSize === undefined) {
      let visit: ViewDecoder<void> = skip;
      if (this.plainMapLookups?.preparing) visit = decode;
      for (let index = 0; index < count; index++) visit(this);
    } else {
      this.skip(checkedByteCount(count, elementSize));
    }
    const encoded = this.encoded.subarray(start, this.position);
    let body = encoded;
    if (portable === undefined) body = this.encoded.subarray(bodyStart, this.position);
    const view = new ArrayView(
      encoded,
      body,
      count,
      decode,
      { options: this.options, depth: this.nestingDepth, mapLookups: this.plainMapLookups },
      elementSize,
      skip,
      undefined,
      portable,
    );
    view.validateIndex();
    return view;
  }

  readFixedArrayView<Value>(
    count: number,
    decode: ViewDecoder<Value>,
    elementSize?: number,
    skip: (reader: BebopViewReader) => void = decode,
  ): BebopArrayView<Value> {
    this.validateCollectionLength(count);
    const start = this.position;
    const portable = this.readIndexedCollection(count);
    if (portable !== undefined) {
      if (elementSize !== undefined) return malformedIndex();
    } else if (elementSize === undefined) {
      let visit: ViewDecoder<void> = skip;
      if (this.plainMapLookups?.preparing) visit = decode;
      for (let index = 0; index < count; index++) visit(this);
    } else {
      this.skip(checkedByteCount(count, elementSize));
    }
    const encoded = this.encoded.subarray(start, this.position);
    const view = new ArrayView(
      encoded,
      encoded,
      count,
      decode,
      { options: this.options, depth: this.nestingDepth, mapLookups: this.plainMapLookups },
      elementSize,
      skip,
      undefined,
      portable,
    );
    view.validateIndex();
    return view;
  }

  readMapView<Key, Value>(
    decodeKey: ViewDecoder<Key>,
    decodeValue: ViewDecoder<Value>,
    skipKey: (reader: BebopViewReader) => void = decodeKey,
    skipValue: (reader: BebopViewReader) => void = decodeValue,
    shape?: MapIndexShape<Value>,
  ): BebopMapView<Key, Value> {
    const start = this.position;
    const count = this.readCollectionCount();
    const bodyStart = this.position;
    const fences = shape?.fences;
    let portable: IndexedCollection | undefined;
    if (fences === undefined) {
      portable = this.readIndexedCollection(count, shape?.leafValues ? 1 : 3);
    } else {
      const block = this.indexBlock(Math.ceil(count / 8), 4);
      if (block !== undefined) {
        const cursor = this.cursor!;
        const start = cursor.base + this.position;
        this.skip(checkedByteCount(count, fences.stride));
        portable = { index: cursor.index, block, start, end: cursor.base + this.position };
      }
    }
    let plainLookup: ReadonlyMap<unknown, number> | undefined;
    const plain = this.plainMapLookups;
    if (portable === undefined && plain?.preparing && count !== 0) {
      const keys = new Map<unknown, number>();
      for (let index = 0; index < count; index++) {
        let key: unknown;
        if (shape?.stringKeys) {
          key = this.readString();
        } else {
          key = mapLookupKey(decodeKey(this));
        }
        keys.set(key, this.position - bodyStart);
        if (keys.size !== index + 1) throw new BebopRuntimeError("map contains a duplicate key");
        if (shape?.leafValues) skipValue(this);
        else decodeValue(this);
      }
      plain.tables.set(this.encoded.byteOffset + bodyStart, {
        end: this.encoded.byteOffset + this.position,
        keys,
      });
      plainLookup = keys;
    } else if (portable === undefined) {
      const table = plain?.tables.get(this.encoded.byteOffset + bodyStart);
      if (table !== undefined) {
        plainLookup = table.keys;
        this.skip(table.end - this.encoded.byteOffset - this.position);
      } else {
        for (let index = 0; index < count; index++) {
          skipKey(this);
          skipValue(this);
        }
      }
    }
    const encoded = this.encoded.subarray(start, this.position);
    let body = encoded;
    if (portable === undefined) body = this.encoded.subarray(bodyStart, this.position);
    const view = new MapView(
      encoded,
      body,
      count,
      decodeKey,
      decodeValue,
      { options: this.options, depth: this.nestingDepth, mapLookups: plain },
      skipValue,
      portable,
      fences,
      shape?.stringKeys,
      shape?.uuidKeys,
      plainLookup,
    );
    view.validateIndex();
    return view;
  }

  skipArray(skip: (reader: BebopViewReader) => void, elementSize?: number): void {
    const count = this.readCollectionCount();
    if (elementSize === undefined) {
      for (let index = 0; index < count; index++) skip(this);
    } else {
      this.skip(checkedByteCount(count, elementSize));
    }
  }

  skipFixedArray(
    count: number,
    skip: (reader: BebopViewReader) => void,
    elementSize?: number,
  ): void {
    this.validateCollectionLength(count);
    if (elementSize === undefined) {
      for (let index = 0; index < count; index++) skip(this);
    } else {
      this.skip(checkedByteCount(count, elementSize));
    }
  }

  skipMap(
    skipKey: (reader: BebopViewReader) => void,
    skipValue: (reader: BebopViewReader) => void,
  ): void {
    const count = this.readCollectionCount();
    for (let index = 0; index < count; index++) {
      skipKey(this);
      skipValue(this);
    }
  }
}

/** An immutable, lazy view over an encoded Bebop array. */
export interface BebopArrayView<Value> extends Iterable<Value> {
  readonly encoded: Uint8Array;
  readonly length: number;
  /** Build byte offsets in caller-owned storage. Keep the storage unchanged while using the result. */
  index(offsets: Uint32Array | Float64Array): BebopArrayView<Value>;
  at(index: number): Value | undefined;
  get(index: number): Value;
  toArray(): Value[];
}

class ArrayView<Value> implements BebopArrayView<Value> {
  constructor(
    readonly encoded: Uint8Array,
    private readonly body: Uint8Array,
    readonly length: number,
    private readonly decode: ViewDecoder<Value>,
    private readonly context: BebopViewContext,
    private readonly elementSize?: number,
    private readonly skip: (reader: BebopViewReader) => void = decode,
    private readonly offsets?: Uint32Array | Float64Array,
    private readonly portable?: IndexedCollection,
  ) {}

  validateIndex(): void {
    const portable = this.portable;
    if (portable?.index.checked) {
      for (let row = 0; row < this.length; row++) this.get(row);
    } else if (portable?.index.preparingMaps && portable.block.kind === 2) {
      for (let row = 0; row < this.length; row++) {
        if (portable.block.child(row, 1) !== viewIndexNone) this.get(row);
      }
    }
  }

  index(offsets: Uint32Array | Float64Array): BebopArrayView<Value> {
    if (this.elementSize !== undefined || this.portable !== undefined) {
      return this;
    }
    if (offsets.length <= this.length) {
      throw new RangeError(`array index storage requires ${this.length + 1} offsets`);
    }
    if (offsets.BYTES_PER_ELEMENT === 4 && this.body.byteLength > 0xffff_ffff) {
      throw new RangeError("array byte offsets above 4 GiB require Float64Array storage");
    }
    const reader = collectionReader(this.body, this.context);
    for (let index = 0; index < this.length; index++) {
      offsets[index] = reader.position;
      this.skip(reader);
    }
    offsets[this.length] = reader.position;
    reader.finish();
    return new ArrayView(
      this.encoded, this.body, this.length, this.decode, this.context,
      this.elementSize, this.skip, offsets.subarray(0, this.length + 1),
    );
  }

  at(index: number): Value | undefined {
    const normalized = index < 0 ? this.length + index : index;
    if (!Number.isInteger(normalized) || normalized < 0 || normalized >= this.length) return undefined;
    return this.get(normalized);
  }

  get(index: number): Value {
    if (!Number.isInteger(index) || index < 0 || index >= this.length) {
      throw new RangeError(`array index is out of bounds: ${index}`);
    }
    const portable = this.portable;
    if (portable !== undefined) {
      const { block } = portable;
      const child = block.kind === 2 ? block.child(index, 1) : viewIndexNone;
      return decodeCollectionRange(portable, block.word(index), block.word(index + 1), child, this.context, this.decode);
    }
    if (this.offsets !== undefined) {
      return this.decode(collectionReader(
        this.body.subarray(this.offsets[index]!, this.offsets[index + 1]!),
        this.context,
      ));
    }
    if (this.elementSize !== undefined) {
      const offset = checkedByteCount(index, this.elementSize);
      return this.decode(collectionReader(
        this.body.subarray(offset, offset + this.elementSize),
        this.context,
      ));
    }
    const reader = collectionReader(this.body, this.context);
    for (let current = 0; current < index; current++) {
      this.skip(reader);
    }
    return this.decode(reader);
  }

  *[Symbol.iterator](): Iterator<Value> {
    if (this.portable !== undefined) {
      for (let index = 0; index < this.length; index++) yield this.get(index);
      return;
    }
    const reader = collectionReader(this.body, this.context);
    for (let index = 0; index < this.length; index++) yield this.decode(reader);
  }

  toArray(): Value[] {
    return Array.from(this);
  }
}

/** A lazy, wire-order view over encoded Bebop map entries. */
export interface BebopMapView<Key, Value> extends Iterable<readonly [Key, Value]> {
  readonly encoded: Uint8Array;
  readonly size: number;
  get(key: Key | (Key extends BebopStringView ? string : never)): Value | undefined;
  has(key: Key | (Key extends BebopStringView ? string : never)): boolean;
  toMap(): Map<Key, Value>;
}

class MapView<Key, Value> implements BebopMapView<Key, Value> {
  private lookup: ReadonlyMap<unknown, number> | undefined;

  constructor(
    readonly encoded: Uint8Array,
    private readonly body: Uint8Array,
    readonly size: number,
    private readonly decodeKey: ViewDecoder<Key>,
    private readonly decodeValue: ViewDecoder<Value>,
    private readonly context: BebopViewContext,
    private readonly skipValue: (reader: BebopViewReader) => void = decodeValue,
    private readonly portable?: IndexedCollection,
    private readonly fences?: MapFences<Value>,
    private readonly stringKeys = false,
    private readonly uuidKeys = false,
    plainLookup?: ReadonlyMap<unknown, number>,
  ) {
    this.lookup = plainLookup;
    if (portable !== undefined && !portable.index.checked && !portable.index.preparingMaps) {
      this.lookup = portable.index.mapLookups?.get(portable.start);
    }
  }

  validateIndex(): void {
    const portable = this.portable;
    if (portable === undefined) return;
    const { checked, preparingMaps, mapLookups } = portable.index;
    if (!checked && !preparingMaps) return;
    let lookup: Map<unknown, number> | undefined;
    if (preparingMaps && this.size !== 0) lookup = new Map();
    if (this.fences?.readScalar !== undefined) {
      const { stride, signed } = this.fences;
      const { payloadData } = portable.index;
      const sign = signed ? 0x8000_0000 : 0;
      let previous = -1;
      for (let row = 0; row < this.size; row++) {
        const raw = payloadData.getUint32(portable.start + row * stride, true);
        const order = (raw ^ sign) >>> 0;
        if (checked && (order <= previous || ((row & 7) === 0 && portable.block.word(row >>> 3) !== order))) {
          malformedIndex();
        }
        if (lookup !== undefined) {
          let key = raw;
          if (signed) key |= 0;
          lookup.set(key, row);
        }
        previous = order;
      }
    } else {
      let previous: Key | undefined;
      for (let row = 0; row < this.size; row++) {
        let key: Key;
        if (portable.block.kind === 1) {
          const reader = this.portableLeafReader(row, portable);
          key = this.decodeKey(reader);
          if (checked) {
            this.decodeValue(reader);
            reader.finish();
          }
        } else {
          key = this.portableKey(row, portable);
          if (checked || (portable.block.kind === 3 && portable.block.child(row, 2) !== viewIndexNone)) {
            this.portableValue(row, portable);
          }
        }
        if (checked && row !== 0 && compareViewKey(previous, key) >= 0) malformedIndex();
        if (checked && this.fences !== undefined && (row & 7) === 0 &&
            portable.block.word(row >>> 3) !== fencedKey(Number(key), this.fences.signed)) {
          malformedIndex();
        }
        previous = key;
        if (lookup !== undefined) lookup.set(mapLookupKey(key), row);
      }
    }
    if (lookup !== undefined) {
      this.lookup = lookup;
      mapLookups!.set(portable.start, lookup);
    }
  }

  get(key: Key | (Key extends BebopStringView ? string : never)): Value | undefined {
    const query = this.queryKey(key);
    if (this.portable !== undefined) {
      const row = this.findRow(query);
      if (row < 0) return undefined;
      return this.portableValue(row, this.portable);
    }
    if (this.lookup !== undefined) {
      const offset = this.lookup.get(mapLookupKey(query));
      if (offset === undefined) return undefined;
      const data = this.context.mapLookups?.data;
      if (data !== undefined && this.fences?.readScalar !== undefined) {
        return this.fences.readScalar(data, this.body.byteOffset - data.byteOffset + offset);
      }
      return this.decodeValue(collectionReader(this.body.subarray(offset), this.context));
    }
    const reader = collectionReader(this.body, this.context);
    for (let index = 0; index < this.size; index++) {
      if (viewKeysEqual(this.decodeKey(reader), query)) {
        return this.decodeValue(reader);
      }
      this.skipValue(reader);
    }
    return undefined;
  }

  has(key: Key | (Key extends BebopStringView ? string : never)): boolean {
    const query = this.queryKey(key);
    if (this.portable !== undefined) return this.findRow(query) >= 0;
    if (this.lookup !== undefined) return this.lookup.has(mapLookupKey(query));
    const reader = collectionReader(this.body, this.context);
    for (let index = 0; index < this.size; index++) {
      if (viewKeysEqual(this.decodeKey(reader), query)) {
        return true;
      }
      this.skipValue(reader);
    }
    return false;
  }

  *[Symbol.iterator](): Iterator<readonly [Key, Value]> {
    const portable = this.portable;
    if (portable !== undefined) {
      for (let row = 0; row < this.size; row++) {
        yield [this.portableKey(row, portable), this.portableValue(row, portable)] as const;
      }
      return;
    }
    const reader = collectionReader(this.body, this.context);
    for (let index = 0; index < this.size; index++) {
      yield [this.decodeKey(reader), this.decodeValue(reader)] as const;
    }
  }

  toMap(): Map<Key, Value> {
    const values = new Map<Key, Value>();
    let stringKeys: Set<string> | undefined;
    for (const [key, value] of this) {
      if (key instanceof BebopStringView) {
        const keys = (stringKeys ??= new Set());
        if (keys.has(key.string)) throw new BebopRuntimeError("map contains a duplicate key");
        keys.add(key.string);
      } else if (values.has(key)) {
        throw new BebopRuntimeError("map contains a duplicate key");
      }
      values.set(key, value);
    }
    return values;
  }

  private queryKey(key: unknown): unknown {
    if (this.uuidKeys && typeof key === "string") return normalizeUUIDKey(key);
    return key;
  }

  private findRow(key: unknown): number {
    const lookup = this.lookup;
    if (lookup !== undefined) {
      const row = lookup.get(mapLookupKey(key));
      if (row !== undefined) return row;
      if (typeof key === "string") {
        if (this.stringKeys && !key.isWellFormed()) return lookup.get(key.toWellFormed()) ?? -1;
      }
      return -1;
    }

    const portable = this.portable!;
    if (this.fences !== undefined) return this.findFenced(key, portable, this.fences);
    if (this.stringKeys) {
      if (key instanceof BebopStringView) {
        return this.findStringKey(key.bytes, key.bytes.length, portable);
      }
      if (typeof key === "string") {
        const scratch = (indexKeyScratch ??= new Uint8Array(256));
        const encoded = indexKeyEncoder.encodeInto(key, scratch);
        if (encoded.read === key.length) {
          return this.findStringKey(scratch, encoded.written, portable);
        }
        const bytes = indexKeyEncoder.encode(key);
        return this.findStringKey(bytes, bytes.length, portable);
      }
      return -1;
    }
    let low = 0;
    let high = this.size;
    let bytes: Uint8Array | undefined;
    while (low < high) {
      const mid = low + Math.floor((high - low) / 2);
      const current = this.portableKey(mid, portable);
      let order: number;
      if (current instanceof BebopStringView) {
        if (bytes === undefined) {
          if (key instanceof BebopStringView) bytes = key.bytes;
          else if (typeof key === "string") bytes = indexKeyEncoder.encode(key);
          else return -1;
        }
        order = compareIndexBytes(current.bytes, bytes);
      } else {
        order = compareViewKey(current, key);
      }
      if (order === 0) return mid;
      if (order < 0) low = mid + 1;
      else high = mid;
    }
    return -1;
  }

  private portableKey(row: number, portable: IndexedCollection): Key {
    if (this.fences !== undefined) {
      const offset = portable.start + row * this.fences.stride;
      return decodeCollectionRange(portable, offset, offset + 4, viewIndexNone, this.context, this.decodeKey);
    }
    const { block } = portable;
    if (block.kind === 1) {
      const reader = this.portableLeafReader(row, portable);
      return this.decodeKey(reader);
    }
    return decodeCollectionRange(portable, block.word(row), block.word(row, 1), viewIndexNone, this.context, this.decodeKey);
  }

  private portableValue(row: number, portable: IndexedCollection): Value {
    if (this.fences !== undefined) {
      const offset = portable.start + row * this.fences.stride;
      if (this.fences.readScalar !== undefined) {
        return this.fences.readScalar(portable.index.payloadData, offset + 4);
      }
      return decodeCollectionRange(portable, offset + 4, offset + this.fences.stride, viewIndexNone, this.context, this.decodeValue);
    }
    const { block } = portable;
    if (block.kind === 1) {
      const reader = this.portableLeafReader(row, portable);
      if (this.stringKeys) reader.skipString();
      else this.decodeKey(reader);
      const value = this.decodeValue(reader);
      reader.finish();
      return value;
    }
    return decodeCollectionRange(portable, block.word(row, 1), block.word(row + 1), block.child(row, 2), this.context, this.decodeValue);
  }

  private portableLeafReader(row: number, portable: IndexedCollection): BebopViewReader {
    const start = portable.block.word(row);
    const end = portable.block.word(row + 1);
    if (start < portable.start || start > end || end > portable.end) return malformedIndex();
    return new BebopViewReader(portable.index.payload.subarray(start, end),
      this.context.options, this.context.depth, undefined, !portable.index.checked);
  }

  private findStringKey(key: Uint8Array, keyLength: number, portable: IndexedCollection): number {
    const { block, index } = portable;
    const { payload, payloadData } = index;
    const width = block.kind === 1 ? 4 : 12;
    let firstWord: number | undefined;
    if (keyLength >= 4) {
      firstWord = ((key[0]! << 24) | (key[1]! << 16) | (key[2]! << 8) | key[3]!) >>> 0;
    }
    let low = 0;
    let high = this.size;
    while (low < high) {
      const row = low + ((high - low) >>> 1);
      const start = block.data.getUint32(block.start + row * width, true);
      const length = payloadData.getUint32(start, true);
      const common = Math.min(length, keyLength);
      let i = 0;
      let order = 0;
      if (firstWord !== undefined && common >= 4) {
        order = payloadData.getUint32(start + 4) - firstWord;
        i = 4;
      }
      while (order === 0 && i < common) {
        order = payload[start + 4 + i]! - key[i]!;
        i++;
      }
      if (order === 0) order = length - keyLength;
      if (order === 0) return row;
      if (order < 0) low = row + 1;
      else high = row;
    }
    return -1;
  }

  private findFenced(key: unknown, portable: IndexedCollection, fences: MapFences<Value>): number {
    if (typeof key !== "number" || !Number.isInteger(key) || this.size === 0) return -1;
    if (fences.signed ? key < -0x8000_0000 || key > 0x7fff_ffff : key < 0 || key > 0xffff_ffff) return -1;
    const target = fencedKey(key, fences.signed);
    const { block } = portable;
    let group = 0;
    let remaining = block.count;
    while (remaining > 1) {
      const half = remaining >>> 1;
      const match = block.data.getUint32(block.start + (group + half) * 4, true) <= target;
      group += Number(match) * half;
      remaining -= half;
    }
    const { payloadData } = portable.index;
    const sign = fences.signed ? 0x8000_0000 : 0;
    let row = group * 8;
    const end = Math.min(row + 8, this.size);
    for (let step = 4; step !== 0; step >>>= 1) {
      if (row + step < end &&
          ((payloadData.getUint32(portable.start + (row + step) * fences.stride, true) ^ sign) >>> 0) <= target) {
        row += step;
      }
    }
    const found = (payloadData.getUint32(portable.start + row * fences.stride, true) ^ sign) >>> 0;
    return found === target ? row : -1;
  }
}

function compareViewKey(left: unknown, right: unknown): number {
  if (left === right) return 0;
  if (left instanceof BebopStringView && right instanceof BebopStringView) return compareIndexBytes(left.bytes, right.bytes);
  if (typeof left === "number" && typeof right === "number") return left < right ? -1 : 1;
  if (typeof left === "bigint" && typeof right === "bigint") return left < right ? -1 : 1;
  if (typeof left === "string" && typeof right === "string") {
    return left < right ? -1 : 1;
  }
  if (typeof left === "boolean" && typeof right === "boolean") return left ? 1 : -1;
  return 1;
}

function decodeCollectionRange<Value>(
  collection: IndexedCollection,
  start: number,
  end: number,
  child: number,
  context: BebopViewContext,
  decode: ViewDecoder<Value>,
): Value {
  if (start < collection.start || end < start || end > collection.end) return malformedIndex();
  const index = collection.index;
  return decodeRange(index, index.payload.subarray(start, end), start, child, context, decode);
}

function decodeRange<Value>(
  index: BebopIndexReader,
  bytes: Uint8Array,
  base: number,
  block: number,
  context: BebopViewContext,
  decode: ViewDecoder<Value>,
): Value {
  const cursor = block === viewIndexNone ? undefined : { index, block, base };
  const reader = new BebopViewReader(bytes, context.options, context.depth, cursor, !index.checked);
  const value = decode(reader);
  reader.finish();
  return value;
}

function malformedIndex(): never {
  throw new BebopRuntimeError("malformed Bebop view index");
}

function mapLookupKey(key: unknown): unknown {
  if (key instanceof BebopStringView) return key.string;
  return key;
}

function collectionReader(encoded: Uint8Array, context: BebopViewContext): BebopViewReader {
  return new BebopViewReader(encoded, context.options, context.depth, undefined, false, context.mapLookups);
}

function viewKeysEqual(left: unknown, right: unknown): boolean {
  if (Object.is(left, right) || left === right) return true;
  if (left instanceof BebopStringView) {
    return typeof right === "string" || right instanceof BebopStringView
      ? left.equals(right)
      : false;
  }
  return right instanceof BebopStringView && typeof left === "string" && right.equals(left);
}

export function readMessageField<Value>(
  message: BebopMessageView,
  tag: number,
  decode: ViewDecoder<Value>,
  parent?: BebopViewReader,
): Value | undefined {
  const field = message.field(tag);
  if (field === undefined) return undefined;
  const reader = new BebopViewReader(
    field, message.readerOptions, message.readerDepth, undefined, false, parent?.plainMapLookups,
  );
  const value = decode(reader);
  reader.finish();
  return value;
}

function checkedByteCount(count: number, elementSize: number): number {
  if (!Number.isSafeInteger(count) || count < 0 || !Number.isSafeInteger(elementSize) || elementSize < 0) {
    throw new BebopRuntimeError("invalid array dimensions");
  }
  const byteCount = count * elementSize;
  if (!Number.isSafeInteger(byteCount)) throw new BebopRuntimeError("array byte length overflow");
  return byteCount;
}

function resolveViewOptions(options: BebopReaderOptions | undefined): ResolvedBebopReaderOptions {
  if (options === undefined || options === defaultViewOptions
    || (options.maxCollectionLength === undefined && options.maxDepth === undefined)) {
    return defaultViewOptions;
  }
  const resolved = resolveBebopReaderOptions(options);
  if (resolved.copyArrays) return Object.freeze({ ...resolved, copyArrays: false });
  return resolved;
}
