import { BebopRuntimeError } from "./error.js";

/** Maximum size of a complete encoded value. */
export const maxWireSize = 0xffff_ffff;

/** Slices a contiguous payload using a fixed stride or uint32 end offsets. */
export class BebopColumn {
  private dataView: DataView | undefined;

  constructor(
    readonly count: number,
    readonly payload: Uint8Array,
    private readonly stride: number | undefined,
    private readonly offsets?: DataView,
  ) {}

  get view(): DataView {
    return (this.dataView ??= new DataView(
      this.payload.buffer, this.payload.byteOffset, this.payload.byteLength,
    ));
  }

  at(index: number): Uint8Array {
    const start = this.startAt(index);
    return this.payload.subarray(start, this.endAt(index, start));
  }

  startAt(index: number): number {
    if (!Number.isInteger(index) || index < 0 || index >= this.count) {
      throw new BebopRuntimeError("slot index is out of bounds");
    }
    return this.boundaryAt(index);
  }

  /** Returns a boundary in a validated column. The index may equal the count. */
  boundaryAt(index: number): number {
    if (this.stride !== undefined) {
      return index * this.stride;
    }
    if (index === 0) {
      return 0;
    }
    if (index === this.count) {
      return this.payload.length;
    }
    return this.offsets!.getUint32((index - 1) * 4, true);
  }

  boundaryReader(): (index: number) => number {
    const stride = this.stride;
    if (stride !== undefined) {
      return (index) => index * stride;
    }
    const count = this.count;
    const length = this.payload.length;
    const offsets = this.offsets!;
    return (index) => {
      if (index === 0) {
        return 0;
      }
      if (index === count) {
        return length;
      }
      return offsets.getUint32((index - 1) * 4, true);
    };
  }

  endAt(index: number, start: number): number {
    const end = this.boundaryAt(index + 1);
    if (start > end || end > this.payload.length) {
      throw new BebopRuntimeError("invalid slot boundary");
    }
    return end;
  }

  /** Locates a struct field within its segment. Negative offsets are relative to its end. */
  field(rank: number, offset: number, size: number | undefined, suffix = 0): Uint8Array {
    const segment = this.at(rank);
    const start = offset < 0 ? segment.length + offset : offset;
    const end = size === undefined ? segment.length - suffix : start + size;
    if (start < 0 || start > end || end > segment.length) {
      throw new BebopRuntimeError("struct field exceeds its slot");
    }
    return segment.subarray(start, end);
  }

  validate(): void {
    if (this.offsets === undefined) {
      return;
    }
    let start = 0;
    for (let i = 0; i < this.count - 1; i++) {
      const end = this.offsets.getUint32(i * 4, true);
      if (end < start || end > this.payload.length) {
        throw new BebopRuntimeError("invalid slot boundary");
      }
      start = end;
    }
  }
}

/** Reserved wire fields for a boundary table under construction. */
export type BebopBoundaryWriter = {
  readonly lengthPosition: number;
  readonly payloadPosition: number;
  readonly count: number;
};

export type BebopWireKey = string | number | bigint | boolean;
export type BebopKeyOrder = "scalar" | "string" | "uuid";
type OrderedKey = BebopWireKey | Uint8Array;

const keyEncoder = new TextEncoder();

export function orderKey(key: BebopWireKey, kind: BebopKeyOrder): OrderedKey {
  if (kind === "scalar" || typeof key !== "string") {
    return key;
  }
  if (kind === "uuid") {
    if (!/^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i.test(key)) {
      throw new BebopRuntimeError("UUID must use canonical 36-character form");
    }
    return key.toLowerCase();
  }
  return keyEncoder.encode(key);
}

export function compareKeys(left: OrderedKey, right: OrderedKey): number {
  if (left instanceof Uint8Array && right instanceof Uint8Array) {
    return compareKeyBytes(left, 0, left.length, right);
  }
  if (left instanceof Uint8Array || right instanceof Uint8Array) {
    throw new BebopRuntimeError("map key type mismatch");
  }
  return Number(left > right) - Number(left < right);
}

export function compareKeyBytes(
  left: Uint8Array, start: number, end: number, right: Uint8Array,
  rightStart = 0, rightEnd = right.length,
): number {
  const rightLength = rightEnd - rightStart;
  const length = Math.min(end - start, rightLength);
  for (let i = 0; i < length; i++) {
    const difference = left[start + i]! - right[rightStart + i]!;
    if (difference !== 0) {
      return difference;
    }
  }
  return end - start - rightLength;
}
