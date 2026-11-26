import { BebopRuntimeError } from "./error.js";
import type { BFloat16, BFloat16Array } from "./bfloat16.js";
import type { BebopDuration, BebopTimestamp } from "./temporal.js";
import type { BebopTypedArray } from "./wire.js";
import { BebopReader, BebopWriter, type BebopReaderOptions } from "./wire.js";

/** A record's encoding input, including readonly arrays and maps. */
export type BebopInput<T> = T | (
  T extends BebopTypedArray | BFloat16 | BFloat16Array | BebopTimestamp | BebopDuration ? T :
  T extends ReadonlyMap<infer Key, infer Value> ? ReadonlyMap<Key, BebopInput<Value>> :
  T extends readonly (infer Element)[] ? ReadonlyArray<BebopInput<Element>> :
  T extends object ? { readonly [Key in keyof T]: BebopInput<T[Key]> } : T);

export interface BebopCodec<T, Input = BebopInput<T>> {
  readFrom(reader: BebopReader): T;
  writeInto(writer: BebopWriter, value: Input): void;
  encodedSize(value: Input): number;
}

export function encode<T, Input>(codec: BebopCodec<T, Input>, value: Input): Uint8Array {
  const encodedSize = codec.encodedSize(value);
  const writer = new BebopWriter(encodedSize);
  codec.writeInto(writer, value);
  if (writer.length !== encodedSize) {
    throw new BebopRuntimeError(
      `codec encodedSize returned ${encodedSize}, but writeInto wrote ${writer.length} bytes`,
    );
  }
  return writer.toArrayView();
}

/**
 * Encodes `value` into a caller-owned writer and returns the number of bytes
 * written.
 *
 * @remarks Lets callers who own a writer's lifecycle reuse its buffer and pack
 * multiple messages back to back (advancing their own cursor by the returned
 * count). The bytes live in
 * the writer's buffer and are not copied; read them with `writer.toArray()`
 * (copy) or `writer.toArrayView()` (view, valid only until the next write,
 * reset, or pool reuse of the same writer).
 */
export function encodeInto<T, Input>(codec: BebopCodec<T, Input>, value: Input, writer: BebopWriter): number {
  const start = writer.length;
  codec.writeInto(writer, value);
  return writer.length - start;
}

export function decode<T, Input>(
  codec: BebopCodec<T, Input>,
  bytes: Uint8Array,
  options?: BebopReaderOptions,
): T {
  const reader = new BebopReader(bytes, options);
  const value = codec.readFrom(reader);
  if (reader.index !== reader.length) {
    throw new BebopRuntimeError(`Bebop value contains ${reader.length - reader.index} trailing bytes`);
  }
  return value;
}
