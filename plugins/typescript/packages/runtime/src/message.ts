import { BebopColumn, maxWireSize } from "./boundary.js";
import { BebopRuntimeError } from "./error.js";
import { BebopReader, type BebopReaderOptions } from "./wire.js";

const messageHeaderSize = 6;
const blockSize = 5;

export function popcount32(value: number): number {
  value -= (value >>> 1) & 0x5555_5555;
  value = (value & 0x3333_3333) + ((value >>> 2) & 0x3333_3333);
  return (((value + (value >>> 4)) & 0x0f0f_0f0f) * 0x0101_0101) >>> 24;
}

/** Returns the size of a framed message at the given buffer position. */
export function messageWireSize(view: DataView, start: number): number {
  if (start > view.byteLength - messageHeaderSize) {
    throw new BebopRuntimeError("truncated message header");
  }
  const count = view.getUint8(start + 4);
  const blocks = view.getUint8(start + 5);
  return messageEncodedSize(view.getUint32(start, true), count, blocks);
}

export function messageEncodedSize(
  payloadSize: number,
  fieldCount: number,
  blockMask: number,
): number {
  const size = messageHeaderSize + blockSize * popcount32(blockMask)
    + 4 * Math.max(fieldCount - 1, 0) + payloadSize;
  if (size > maxWireSize) {
    throw new BebopRuntimeError("message exceeds uint32 size");
  }
  return size;
}

/** A validated view over one indexed message. */
export class BebopMessageView {
  private readonly bytes: DataView;
  private readonly fields: BebopColumn;
  private readonly blockMask: number;

  constructor(
    readonly encoded: Uint8Array,
    readonly readerOptions: BebopReaderOptions = {},
    readonly readerDepth = 0,
    validate = true,
  ) {
    const bytes = new DataView(encoded.buffer, encoded.byteOffset, encoded.byteLength);
    if (messageWireSize(bytes, 0) !== encoded.length) {
      throw new BebopRuntimeError("invalid message size");
    }
    this.bytes = bytes;
    const count = bytes.getUint8(4);
    this.blockMask = bytes.getUint8(5);
    const endOfBlocks = messageHeaderSize + blockSize * popcount32(this.blockMask);
    const boundaries = 4 * Math.max(count - 1, 0);
    this.fields = new BebopColumn(
      count,
      encoded.subarray(endOfBlocks + boundaries),
      undefined,
      new DataView(encoded.buffer, encoded.byteOffset + endOfBlocks, boundaries),
    );

    if (validate) {
      let rank = 0;
      for (let i = messageHeaderSize; i < endOfBlocks; i += blockSize) {
        const tags = bytes.getUint32(i + 1, true);
        const finalBlock = i + blockSize === endOfBlocks && (this.blockMask & 0x80) !== 0;
        if (bytes.getUint8(i) !== rank || tags === 0 || (finalBlock && (tags >>> 31) !== 0)) {
          throw new BebopRuntimeError("invalid message tag block");
        }
        rank += popcount32(tags);
      }
      if (rank !== count || (count === 0 && this.fields.payload.length !== 0)) {
        throw new BebopRuntimeError("invalid message field count");
      }
      this.fields.validate();
    }
  }

  field(tag: number): Uint8Array | undefined {
    if (!Number.isInteger(tag) || tag < 1 || tag > 255) {
      return undefined;
    }
    const bit = 1 << ((tag - 1) >>> 5);
    if ((this.blockMask & bit) === 0) {
      return undefined;
    }
    const block = messageHeaderSize + blockSize * popcount32(this.blockMask & (bit - 1));
    const tags = this.bytes.getUint32(block + 1, true);
    const tagBit = 1 << ((tag - 1) & 31);
    if ((tags & tagBit) === 0) {
      return undefined;
    }
    return this.fields.at(this.bytes.getUint8(block) + popcount32(tags & (tagBit - 1)));
  }

  read<Value>(tag: number, decode: (reader: BebopReader) => Value): Value | undefined {
    const bytes = this.field(tag);
    if (bytes === undefined) {
      return undefined;
    }
    const reader = new BebopReader(bytes, this.readerOptions, this.readerDepth);
    const value = decode(reader);
    if (reader.index !== reader.length) {
      throw new BebopRuntimeError(`field ${tag} contains trailing data`);
    }
    return value;
  }
}
