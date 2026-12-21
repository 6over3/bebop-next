import { BebopRuntimeError } from "./error.js";
import type { BFloat16, BFloat16Array } from "./bfloat16.js";
import type { BebopDuration, BebopTimestamp } from "./temporal.js";
import type { BebopTypedArray } from "./wire.js";
import { BebopReader, BebopWriter, type BebopReaderOptions } from "./wire.js";
import { BebopIndexWriter } from "./view-index.js";

export { BebopIndexWriter, viewIndexNone } from "./view-index.js";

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

type EncodeStorage = BebopWriter | Uint8Array;

export type BebopPlainEncodeOptions = { readonly index?: false; readonly payload?: EncodeStorage };
export type BebopIndexedEncodeOptions = { readonly index: true | EncodeStorage; readonly payload?: EncodeStorage };

export type BebopEncodeOptions = BebopPlainEncodeOptions | BebopIndexedEncodeOptions;

export type BebopIndexedEncoding = {
  readonly payload: Uint8Array;
  readonly index: Uint8Array;
};

export type BebopEncoding<Options> =
  Options extends { readonly index?: infer Index }
    ? Index extends true | EncodeStorage ? BebopIndexedEncoding : Uint8Array
    : Uint8Array;

export type BebopRecordEncoder<Input> = {
  (value: Input, options?: BebopPlainEncodeOptions): Uint8Array;
  (value: Input, options: BebopIndexedEncodeOptions): BebopIndexedEncoding;
  (value: Input, options?: BebopEncodeOptions): Uint8Array | BebopIndexedEncoding;
};

type IndexedRecordCodec<T, Input> = BebopCodec<T, Input> & {
  readonly schemaId: bigint;
  writeIndexed(writer: BebopWriter, index: BebopIndexWriter, value: Input): number;
};

/** @internal */
export function encodeRecord<T, Input>(
  codec: IndexedRecordCodec<T, Input>,
  value: Input,
  options?: BebopPlainEncodeOptions,
): Uint8Array;
export function encodeRecord<T, Input>(
  codec: IndexedRecordCodec<T, Input>,
  value: Input,
  options: BebopIndexedEncodeOptions,
): BebopIndexedEncoding;
export function encodeRecord<T, Input, Options extends BebopEncodeOptions | undefined = BebopEncodeOptions | undefined>(
  codec: IndexedRecordCodec<T, Input>,
  value: Input,
  options?: Options,
): BebopEncoding<Options>;
export function encodeRecord<T, Input>(
  codec: IndexedRecordCodec<T, Input>,
  value: Input,
  options?: BebopEncodeOptions,
): Uint8Array | BebopIndexedEncoding {
  if (!options?.index && options?.payload === undefined) {
    return encode(codec, value);
  }
  const payloadCapacity = options.payload === undefined ? codec.encodedSize(value) : undefined;
  const writer = outputWriter(options.payload, payloadCapacity);
  const start = writer.length;
  if (!options.index) {
    encodeInto(codec, value, writer);
    return writer.toArrayView().subarray(start);
  }

  const indexCapacity = options.index === true
    ? Math.max(64, payloadCapacity !== undefined ? Math.min(payloadCapacity, 4096) : 256)
    : undefined;
  const metadata = outputWriter(options.index === true ? undefined : options.index, indexCapacity);
  if (metadata === writer || metadata.overlaps(writer)) {
    throw new BebopRuntimeError("payload and view index output buffers overlap");
  }
  const indexStart = metadata.length;
  return writer.transaction(() => metadata.transaction(() => {
    const index = new BebopIndexWriter(writer, metadata, codec.schemaId);
    index.finish(codec.writeIndexed(writer, index, value));
    return {
      payload: writer.toArrayView().subarray(start),
      index: metadata.toArrayView().subarray(indexStart),
    };
  }));
}

function outputWriter(storage: EncodeStorage | undefined, capacity?: number): BebopWriter {
  return storage instanceof BebopWriter ? storage : new BebopWriter(storage ?? capacity);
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
  return writer.transaction(() => {
    const start = writer.length;
    codec.writeInto(writer, value);
    return writer.length - start;
  });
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
