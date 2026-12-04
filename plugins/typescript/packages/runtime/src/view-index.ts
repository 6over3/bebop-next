import { BebopRuntimeError } from "./error.js";
import { normalizeUUIDKey, requireUniqueUUIDKeys } from "./uuid.js";
import type { BebopWriter } from "./wire.js";

/** @internal */
export const viewIndexNone = 0xffff_ffff;

const headerSize = 28;
const blockHeaderSize = 9;
const surrogate = /[\uD800-\uDFFF]/;
let sortKeyEncoder: TextEncoder | undefined;

/** @internal */
export type BebopIndexBlock = {
  readonly kind: number;
  readonly count: number;
  readonly data: DataView;
  readonly start: number;
  word(entry: number, member?: number): number;
  child(entry: number, member: number): number;
};

/** @internal */
export class BebopIndexReader {
  private readonly view: DataView;
  readonly payloadData: DataView;
  readonly root: number;
  readonly mapLookups: Map<number, ReadonlyMap<unknown, number>> | undefined;
  preparingMaps: boolean;

  constructor(
    readonly payload: Uint8Array, index: Uint8Array, schemaId: bigint,
    public checked: boolean, hashMaps = false,
  ) {
    if (index.length < headerSize || index.length > viewIndexNone) malformed();
    this.view = new DataView(index.buffer, index.byteOffset, index.byteLength);
    this.payloadData = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
    const schema = this.view.getBigUint64(0, true) | (this.view.getBigUint64(8, true) << 64n);
    const count = this.view.getUint32(24, true);
    this.root = this.view.getUint32(20, true);
    if (schema !== schemaId || this.view.getUint32(16, true) !== payload.length ||
        count > Math.floor((index.length - headerSize) / blockHeaderSize)) malformed();
    if (this.root === viewIndexNone) {
      if (count !== 0 || index.length !== headerSize) malformed();
    } else {
      if (count === 0 || this.root !== headerSize) malformed();
      this.block(this.root);
    }
    if (hashMaps) {
      this.mapLookups = new Map();
    }
    this.preparingMaps = hashMaps;
  }

  block(offset: number, count?: number, kind?: number): BebopIndexBlock {
    const view = this.view;
    if (offset < headerSize || offset > view.byteLength - blockHeaderSize) malformed();
    const size = view.getUint32(offset, true);
    const tag = view.getUint8(offset + 4);
    const entries = view.getUint32(offset + 5, true);
    if (size < 5 || size > view.byteLength - offset - 4 ||
        (kind !== undefined && kind !== tag) || (count !== undefined && count !== entries)) malformed();
    const start = offset + blockHeaderSize;
    let width = 4;
    if (tag === 2) width = 8;
    else if (tag === 3) width = 12;
    else if (tag !== 1 && tag !== 4) malformed();
    const tableEnd = start + entries * width;
    const end = offset + 4 + size;
    if (tableEnd !== end) malformed();
    const position = (entry: number, member: number): number => {
      if (entry < 0 || entry >= entries || member < 0 || member >= width / 4) malformed();
      return start + entry * width + member * 4;
    };
    return {
      kind: tag,
      count: entries,
      data: view,
      start,
      word(entry, member = 0) {
        return view.getUint32(position(entry, member), true);
      },
      child(entry, member) {
        const word = position(entry, member);
        const delta = view.getUint32(word, true);
        if (delta === viewIndexNone) return delta;
        const child = word + delta;
        if (delta === 0 || child > view.byteLength - blockHeaderSize) malformed();
        return child;
      },
    };
  }
}

function malformed(): never {
  throw new BebopRuntimeError("malformed Bebop view index");
}

/** @internal */
export class BebopIndexWriter {
  private readonly payloadStart: number;
  private readonly indexStart: number;
  private blockCount = 0;

  constructor(
    readonly payload: BebopWriter,
    private readonly index: BebopWriter,
    schemaId: bigint,
  ) {
    this.payloadStart = payload.length;
    this.indexStart = index.length;
    index.writeUint128(schemaId);
    index.writeUint32(0);
    index.writeUint32(viewIndexNone);
    index.writeUint32(0);
  }

  position(): number {
    const position = this.payload.length - this.payloadStart;
    if (position >= viewIndexNone) throw new BebopRuntimeError("indexed payload exceeds uint32 length");
    return position;
  }

  records(count: number): number {
    return this.block(2, count, 8);
  }

  recordOffset(block: number, entry: number, offset: number, child: number): void {
    const word = this.indexStart + block + blockHeaderSize + entry * 8;
    this.index.patchIndexWord(word, offset);
    this.link(word + 4, child);
  }

