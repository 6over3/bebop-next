import { BFloat16 } from "./bfloat16.js";
import { BebopRuntimeError } from "./error.js";
import { BebopMessageView } from "./message.js";
import {
  BebopReader,
  decodeUtf8,
  decodeUtf8Range,
  defaultViewReaderOptions,
  markResolvedReaderOptions,
  resolveBebopReaderOptions,
  validateUtf8,
  type BebopReaderOptions,
  type ResolvedBebopReaderOptions,
} from "./wire.js";
import {
  BebopUUID,
  normalizeUUIDKey,
  parseUUIDBytes,
  readUUIDDataView,
  type BebopUUID as BebopUUIDValue,
} from "./uuid.js";
import { BebopIndexReader, compareIndexBytes, fencedKey, viewIndexNone, type BebopIndexBlock } from "./view-index.js";

export type { BebopIndexBlock } from "./view-index.js";

/** @internal */
export type BebopScalarReader<Value> = (data: DataView, offset: number) => Value;

/** @internal */
export function readBoolAt(data: DataView, offset: number): boolean {
  return data.getUint8(offset) !== 0;
}
/** @internal */
export function readByteAt(data: DataView, offset: number): number {
  return data.getUint8(offset);
}
/** @internal */
export function readInt8At(data: DataView, offset: number): number {
  return data.getInt8(offset);
}
/** @internal */
export function readInt16At(data: DataView, offset: number): number {
  return data.getInt16(offset, true);
}
/** @internal */
export function readUint16At(data: DataView, offset: number): number {
  return data.getUint16(offset, true);
}
/** @internal */
export function readInt32At(data: DataView, offset: number): number {
  return data.getInt32(offset, true);
}
/** @internal */
export function readUint32At(data: DataView, offset: number): number {
  return data.getUint32(offset, true);
}
/** @internal */
export function readInt64At(data: DataView, offset: number): bigint {
  return data.getBigInt64(offset, true);
}
/** @internal */
export function readUint64At(data: DataView, offset: number): bigint {
  return data.getBigUint64(offset, true);
}
/** @internal */
export function readUint128At(data: DataView, offset: number): bigint {
  return (data.getBigUint64(offset + 8, true) << 64n) | data.getBigUint64(offset, true);
}
/** @internal */
export function readInt128At(data: DataView, offset: number): bigint {
  return BigInt.asIntN(128, (data.getBigUint64(offset + 8, true) << 64n) | data.getBigUint64(offset, true));
}
/** @internal */
export function readFloat16At(data: DataView, offset: number): number {
  if (typeof data.getFloat16 !== "function") {
    throw new BebopRuntimeError("DataView.getFloat16 is not available in this JavaScript runtime");
  }
  return data.getFloat16(offset, true);
}
/** @internal */
export function readFloat32At(data: DataView, offset: number): number {
  return data.getFloat32(offset, true);
}
/** @internal */
export function readFloat64At(data: DataView, offset: number): number {
  return data.getFloat64(offset, true);
}
/** @internal */
export function readBFloat16At(data: DataView, offset: number): BFloat16 {
  return BFloat16.fromBitPattern(data.getUint16(offset, true));
}
/** @internal */
export function readUUIDAt(data: DataView, offset: number): BebopUUIDValue {
  return readUUIDDataView(data, offset);
}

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
  readonly data?: DataView | undefined;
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
  readonly readScalar?: BebopScalarReader<Value>;
};

type MapIndexShape<Key, Value> = {
  readonly leafValues: boolean;
  readonly stringKeys: boolean;
  readonly uuidKeys?: boolean;
  readonly readKey?: BebopScalarReader<Key>;
  readonly valueSize?: number;
  readonly readValue?: BebopScalarReader<Value>;
  readonly fences?: MapFences<Value>;
};

