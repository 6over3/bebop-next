import { BebopRuntimeError } from "./error.js";
import type { BebopGeneratedCodec, BebopRecordCodec } from "./reflection.js";
import {
  List,
  ListView,
  Null,
  NullView,
  Object as JsonObject,
  ObjectView,
  Value,
  ValueView,
} from "./json.bb.js";

export * from "./json.bb.js";

export type BebopJsonPrimitive = null | boolean | number | string;
export type BebopJsonValue =
  | BebopJsonPrimitive
  | readonly BebopJsonValue[]
  | { readonly [key: string]: BebopJsonValue | undefined };
export type BebopJsonObject = { readonly [key: string]: BebopJsonValue | undefined };

export type BebopNull = Null;
export type BebopValue = Value;
export type BebopObject = JsonObject;
export type BebopList = List;

export {
  NullView as BebopNullView,
  ValueView as BebopValueView,
  ObjectView as BebopObjectView,
  ListView as BebopListView,
};

function convertToBebopValue(input: unknown, seen: Set<object>): Value {
  if (input === null || input === undefined) {
    return { kind: "null", value: {} };
  }
  switch (typeof input) {
    case "boolean":
      return { kind: "bool", value: { value: input } };
    case "number":
      return Number.isFinite(input)
        ? { kind: "number", value: { value: input } }
        : { kind: "null", value: {} };
    case "string":
      return { kind: "string", value: { value: input } };
    case "object": {
      if (seen.has(input)) {
        throw new BebopRuntimeError("cannot convert circular structure to Bebop JSON value");
      }
      seen.add(input);
      try {
        if (Array.isArray(input)) {
          const values: Value[] = new Array(input.length);
          for (let i = 0; i < input.length; i++) {
            values[i] = convertToBebopValue(input[i], seen);
          }
          return { kind: "list", value: { values } };
        }
        const fields = new Map<string, Value>();
        for (const [key, val] of globalThis.Object.entries(input)) {
          if (val !== undefined) {
            fields.set(key, convertToBebopValue(val, seen));
          }
        }
        return { kind: "map", value: { fields } };
      } finally {
        seen.delete(input);
      }
    }
    default:
      throw new BebopRuntimeError(`unsupported JSON value type: ${typeof input}`);
  }
}

function convertFieldsToJsonObject(fields: ReadonlyMap<string, Value>): Record<string, BebopJsonValue> {
  const out: Record<string, BebopJsonValue> = {};
  for (const [key, val] of fields) {
    globalThis.Object.defineProperty(out, key, {
      value: convertFromBebopValue(val),
      enumerable: true,
      writable: true,
      configurable: true,
    });
  }
  return out;
}

function requireJsonField<T>(value: T | undefined, kind: string, field: string): T {
  if (value === undefined) {
    throw new BebopRuntimeError(`Bebop JSON ${kind} is missing required '${field}' field`);
  }
  return value;
}

function convertFromBebopValue(input: Value): BebopJsonValue {
  switch (input.kind) {
    case "null":
      return null;
    case "bool":
      return requireJsonField(input.value.value, "bool", "value");
    case "number":
      return requireJsonField(input.value.value, "number", "value");
    case "string":
      return requireJsonField(input.value.value, "string", "value");
    case "list":
      return requireJsonField(input.value.values, "list", "values").map(convertFromBebopValue);
    case "map":
      return convertFieldsToJsonObject(requireJsonField(input.value.fields, "map", "fields"));
    case "unknown":
      throw new BebopRuntimeError(`unknown Bebop JSON value discriminator ${input.discriminator}`);
  }
}

export const BebopNull = Null;

export const BebopValue = {
  ...Value,
  fromJSON(value: BebopJsonValue): BebopValue {
    return convertToBebopValue(value, new Set());
  },
  toJSON(value: BebopValue): BebopJsonValue {
    return convertFromBebopValue(value);
  },
} satisfies BebopGeneratedCodec<BebopValue, ValueView> & {
  fromJSON(value: BebopJsonValue): BebopValue;
  toJSON(value: BebopValue): BebopJsonValue;
};

export const BebopObject = {
  ...JsonObject,
  fromJSON(object: BebopJsonObject): BebopObject {
    const seen = new Set<object>([object]);
    const fields = new Map<string, Value>();
    for (const [key, val] of globalThis.Object.entries(object)) {
      if (val !== undefined) {
        fields.set(key, convertToBebopValue(val, seen));
      }
    }
    return { fields };
  },
  toJSON(object: BebopObject): Record<string, BebopJsonValue> {
    return convertFieldsToJsonObject(requireJsonField(object.fields, "object", "fields"));
  },
} satisfies BebopRecordCodec<BebopObject, ObjectView> & {
  fromJSON(object: BebopJsonObject): BebopObject;
  toJSON(object: BebopObject): Record<string, BebopJsonValue>;
};

export const BebopList = {
  ...List,
  fromJSON(values: readonly BebopJsonValue[]): BebopList {
    const seen = new Set<object>([values]);
    return { values: values.map((item) => convertToBebopValue(item, seen)) };
  },
  toJSON(list: BebopList): BebopJsonValue[] {
    return requireJsonField(list.values, "list", "values").map(convertFromBebopValue);
  },
} satisfies BebopRecordCodec<BebopList, ListView> & {
  fromJSON(values: readonly BebopJsonValue[]): BebopList;
  toJSON(list: BebopList): BebopJsonValue[];
};
