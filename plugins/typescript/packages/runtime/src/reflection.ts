import type { BebopCodec, BebopEncodeOptions, BebopIndexedEncoding, BebopInput } from "./codec.js";
import type { BebopReaderOptions } from "./wire.js";
import type { BebopViewOptions, BebopViewReader } from "./view.js";
import type { BebopIndexWriter } from "./view-index.js";
import type { BebopWriter } from "./wire.js";

export type BebopDefinitionKind = "struct" | "message" | "enum" | "union";

export type BebopScalarKind =
  | "bool" | "byte" | "int8" | "int16" | "uint16" | "int32" | "uint32"
  | "int64" | "uint64" | "int128" | "uint128" | "float16" | "bfloat16"
  | "float32" | "float64" | "string" | "uuid" | "timestamp" | "duration";

/** Schema types, independent of the generated container representation. */
export type BebopFieldType =
  | { readonly kind: BebopScalarKind }
  | { readonly kind: "array"; readonly element: BebopFieldType }
  | { readonly kind: "fixed_array"; readonly element: BebopFieldType; readonly length: number }
  | { readonly kind: "map"; readonly key: BebopFieldType; readonly value: BebopFieldType }
  | { readonly kind: "defined"; readonly fqn: string };

export type BebopLiteral =
  | { readonly kind: "bool"; readonly value: boolean }
  | { readonly kind: "int"; readonly value: bigint }
  | { readonly kind: "float"; readonly value: number }
  | { readonly kind: "string" | "uuid"; readonly value: string }
  | { readonly kind: "bytes"; readonly value: Uint8Array }
  | { readonly kind: "timestamp"; readonly seconds: bigint; readonly nanoseconds: number; readonly offsetMs: number }
  | { readonly kind: "duration"; readonly seconds: bigint; readonly nanoseconds: number };

export type BebopDecoratorReflection = {
  readonly fqn: string;
  readonly arguments: readonly { readonly name: string; readonly value: BebopLiteral }[];
  readonly exports: readonly { readonly name: string; readonly value: BebopLiteral }[];
};

export type BebopMetadata = {
  readonly documentation?: string;
  readonly decorators?: readonly BebopDecoratorReflection[];
};

export type BebopFieldReflection = BebopMetadata & {
  readonly name: string;
  readonly index: number;
  readonly typeName: string;
  readonly type: BebopFieldType;
};

type Definition = BebopMetadata & { readonly name: string; readonly fqn: string };

export type BebopTypeReflection = Definition & (
  | { readonly kind: "struct"; readonly detail: {
      readonly fields: readonly BebopFieldReflection[]; readonly isMutable: boolean;
    } }
  | { readonly kind: "message"; readonly detail: { readonly fields: readonly BebopFieldReflection[] } }
  | { readonly kind: "enum"; readonly detail: {
      readonly members: readonly (BebopMetadata & { readonly name: string; readonly value: bigint | number })[];
      readonly isFlags: boolean;
      readonly baseType: BebopScalarKind;
    } }
  | { readonly kind: "union"; readonly detail: {
      readonly branches: readonly (BebopMetadata & {
        readonly discriminator: number; readonly name: string; readonly typeName: string; readonly fqn: string;
      })[];
    } }
);

/** Correlates each generated property name with its value type. */
export type BebopFieldVisitor<T> = (...field: {
  [Key in keyof T]-?: [name: Key, value: T[Key], metadata: BebopFieldReflection]
}[keyof T]) => void;

export type BebopPresentFieldVisitor<T> = (...field: {
  [Key in keyof T]-?: [name: Key, value: Exclude<T[Key], undefined>, metadata: BebopFieldReflection]
}[keyof T]) => void;

export type BebopReflectableCodec<T, Input = BebopInput<T>> = BebopCodec<T, Input> & {
  readonly reflection: BebopTypeReflection;
};

/** The codec surface exposed by generated Bebop types. */
export type BebopGeneratedCodec<T, View = never> = BebopReflectableCodec<T> & {
  readonly schemaId?: bigint;
  encode(value: BebopInput<T>): Uint8Array;
  encode(value: BebopInput<T>, options?: BebopEncodeOptions): Uint8Array | BebopIndexedEncoding;
  decode(bytes: Uint8Array, options?: BebopReaderOptions): T;
  /** @internal */
  writeIndexed?(writer: BebopWriter, index: BebopIndexWriter, value: BebopInput<T>): number;
} & ([View] extends [never] ? object : {
  view(bytes: Uint8Array, options?: BebopViewOptions): View;
  readView(reader: BebopViewReader): View;
});

export type BebopRecordCodec<T, View> = BebopGeneratedCodec<T, View> & {
  /** Visits all fields, including absent message fields. */
  visitFields(value: BebopInput<T>, visitor: BebopFieldVisitor<BebopInput<T>>): void;
  /** Visits fields whose values are not undefined. */
  visitPresentFields(value: BebopInput<T>, visitor: BebopPresentFieldVisitor<BebopInput<T>>): void;
};

export type BebopViewCodec<T, View> = BebopCodec<T> & {
  view(bytes: Uint8Array, options?: BebopViewOptions): View;
  readView(reader: BebopViewReader): View;
};
