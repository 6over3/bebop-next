import { decode, encode, type BebopInput } from "./codec.js";
import type { BebopGeneratedCodec } from "./reflection.js";
import { BebopViewReader, type BebopViewOptions } from "./view.js";
import type { BebopReader, BebopReaderOptions, BebopWriter } from "./wire.js";

export type BebopEmpty = Record<string, never>;
const emptyBytes = new Uint8Array();

export class BebopEmptyView {
  static readonly instance = new BebopEmptyView();
  readonly encoded = emptyBytes;

  private constructor() {}

  static readFrom(_reader: BebopViewReader): BebopEmptyView {
    return BebopEmptyView.instance;
  }

  static skip(_reader: BebopViewReader): void {}

  decoded(): BebopEmpty { return {}; }
}

export const BebopEmpty = {
  encode(value: BebopInput<BebopEmpty> = {}): Uint8Array {
    return encode(BebopEmpty, value);
  },

  decode(bytes: Uint8Array, options?: BebopReaderOptions): BebopEmpty {
    return decode(BebopEmpty, bytes, options);
  },

  view(bytes: Uint8Array, options?: BebopViewOptions): BebopEmptyView {
    const reader = new BebopViewReader(bytes, options);
    const view = BebopEmptyView.readFrom(reader);
    reader.finish();
    return view;
  },

  readView(reader: BebopViewReader): BebopEmptyView {
    return BebopEmptyView.readFrom(reader);
  },

  readFrom(_reader: BebopReader): BebopEmpty {
    return {};
  },

  writeInto(_writer: BebopWriter, _value: BebopInput<BebopEmpty>): void {},

  encodedSize(_value: BebopInput<BebopEmpty>): number {
    return 0;
  },

  reflection: {
    name: "BebopEmpty",
    fqn: "bebop.Empty",
    kind: "struct",
    detail: { fields: [], isMutable: false },
  },
} satisfies BebopGeneratedCodec<BebopEmpty, BebopEmptyView>;
