import { decode, encode } from "./codec.js";
import { BebopRuntimeError } from "./error.js";
import type { BebopReflectableCodec } from "./reflection.js";
import { utf8ByteLength, type BebopReader, type BebopWriter } from "./wire.js";
import {
  BebopStringView,
  BebopViewReader,
  type BebopArrayView,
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
    const table = reader.readBoundaries(2);
    const typeUrl = reader.readViewSlot(table.at(0), (slot) => slot.readStringBodyView());
    const value = reader.readViewSlot(table.at(1), (slot) =>
      slot.readFixedArrayView(slot.remaining, (element) => element.readByte(), 1)
    );
    return new BebopAnyView(reader.encodedFrom(start), typeUrl, value);
  }

  static skip(reader: BebopViewReader): void {
    const table = reader.readBoundaries(2);
    reader.readViewSlot(table.at(0), (slot) => slot.skipStringBody());
    table.at(1);
  }

  decoded(): BebopAny {
    return { typeUrl: this.typeUrl.string, value: this.value.encoded.slice() };
  }
}

export const BebopAny = {
  typeUrlPrefix: BEBOP_TYPE_URL_PREFIX,

  readFrom(reader: BebopReader): BebopAny {
    const table = reader.readBoundaries(2);
    return {
      typeUrl: reader.readSlot(table.at(0), (slot) => slot.readStringBody()),
      value: reader.readSlot(table.at(1), (slot) => slot.readUint8Array(slot.length)),
    };
  },

  writeInto(writer: BebopWriter, value: BebopAny): void {
    const table = writer.beginBoundaries(2);
    writer.writeStringBody(value.typeUrl);
    writer.markBoundary(table, 0);
    writer.writeBytes(value.value);
    writer.endBoundaries(table);
  },

  encodedSize(value: BebopAny): number {
    return 5 + utf8ByteLength(value.typeUrl) + 4 + value.value.length;
  },

  pack<T>(
    value: T,
    codec: BebopReflectableCodec<T>,
    prefix = BEBOP_TYPE_URL_PREFIX,
  ): BebopAny {
    return {
      typeUrl: prefix + codec.reflection.fqn,
      value: encode(codec, value),
    };
  },

  unpack<T>(value: BebopAny, codec: BebopReflectableCodec<T>): T {
    if (!this.is(value, codec)) {
      throw new BebopRuntimeError(
        `BebopAny type mismatch: expected ${codec.reflection.fqn}, got ${this.typeName(value) ?? value.typeUrl}`,
      );
    }
    return decode(codec, value.value);
  },

  is<T>(value: BebopAny, codec: BebopReflectableCodec<T>): boolean {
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
        { name: "value", index: 0, typeName: "byte[]", type: { kind: "array", element: { kind: "byte" } } },
      ],
    },
  },
} satisfies BebopReflectableCodec<BebopAny> & {
  readonly typeUrlPrefix: string;
  pack<T>(value: T, codec: BebopReflectableCodec<T>, prefix?: string): BebopAny;
  unpack<T>(value: BebopAny, codec: BebopReflectableCodec<T>): T;
  is<T>(value: BebopAny, codec: BebopReflectableCodec<T>): boolean;
  typeName(value: BebopAny): string | undefined;
};
