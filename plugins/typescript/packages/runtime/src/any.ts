import { decode, encode, type BebopInput } from "./codec.js";
import { BebopRuntimeError } from "./error.js";
import type { BebopGeneratedCodec, BebopReflectableCodec } from "./reflection.js";
import { utf8ByteLength, type BebopReader, type BebopReaderOptions, type BebopWriter } from "./wire.js";
import {
  BebopStringView,
  BebopViewReader,
  readByteAt,
  type BebopArrayView,
  type BebopViewOptions,
} from "./view.js";

export const BEBOP_TYPE_URL_PREFIX = "type.bebop.sh/";

export type BebopAny = {
  readonly typeUrl: string;
  readonly value: Uint8Array;
};

export class BebopAnyView {
  private constructor(
    readonly encoded: Uint8Array,
    readonly typeUrl: BebopStringView,
    readonly value: BebopArrayView<number>,
  ) {}

  static readFrom(reader: BebopViewReader): BebopAnyView {
    const start = reader.position;
    const typeUrl = reader.readStringView();
    const value = reader.readArrayView((element) => element.readByte(), 1, undefined, false, readByteAt);
    return new BebopAnyView(reader.encodedFrom(start), typeUrl, value);
  }

  static skip(reader: BebopViewReader): void {
    reader.skipString();
    reader.skipArray((element) => element.skip(1), 1);
  }

  decoded(): BebopAny {
    return { typeUrl: this.typeUrl.string, value: this.value.encoded.slice(4) };
  }
}

export const BebopAny = {
  typeUrlPrefix: BEBOP_TYPE_URL_PREFIX,

  encode(value: BebopInput<BebopAny>): Uint8Array {
    return encode(BebopAny, value);
  },

  decode(bytes: Uint8Array, options?: BebopReaderOptions): BebopAny {
    return decode(BebopAny, bytes, options);
  },

  view(bytes: Uint8Array, options?: BebopViewOptions): BebopAnyView {
    const reader = new BebopViewReader(bytes, options);
    const view = BebopAnyView.readFrom(reader);
    reader.finish();
    return view;
  },

  readView(reader: BebopViewReader): BebopAnyView {
    return BebopAnyView.readFrom(reader);
  },

  readFrom(reader: BebopReader): BebopAny {
    return {
      typeUrl: reader.readString(),
      value: reader.readUint8Array(),
    };
  },

  writeInto(writer: BebopWriter, value: BebopAny): void {
    writer.writeString(value.typeUrl);
    writer.writeUint8Array(value.value);
  },

  encodedSize(value: BebopAny): number {
    return 5 + utf8ByteLength(value.typeUrl) + 4 + value.value.length;
  },

  pack<T, Input = BebopInput<T>>(
    value: Input,
    codec: BebopReflectableCodec<T, Input>,
    prefix = BEBOP_TYPE_URL_PREFIX,
  ): BebopAny {
    return {
      typeUrl: prefix + codec.reflection.fqn,
      value: encode(codec, value),
    };
  },

  unpack<T, Input = BebopInput<T>>(value: BebopAny, codec: BebopReflectableCodec<T, Input>): T {
    if (!this.is(value, codec)) {
      throw new BebopRuntimeError(
        `BebopAny type mismatch: expected ${codec.reflection.fqn}, got ${this.typeName(value) ?? value.typeUrl}`,
      );
    }
    return decode(codec, value.value);
  },

  is<T, Input = BebopInput<T>>(value: BebopAny, codec: BebopReflectableCodec<T, Input>): boolean {
    return this.typeName(value) === codec.reflection.fqn;
  },

  typeName(value: BebopAny): string | undefined {
    const slash = value.typeUrl.lastIndexOf("/");
    return slash < 0 ? undefined : value.typeUrl.slice(slash + 1);
  },

  reflection: {
    name: "BebopAny",
    fqn: "bebop.Any",
    kind: "struct",
    detail: {
      isMutable: false,
      fields: [
        { name: "type_url", index: 0, typeName: "string", type: { kind: "string" } },
        { name: "value", index: 0, typeName: "Uint8Array", type: { kind: "array", element: { kind: "byte" } } },
      ],
    },
  },
} satisfies BebopGeneratedCodec<BebopAny, BebopAnyView> & {
  readonly typeUrlPrefix: string;
  pack<T, Input = BebopInput<T>>(value: Input, codec: BebopReflectableCodec<T, Input>, prefix?: string): BebopAny;
  unpack<T, Input = BebopInput<T>>(value: BebopAny, codec: BebopReflectableCodec<T, Input>): T;
  is<T, Input = BebopInput<T>>(value: BebopAny, codec: BebopReflectableCodec<T, Input>): boolean;
  typeName(value: BebopAny): string | undefined;
};