const indexKeyEncoder = new TextEncoder();
const resolvedViewOptionsCache = new WeakSet<object>([defaultViewReaderOptions]);
let indexKeyScratch: Uint8Array | undefined;
let uuidKeyScratch: Uint8Array | undefined;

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
    parentView?: DataView,
  ) {
    super(encoded, resolveViewOptions(options), depth, parentView);
    this.encoded = encoded;
  }

  /** @internal */
  static indexed(encoded: Uint8Array, options: BebopViewOptions | undefined, id: bigint): BebopViewReader {
    if (options === undefined) return new BebopViewReader(encoded);
    if (options.index === undefined) {
      if (options.mapLookup === "hash") {
        const data = new DataView(encoded.buffer, encoded.byteOffset, encoded.byteLength);
        const lookups: PlainMapLookups = { tables: new Map(), data, preparing: true };
        return new BebopViewReader(encoded, options, 0, undefined, false, lookups, data);
      }
      return new BebopViewReader(encoded, options);
    }
    const index = new BebopIndexReader(
      encoded, options.index, id, options.indexValidation !== "trusted", options.mapLookup === "hash",
    );
    return new BebopViewReader(
      encoded, options, 0, { index, block: index.root, base: 0 }, false, undefined, index.payloadData,
    );
  }

  /** @internal */
  assertNoIndex(): void {
    if (this.cursor !== undefined && this.cursor.block !== viewIndexNone) {
      malformedIndex();
    }
  }

  /** @internal */
  recordIndex(fields: number): BebopIndexBlock | undefined {
    const block = this.indexBlock(fields + 1, 2);
    if (block !== undefined && this.cursor!.index.checked && block.word(fields, 1) !== viewIndexNone) {
      return malformedIndex();
    }
    return block;
  }

  /** @internal */
  structIndex(fields: number): BebopIndexBlock | undefined {
    const block = this.recordIndex(fields);
    if (block !== undefined) {
      const cursor = this.cursor!;
      if (block.word(0) !== cursor.base + this.position || block.word(fields) !== cursor.base + this.length) {
        return malformedIndex();
      }
    }
    return block;
  }

  /** @internal */
  messageParent(block: BebopIndexBlock | undefined): BebopViewReader | undefined {
    return block !== undefined || this.plainMapLookups !== undefined ? this : undefined;
  }

  /** @internal */
  checkEmptySlot(block: BebopIndexBlock, slot: number): void {
    if (block.word(slot) !== viewIndexNone || block.word(slot, 1) !== viewIndexNone) {
      malformedIndex();
    }
  }

  /** @internal */
  checkMessageEnd(message: BebopMessageView, block: BebopIndexBlock, slot: number): void {
    const index = this.cursor!.index;
    const expected = (message.encoded.byteOffset - index.payload.byteOffset) + message.payloadEnd;
    if (block.word(slot) !== expected || block.word(slot, 1) !== viewIndexNone) {
      malformedIndex();
    }
  }

  /** @internal */
  indexedField<Value>(
    block: BebopIndexBlock,
    field: number,
    decode: ViewDecoder<Value>,
    hasChildIndex = false,
  ): Value {
    const cursor = this.cursor!;
    const start = block.word(field);
    const end = block.word(field + 1);
    if (start !== cursor.base + this.position || end < start || end - start > this.remaining) {
      return malformedIndex();
    }
    const child = block.child(field, 1);
    if (hasChildIndex ? child === viewIndexNone : child !== viewIndexNone) {
      return malformedIndex();
    }
    return decodeRange(cursor.index, this.readView(end - start), start, child, {
      options: this.options, depth: this.nestingDepth, data: cursor.index.payloadData,
    }, decode);
  }

  /** @internal */
  indexedMessageField<Value>(
    message: BebopMessageView,
    block: BebopIndexBlock,
    tag: number,
    slot: number,
    decode: ViewDecoder<Value>,
    hasChildIndex = false,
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
    if (hasChildIndex ? child === viewIndexNone : child !== viewIndexNone) return malformedIndex();
    return decodeRange(index, field, start, child, {
      options: resolveViewOptions(message.readerOptions), depth: message.readerDepth, data: index.payloadData,
    }, decode);
  }

  /** @internal */
  indexedUnionValue<Value>(decode: ViewDecoder<Value>, hasChildIndex = false): Value {
    return this.indexedUnion === undefined
      ? decode(this)
      : this.indexedField(this.indexedUnion, 0, decode, hasChildIndex);
  }

  /** @internal */
  readUnknownUnionBranch(): Uint8Array {
    if (this.indexedUnion !== undefined && this.indexedUnion.child(0, 1) !== viewIndexNone) {
      return malformedIndex();
    }
    return this.readView(this.remaining);
  }

  private indexedUnion?: BebopIndexBlock | undefined;

  private indexBlock(count: number, kind?: number): BebopIndexBlock | undefined {
    const cursor = this.cursor;
    if (cursor === undefined) return undefined;
    if (cursor.block === viewIndexNone) return malformedIndex();
    return cursor.index.block(cursor.block, count, kind);
  }

  private readIndexedCollection(count: number, kind: number): IndexedCollection | undefined {
    const block = this.indexBlock(count + 1, kind);
    if (block === undefined) return undefined;
    const cursor = this.cursor!;
    if (cursor.index.checked) {
      if (kind === 2 && block.word(count, 1) !== viewIndexNone) return malformedIndex();
      if (kind === 3 && (block.word(count, 1) !== viewIndexNone || block.word(count, 2) !== viewIndexNone)) {
        return malformedIndex();
      }
    }
    const start = block.word(0);
    const end = block.word(count);
    if (start !== cursor.base + this.position || end < start || end - start > this.remaining) {
      return malformedIndex();
    }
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
      const index = this.cursor.index;
      if (index.checked) index.finishCheck();
      index.checked = false;
      index.preparingMaps = false;
    }
    if (this.plainMapLookups !== undefined) this.plainMapLookups.preparing = false;
  }

  /** @internal */
  get isCheckedIndex(): boolean {
    return this.cursor?.index.checked === true;
  }

  /** @internal */
  get isPreparingMaps(): boolean {
    return this.cursor !== undefined
      ? this.cursor.index.preparingMaps
      : this.plainMapLookups?.preparing === true;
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

  skipNestedView(codec: ViewSkipper): void {
    if (this.nestingDepth >= this.maxDepth) {
      throw new BebopRuntimeError("Bebop aggregate nesting exceeds configured limit");
    }
    this.nestingDepth++;
    try {
      codec.skip(this);
    } finally {
      this.nestingDepth--;
    }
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
      nested = new BebopViewReader(
        body, this.options, this.nestingDepth, undefined, false, this.plainMapLookups, this.sharedDataView,
      );
    } else {
      const base = cursor.base + start + 4;
      if (block.word(0) !== base + 1 || block.word(1) !== base + body.length) return malformedIndex();
      nested = new BebopViewReader(
        body, this.options, this.nestingDepth, { index: cursor.index, block: cursor.block, base },
        false, undefined, cursor.index.payloadData,
      );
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
    hasChildIndex = false,
    readScalar?: BebopScalarReader<Value>,
  ): BebopArrayView<Value> {
    const start = this.position;
    const count = this.readCollectionCount();
    const bodyStart = this.position;
    let portable: IndexedCollection | undefined;
    if (elementSize !== undefined) {
      this.assertNoIndex();
      this.skip(checkedByteCount(count, elementSize));
    } else {
      portable = this.readIndexedCollection(count, hasChildIndex ? 2 : 1);
      if (portable === undefined) {
        let visit: ViewDecoder<void> = skip;
        if (this.plainMapLookups?.preparing) visit = decode;
        for (let index = 0; index < count; index++) visit(this);
      }
    }
    const encoded = this.encoded.subarray(start, this.position);
    const body = portable === undefined ? this.encoded.subarray(bodyStart, this.position) : encoded;
    const view = new ArrayView(
      encoded,
      body,
      count,
      decode,
      { options: this.options, depth: this.nestingDepth, mapLookups: this.plainMapLookups, data: this.sharedDataView },
      elementSize,
      skip,
      undefined,
      portable,
      readScalar,
    );
    view.validateIndex();
    return view;
  }

  readFixedArrayView<Value>(
    count: number,
    decode: ViewDecoder<Value>,
    elementSize?: number,
    skip: (reader: BebopViewReader) => void = decode,
    hasChildIndex = false,
    readScalar?: BebopScalarReader<Value>,
  ): BebopArrayView<Value> {
    this.validateCollectionLength(count);
    const start = this.position;
    let portable: IndexedCollection | undefined;
    if (elementSize !== undefined) {
      this.assertNoIndex();
      this.skip(checkedByteCount(count, elementSize));
    } else {
      portable = this.readIndexedCollection(count, hasChildIndex ? 2 : 1);
      if (portable === undefined) {
        let visit: ViewDecoder<void> = skip;
        if (this.plainMapLookups?.preparing) visit = decode;
        for (let index = 0; index < count; index++) visit(this);
      }
    }
    const encoded = this.encoded.subarray(start, this.position);
    const view = new ArrayView(
      encoded,
      encoded,
      count,
      decode,
      { options: this.options, depth: this.nestingDepth, mapLookups: this.plainMapLookups, data: this.sharedDataView },
      elementSize,
      skip,
      undefined,
      portable,
      readScalar,
    );
    view.validateIndex();
    return view;
  }

  readMapView<Key, Value>(
    decodeKey: ViewDecoder<Key>,
    decodeValue: ViewDecoder<Value>,
    skipKey: (reader: BebopViewReader) => void = decodeKey,
    skipValue: (reader: BebopViewReader) => void = decodeValue,
    shape?: MapIndexShape<Key, Value>,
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
        const collectionStart = cursor.base + this.position;
        this.skip(checkedByteCount(count, fences.stride));
        portable = { index: cursor.index, block, start: collectionStart, end: cursor.base + this.position };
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
    const body = portable === undefined ? this.encoded.subarray(bodyStart, this.position) : encoded;
    const view = new MapView(
      encoded,
      body,
      count,
      decodeKey,
      decodeValue,
      { options: this.options, depth: this.nestingDepth, mapLookups: plain, data: this.sharedDataView },
      skipKey,
      skipValue,
      portable,
      fences,
      shape?.stringKeys,
      shape?.uuidKeys,
      shape?.readKey,
      shape?.valueSize,
      shape?.readValue ?? fences?.readScalar,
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
  private readonly bodyData: DataView | undefined;
  private readonly bodyDataOffset: number;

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
    private readonly readScalar?: BebopScalarReader<Value>,
  ) {
    if (elementSize !== undefined && readScalar !== undefined) {
      const parentData = context.data;
      if (
        parentData !== undefined
        && parentData.buffer === body.buffer
        && body.byteOffset >= parentData.byteOffset
        && body.byteOffset + body.byteLength <= parentData.byteOffset + parentData.byteLength
      ) {
        this.bodyData = parentData;
        this.bodyDataOffset = body.byteOffset - parentData.byteOffset;
      } else {
        this.bodyData = new DataView(body.buffer, body.byteOffset, body.byteLength);
        this.bodyDataOffset = 0;
      }
    } else {
      this.bodyData = undefined;
      this.bodyDataOffset = 0;
    }
  }

  validateIndex(): void {
    const portable = this.portable;
    if (portable === undefined) return;
    const { block, index } = portable;
    if (index.checked) {
      if (block.kind === 1) {
        const reader = new BebopViewReader(
          index.payload.subarray(portable.start, portable.end),
          this.context.options, this.context.depth, undefined, false, undefined, index.payloadData,
        );
        for (let row = 0; row < this.length; row++) {
          const rowStart = block.word(row);
          const rowEnd = block.word(row + 1);
          if (rowStart !== portable.start + reader.position || rowEnd < rowStart || rowEnd > portable.end) {
            malformedIndex();
          }
          this.decode(reader);
          if (portable.start + reader.position !== rowEnd) malformedIndex();
        }
        reader.finish();
      } else {
        for (let row = 0; row < this.length; row++) {
          const child = block.child(row, 1);
          if (child === viewIndexNone) malformedIndex();
          decodeCollectionRange(portable, block.word(row), block.word(row + 1), child, this.context, this.decode);
        }
      }
    } else if (index.preparingMaps && block.kind === 2) {
      for (let row = 0; row < this.length; row++) {
        const child = block.child(row, 1);
        if (child === viewIndexNone) malformedIndex();
        decodeCollectionRange(portable, block.word(row), block.word(row + 1), child, this.context, this.decode);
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
      this.elementSize, this.skip, offsets.subarray(0, this.length + 1), undefined, this.readScalar,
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
      if (block.kind === 2 && child === viewIndexNone) return malformedIndex();
      return decodeCollectionRange(portable, block.word(index), block.word(index + 1), child, this.context, this.decode);
    }
    if (this.offsets !== undefined) {
      return this.decode(collectionReader(
        this.body.subarray(this.offsets[index]!, this.offsets[index + 1]!),
        this.context,
      ));
    }
    if (this.elementSize !== undefined) {
      if (this.readScalar !== undefined) {
        return this.readScalar(this.bodyData!, this.bodyDataOffset + index * this.elementSize);
      }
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
    if (this.elementSize !== undefined && this.readScalar !== undefined) {
      const data = this.bodyData!;
      const step = this.elementSize;
      let offset = this.bodyDataOffset;
      for (let index = 0; index < this.length; index++, offset += step) {
        yield this.readScalar(data, offset);
      }
      return;
    }
    const portable = this.portable;
    if (portable !== undefined) {
      if (portable.block.kind === 1) {
        const { index } = portable;
        const reader = new BebopViewReader(
          index.payload.subarray(portable.start, portable.end),
          this.context.options, this.context.depth, undefined, !index.checked, undefined, index.payloadData,
        );
        for (let i = 0; i < this.length; i++) yield this.decode(reader);
        return;
      }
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
  private readonly bodyData: DataView | undefined;
  private readonly bodyDataOffset: number;

  constructor(
    readonly encoded: Uint8Array,
    private readonly body: Uint8Array,
    readonly size: number,
    private readonly decodeKey: ViewDecoder<Key>,
    private readonly decodeValue: ViewDecoder<Value>,
    private readonly context: BebopViewContext,
    private readonly skipKey: (reader: BebopViewReader) => void = decodeKey,
    private readonly skipValue: (reader: BebopViewReader) => void = decodeValue,
    private readonly portable?: IndexedCollection,
    private readonly fences?: MapFences<Value>,
    private readonly stringKeys = false,
    private readonly uuidKeys = false,
    private readonly readKey?: BebopScalarReader<Key>,
    private readonly valueSize?: number,
    private readonly readValue?: BebopScalarReader<Value>,
    plainLookup?: ReadonlyMap<unknown, number>,
  ) {
    this.lookup = plainLookup;
    if (portable !== undefined && !portable.index.checked && !portable.index.preparingMaps) {
      this.lookup = portable.index.mapLookups?.get(portable.start);
    }
    const parentData = context.mapLookups?.data ?? context.data;
    if (
      portable === undefined
      && readValue !== undefined
      && parentData !== undefined
      && parentData.buffer === body.buffer
      && body.byteOffset >= parentData.byteOffset
      && body.byteOffset + body.byteLength <= parentData.byteOffset + parentData.byteLength
    ) {
      this.bodyData = parentData;
      this.bodyDataOffset = body.byteOffset - parentData.byteOffset;
    } else {
      this.bodyData = undefined;
      this.bodyDataOffset = 0;
    }
  }

  validateIndex(): void {
    const portable = this.portable;
    if (portable === undefined) return;
    const { checked, preparingMaps, mapLookups, payload, payloadData } = portable.index;
    if (!checked && !preparingMaps) return;
    const lookup = preparingMaps && this.size !== 0 ? new Map<unknown, number>() : undefined;
    if (this.fences !== undefined && this.readValue !== undefined) {
      const { stride, signed } = this.fences;
      const sign = signed ? 0x8000_0000 : 0;
      let previous = -1;
      for (let row = 0; row < this.size; row++) {
        const raw = payloadData.getUint32(portable.start + row * stride, true);
        const order = (raw ^ sign) >>> 0;
        if (checked && (order <= previous || ((row & 7) === 0 && portable.block.word(row >>> 3) !== order))) {
          malformedIndex();
        }
        if (lookup !== undefined) {
          lookup.set(signed ? (raw | 0) : raw, row);
        }
        previous = order;
      }
    } else if (portable.block.kind === 1) {
      const { block } = portable;
      if (!checked) {
        if (this.stringKeys) {
          for (let row = 0; row < this.size; row++) {
            const offset = block.data.getUint32(block.start + row * 4, true);
            const length = payloadData.getUint32(offset, true);
            lookup!.set(decodeUtf8Range(payload, offset + 4, offset + 4 + length), row);
          }
        } else if (this.readKey !== undefined) {
          for (let row = 0; row < this.size; row++) {
            const offset = block.data.getUint32(block.start + row * 4, true);
            lookup!.set(this.readKey(payloadData, offset), row);
          }
        } else {
          for (let row = 0; row < this.size; row++) {
            lookup!.set(mapLookupKey(this.portableKey(row, portable)), row);
          }
        }
      } else {
        const reader = new BebopViewReader(
          payload.subarray(portable.start, portable.end),
          this.context.options, this.context.depth, undefined, false, undefined, payloadData,
        );
        let previous: Key | undefined;
        for (let row = 0; row < this.size; row++) {
          const rowStart = block.word(row);
          const rowEnd = block.word(row + 1);
          if (rowStart !== portable.start + reader.position || rowEnd < rowStart || rowEnd > portable.end) {
            malformedIndex();
          }
          const key = this.decodeKey(reader);
          if (row !== 0 && compareViewKey(previous, key) >= 0) malformedIndex();
          if (this.readValue !== undefined && this.valueSize !== undefined) {
            if (portable.start + reader.position + this.valueSize !== rowEnd) malformedIndex();
            reader.skip(this.valueSize);
          } else {
            this.decodeValue(reader);
            if (portable.start + reader.position !== rowEnd) malformedIndex();
          }
          previous = key;
          if (lookup !== undefined) lookup.set(mapLookupKey(key), row);
        }
        reader.finish();
      }
    } else {
      let previous: Key | undefined;
      for (let row = 0; row < this.size; row++) {
        let key: Key;
        if (!checked && portable.block.kind === 3 && this.stringKeys) {
          const offset = portable.block.data.getUint32(portable.block.start + row * 12, true);
          const length = payloadData.getUint32(offset, true);
          lookup!.set(decodeUtf8Range(payload, offset + 4, offset + 4 + length), row);
          this.portableValue(row, portable);
          continue;
        }
        key = this.portableKey(row, portable);
        if (checked || portable.block.kind === 3) {
          this.portableValue(row, portable);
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
      return row < 0 ? undefined : this.portableValue(row, this.portable);
    }
    if (this.lookup !== undefined) {
      const offset = this.lookupEntry(this.lookup, query);
      return offset === undefined ? undefined : this.plainValue(offset);
    }
    const target = this.normalizeLinearQuery(query);
    const reader = collectionReader(this.body, this.context);
    for (let index = 0; index < this.size; index++) {
      if (viewKeysEqual(this.decodeKey(reader), target)) {
        return this.decodeValue(reader);
      }
      this.skipValue(reader);
    }
    return undefined;
  }

  has(key: Key | (Key extends BebopStringView ? string : never)): boolean {
    const query = this.queryKey(key);
    if (this.portable !== undefined) return this.findRow(query) >= 0;
    if (this.lookup !== undefined) return this.lookupEntry(this.lookup, query) !== undefined;
    const target = this.normalizeLinearQuery(query);
    const reader = collectionReader(this.body, this.context);
    for (let index = 0; index < this.size; index++) {
      if (viewKeysEqual(this.decodeKey(reader), target)) {
        return true;
      }
      this.skipValue(reader);
    }
    return false;
  }

  *[Symbol.iterator](): Iterator<readonly [Key, Value]> {
    const portable = this.portable;
    if (portable !== undefined) {
      if (portable.block.kind === 1 || this.fences !== undefined) {
        const { index } = portable;
        const reader = new BebopViewReader(
          index.payload.subarray(portable.start, portable.end),
          this.context.options, this.context.depth, undefined, !index.checked, undefined, index.payloadData,
        );
        for (let row = 0; row < this.size; row++) {
          yield [this.decodeKey(reader), this.decodeValue(reader)] as const;
        }
        return;
      }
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

  private lookupEntry(lookup: ReadonlyMap<unknown, number>, key: unknown): number | undefined {
    const normalized = mapLookupKey(key);
    const entry = lookup.get(normalized);
    if (entry !== undefined) return entry;
    if (typeof normalized === "string" && !this.uuidKeys && !normalized.isWellFormed()) {
      return lookup.get(normalized.toWellFormed());
    }
    return undefined;
  }

  private normalizeLinearQuery(key: unknown): unknown {
    if (typeof key === "string" && !this.uuidKeys && !key.isWellFormed()) {
      return key.toWellFormed();
    }
    return key;
  }

  private plainValue(offset: number): Value {
    if (this.bodyData !== undefined && this.readValue !== undefined) {
      return this.readValue(this.bodyData, this.bodyDataOffset + offset);
    }
    return this.decodeValue(collectionReader(this.body.subarray(offset), this.context));
  }

  private findRow(key: unknown): number {
    const lookup = this.lookup;
    if (lookup !== undefined) {
      return this.lookupEntry(lookup, key) ?? -1;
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
    if (this.uuidKeys) return this.findUUIDKey(key, portable);
    if (this.readKey !== undefined) return this.findScalarKey(key, portable, this.readKey);
    let low = 0;
    let high = this.size;
    let bytes: Uint8Array | undefined;
    while (low < high) {
      const mid = low + ((high - low) >>> 1);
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
      if (this.readKey !== undefined) {
        return this.readKey(portable.index.payloadData, offset);
      }
      return decodeCollectionRange(portable, offset, offset + 4, viewIndexNone, this.context, this.decodeKey);
    }
    const { block } = portable;
    if (block.kind === 1) {
      if (this.readKey !== undefined) {
        const start = block.word(row);
        if (start < portable.start || start > portable.end) return malformedIndex();
        return this.readKey(portable.index.payloadData, start);
      }
      const reader = this.portableLeafReader(row, portable);
      return this.decodeKey(reader);
    }
    const start = block.word(row);
    const end = block.word(row, 1);
    if (!portable.index.checked && this.readKey !== undefined) {
      if (start < portable.start || end < start || end > portable.end) return malformedIndex();
      return this.readKey(portable.index.payloadData, start);
    }
    return decodeCollectionRange(portable, start, end, viewIndexNone, this.context, this.decodeKey);
  }

  private portableValue(row: number, portable: IndexedCollection): Value {
    if (this.fences !== undefined) {
      const offset = portable.start + row * this.fences.stride;
      if (this.readValue !== undefined) {
        return this.readValue(portable.index.payloadData, offset + 4);
      }
      return decodeCollectionRange(portable, offset + 4, offset + this.fences.stride, viewIndexNone, this.context, this.decodeValue);
    }
    const { block } = portable;
    if (block.kind === 1) {
      if (this.readValue !== undefined && this.valueSize !== undefined) {
        const start = block.word(row);
        const end = block.word(row + 1);
        const valueOffset = end - this.valueSize;
        if (start < portable.start || valueOffset < start || end > portable.end) return malformedIndex();
        return this.readValue(portable.index.payloadData, valueOffset);
      }
      const reader = this.portableLeafReader(row, portable);
      if (this.stringKeys) reader.skipString();
      else this.skipKey(reader);
      const value = this.decodeValue(reader);
      reader.finish();
      return value;
    }
    const child = block.child(row, 2);
    if (child === viewIndexNone) return malformedIndex();
    return decodeCollectionRange(portable, block.word(row, 1), block.word(row + 1), child, this.context, this.decodeValue);
  }

  private portableLeafReader(row: number, portable: IndexedCollection): BebopViewReader {
    const start = portable.block.word(row);
    const end = portable.block.word(row + 1);
    if (start < portable.start || start > end || end > portable.end) return malformedIndex();
    return new BebopViewReader(
      portable.index.payload.subarray(start, end),
      this.context.options, this.context.depth, undefined, !portable.index.checked, undefined,
      portable.index.payloadData,
    );
  }

  private findUUIDKey(key: unknown, portable: IndexedCollection): number {
    if (typeof key !== "string" || this.size === 0) return -1;
    const target = (uuidKeyScratch ??= new Uint8Array(16));
    if (!parseUUIDBytes(key, target)) return -1;
    const { block, index } = portable;
    const { payload } = index;
    const width = block.kind === 1 ? 4 : 12;
    let low = 0;
    let high = this.size;
    while (low < high) {
      const row = low + ((high - low) >>> 1);
      const start = block.data.getUint32(block.start + row * width, true);
      let order = 0;
      for (let i = 0; i < 16; i++) {
        order = payload[start + i]! - target[i]!;
        if (order !== 0) break;
      }
      if (order === 0) return row;
      if (order < 0) low = row + 1;
      else high = row;
    }
    return -1;
  }

  private findScalarKey(key: unknown, portable: IndexedCollection, readKey: BebopScalarReader<Key>): number {
    if (this.size === 0 || (typeof key === "number" && Number.isNaN(key))) return -1;
    const { block, index } = portable;
    const { payloadData } = index;
    const width = block.kind === 1 ? 4 : 12;
    let low = 0;
    let high = this.size;
    while (low < high) {
      const row = low + ((high - low) >>> 1);
      const start = block.data.getUint32(block.start + row * width, true);
      const current = readKey(payloadData, start);
      if (current === key) return row;
      if (typeof current !== typeof key) return -1;
      if ((current as number | bigint | boolean) < (key as number | bigint | boolean)) {
        low = row + 1;
      } else {
        high = row;
      }
    }
    return -1;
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
  const reader = new BebopViewReader(
    bytes, context.options, context.depth, cursor, !index.checked, undefined, index.payloadData,
  );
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
  return new BebopViewReader(encoded, context.options, context.depth, undefined, false, context.mapLookups, context.data);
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
  viewIndex?: BebopIndexBlock,
  slot?: number,
  hasChildIndex?: boolean,
): Value | undefined {
  if (viewIndex !== undefined) {
    return parent!.indexedMessageField(message, viewIndex, tag, slot!, decode, hasChildIndex === true);
  }
  const field = message.field(tag);
  if (field === undefined) return undefined;
  const reader = new BebopViewReader(
    field, message.readerOptions, message.readerDepth, undefined, false, parent?.plainMapLookups, message.sharedDataView,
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
  if (options === undefined || options === defaultViewReaderOptions) return defaultViewReaderOptions;
  if (resolvedViewOptionsCache.has(options)) return options as ResolvedBebopReaderOptions;
  if (options.maxCollectionLength === undefined && options.maxDepth === undefined) {
    return defaultViewReaderOptions;
  }
  const resolved = resolveBebopReaderOptions(options);
  if (resolved.copyArrays) {
    const viewResolved = markResolvedReaderOptions(Object.freeze({ ...resolved, copyArrays: false }));
    resolvedViewOptionsCache.add(viewResolved);
    return viewResolved;
  }
  resolvedViewOptionsCache.add(resolved);
  return resolved;
}
