import type { BebopInput } from "./codec.js";
import type { BebopReflectableCodec } from "./reflection.js";
import type { BebopViewReader } from "./view.js";
import type { BebopReader, BebopWriter } from "./wire.js";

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
} satisfies BebopReflectableCodec<BebopEmpty>;