  array<T>(
    values: ArrayLike<T>,
    dynamic: boolean,
    hasChildren: boolean,
    write: (value: T) => number,
  ): number {
    if (dynamic) this.payload.writeUint32(values.length);
    let block: number;
    if (hasChildren) {
      block = this.records(values.length + 1);
      for (let i = 0; i < values.length; i++) {
        const offset = this.position();
        const child = write(values[i]!);
        this.recordOffset(block, i, offset, child);
      }
      this.recordOffset(block, values.length, this.position(), viewIndexNone);
    } else {
      block = this.block(1, values.length + 1, 4);
      const entries = this.indexStart + block + blockHeaderSize;
      for (let i = 0; i < values.length; i++) {
        this.index.patchIndexWord(entries + i * 4, this.position());
        write(values[i]!);
      }
      this.index.patchIndexWord(entries + values.length * 4, this.position());
    }
    return block;
  }

  map<K extends string | number | bigint | boolean, V>(
    values: ReadonlyMap<K, V>,
    keyOrder: "scalar" | "string" | "uuid",
    writeKey: (key: K) => void,
    writeValue: (value: V) => number,
    leafValues: boolean,
    signedFence?: boolean,
  ): number {
    if (keyOrder === "uuid") requireUniqueUUIDKeys(values);
    this.payload.writeUint32(values.size);
    if (signedFence !== undefined) {
      const block = this.block(4, Math.ceil(values.size / 8), 4);
      const start = this.indexStart + block + blockHeaderSize;
      let row = 0;
      for (const [key, value] of sortedMapEntries(values, keyOrder)) {
        if ((row & 7) === 0) {
          this.index.patchIndexWord(start + (row >>> 3) * 4, fencedKey(Number(key), signedFence));
        }
        writeKey(key);
        writeValue(value);
        row++;
      }
      return block;
    }
    const width = leafValues ? 4 : 12;
    const block = this.block(leafValues ? 1 : 3, values.size + 1, width);
    const start = this.indexStart + block + blockHeaderSize;
    const entries = sortedMapEntries(values, keyOrder);
    let position = start;
    for (const [key, value] of entries) {
      this.index.patchIndexWord(position, this.position());
      writeKey(key);
      if (leafValues) {
        writeValue(value);
      } else {
        this.index.patchIndexWord(position + 4, this.position());
        this.link(position + 8, writeValue(value));
      }
      position += width;
    }
    this.index.patchIndexWord(position, this.position());
    return block;
  }

  finish(root: number): void {
    this.index.patchIndexWord(this.indexStart + 16, this.position());
    this.index.patchIndexWord(this.indexStart + 20, root);
    this.index.patchIndexWord(this.indexStart + 24, this.blockCount);
  }

  private link(position: number, child: number): void {
    let delta = child;
    if (child !== viewIndexNone) {
      delta -= position - this.indexStart;
    }
    this.index.patchIndexWord(position, delta);
  }

  private block(kind: number, count: number, width: number): number {
    const relative = this.index.length - this.indexStart;
    const size = blockHeaderSize + count * width;
    if (relative < headerSize || relative + size > viewIndexNone) {
      throw new BebopRuntimeError("view index exceeds uint32 length");
    }
    this.index.writeIndexBlock(kind, count, width);
    this.blockCount++;
    return relative;
  }
}

export function fencedKey(value: number, signed: boolean): number {
  if (signed) return (value ^ 0x8000_0000) >>> 0;
  return value;
}

function compare<T extends string | number | bigint | boolean>(a: T, b: T): number {
  if (a < b) return -1;
  if (a > b) return 1;
  return 0;
}

function compareEntryKeys<K extends string | number | bigint | boolean>(
  left: readonly [K, unknown],
  right: readonly [K, unknown],
): number {
  return compare(left[0], right[0]);
}

/** @internal */
export function compareIndexBytes(a: Uint8Array, b: Uint8Array): number {
  const count = Math.min(a.length, b.length);
  for (let i = 0; i < count; i++) {
    if (a[i] !== b[i]) return a[i]! - b[i]!;
  }
  return a.length - b.length;
}

function sortedMapEntries<K extends string | number | bigint | boolean, V>(
  values: ReadonlyMap<K, V>,
  sort: "scalar" | "string" | "uuid",
): [K, V][] {
  const entries = Array.from(values);
  if (entries.length < 2) return entries;
  switch (sort) {
    case "scalar":
      return entries.sort(compareEntryKeys);
    case "uuid":
      return entries.sort(([left], [right]) =>
        compare(normalizeUUIDKey(String(left)), normalizeUUIDKey(String(right))),
      );
    case "string": {
      // For strings without surrogate code units, UTF-16 and UTF-8 sort alike.
      if (entries.every(([key]) => !surrogate.test(String(key)))) {
        return entries.sort(compareEntryKeys);
      }
      const encoder = sortKeyEncoder ??= new TextEncoder();
      const keys = entries.map(([key]) => encoder.encode(String(key)));
      const order = entries.map((_entry, i) => i).sort((a, b) => compareIndexBytes(keys[a]!, keys[b]!));
      for (let i = 1; i < order.length; i++) {
        if (compareIndexBytes(keys[order[i - 1]!]!, keys[order[i]!]!) === 0) {
          throw new BebopRuntimeError("map contains duplicate encoded string keys");
        }
      }
      return order.map((i) => entries[i]!);
    }
  }
}
