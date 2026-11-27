import { describe, expect, test } from "vitest";
import { BebopViewReader, BebopWriter } from "../src/index.js";

function strings(values: readonly string[]): Uint8Array {
  const writer = new BebopWriter();
  writer.writeDynamicArray(values, (element, value) => element.writeStringBody(value));
  return writer.toArray();
}

describe("collection views", () => {
  test("reads variable-length elements directly after validation", () => {
    const values = Array.from({ length: 256 }, (_, index) => "value-" + index);
    let decoded = 0;
    let checked = 0;
    const view = new BebopViewReader(strings(values)).readArrayView(
      reader => {
        decoded++;
        return reader.readStringBody();
      },
      undefined,
      reader => {
        checked++;
        reader.readStringBody();
      },
    );

    expect(checked).toBe(values.length);
    expect(decoded).toBe(0);
    expect(view.get(200)).toBe(values[200]);
    expect(decoded).toBe(1);
    expect(checked).toBe(values.length);
    expect(view.at(-1)).toBe(values.at(-1));
    expect(view.at(values.length)).toBeUndefined();
    expect(() => view.get(-1)).toThrow(RangeError);
    expect(view.toArray()).toEqual(values);
  });

  test("rejects a boundary beyond the payload", () => {
    const bytes = strings(["one", "two"]);
    bytes[8] = 9;
    expect(() => new BebopViewReader(bytes).readArrayView(reader => reader.readStringBody()))
      .toThrow();
  });

  test("keeps a shared column cursor bounded to each slot", () => {
    const bytes = strings(["one", "two"]);
    expect(() => new BebopViewReader(bytes).readArrayView(
      reader => reader.readStringBody(),
      undefined,
      reader => { reader.readUint64(); },
    )).toThrow("unexpected end of Bebop data");

    const view = new BebopViewReader(bytes).readArrayView(
      reader => reader.readView(reader.remaining),
      undefined,
      reader => { reader.skipStringBody(); },
    );
    const first = view.get(0);
    const second = view.get(1);
    expect(first).toEqual(new Uint8Array([111, 110, 101, 0]));
    expect(second).toEqual(new Uint8Array([116, 119, 111, 0]));
    expect(first.buffer).toBe(bytes.buffer);
    expect(second.buffer).toBe(bytes.buffer);
  });

  test("rejects truncated UTF-8 within a checked slot", () => {
    const bytes = strings(["a", "é"]);
    bytes[12] = 0xc3;
    expect(() => new BebopViewReader(bytes).readArrayView(
      reader => reader.readStringBodyView(),
      undefined,
      reader => { reader.skipStringBody(); },
    )).toThrow("malformed UTF-8 string");
  });

  test("finds sorted string keys and opens only a matching value", () => {
    const map = new Map([["z", "last"], ["a", "first"], ["\u0000b", "zero"]]);
    const writer = new BebopWriter();
    writer.writeDynamicMap(map, "string", undefined, undefined,
      (cursor, key) => cursor.writeStringBody(key),
      (cursor, value) => cursor.writeStringBody(value));
    let decodedValues = 0;
    const view = new BebopViewReader(writer.toArray()).readMapView(
      "string", undefined, undefined,
      cursor => cursor.readStringBodyView(),
      cursor => {
        decodedValues++;
        return cursor.readStringBody();
      },
      cursor => { cursor.readStringBody(); },
    );

    expect(view.get("missing")).toBeUndefined();
    expect(decodedValues).toBe(0);
    expect(view.get("\u0000b")).toBe("zero");
    expect(decodedValues).toBe(1);
    expect([...view].map(([key]) => key.string)).toEqual(["\u0000b", "a", "z"]);
  });
});
