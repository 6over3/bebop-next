import { describe, expect, test } from "vitest";
import { BebopUUID, BebopViewReader, BebopWriter } from "../src/index.js";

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
      "string", undefined,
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

  test("looks up signed keys across column lengths", () => {
    for (const entries of [
      new Map<number, number>(),
      new Map([[-1, 10]]),
      new Map([[1, 30], [-1, 10], [0, 20]]),
      new Map([[5, 30], [-9, 10], [0, 20]]),
      new Map([[-0x8000_0000, 10], [0, 20], [0x7fff_ffff, 30]]),
    ]) {
      const writer = new BebopWriter();
      writer.writeDynamicMap(entries, "scalar", 4, 1,
        (cursor, key) => cursor.writeInt32(key),
        (cursor, value) => cursor.writeByte(value));
      const view = new BebopViewReader(writer.toArray()).readMapView("int32", 1, cursor => cursor.readByte());
      for (const [key, value] of entries) {
        expect(view.get(key)).toBe(value);
      }
      expect(view.has(-10)).toBe(false);
      expect(view.has(9)).toBe(false);
      expect(view.has(0.5)).toBe(false);
    }
  });

  test("compares wide signed keys before their low bits and rejects out-of-range queries", () => {
    const entries = new Map([
      [-(1n << 127n), 10],
      [-2n, 20],
      [0n, 30],
      [0x8000_0000n, 40],
      [1n << 80n, 50],
      [(1n << 127n) - 1n, 60],
    ]);
    const writer = new BebopWriter();
    writer.writeDynamicMap(entries, "scalar", 16, 1,
      (cursor, key) => cursor.writeInt128(key),
      (cursor, value) => cursor.writeByte(value));
    const view = new BebopViewReader(writer.toArray()).readMapView("int128", 1, cursor => cursor.readByte());
    for (const [key, value] of entries) {
      expect(view.get(key)).toBe(value);
    }
    expect(view.has(1n << 128n)).toBe(false);
    expect(view.has(-(1n << 129n))).toBe(false);
  });

  test("looks up UUIDs directly in their wire byte order", () => {
    const tail = "-24af-24af-24af-0123456789ab";
    const a = "a0000000" + tail;
    const b = "a0000001" + tail;
    const writer = new BebopWriter();
    writer.writeDynamicMap(new Map([[b, 2], [a, 1]]), "uuid", 16, 1,
      (cursor, key) => BebopUUID.writeInto(cursor, key),
      (cursor, value) => cursor.writeByte(value));
    const view = new BebopViewReader(writer.toArray()).readMapView("uuid", 1, cursor => cursor.readByte());
    expect(view.get(a.toUpperCase())).toBe(1);
    expect(view.get("a0000002" + tail)).toBeUndefined();
    expect([...view]).toEqual([[a, 1], [b, 2]]);
  });

  test("checks the full UTF-8 key including long prefixes and embedded NUL bytes", () => {
    const prefix = "東京".repeat(100) + "\0";
    const a = prefix + "a";
    const b = prefix + "a😀";
    const writer = new BebopWriter();
    writer.writeDynamicMap(new Map([[a, 10], [b, 20]]), "string", undefined, 1,
      (cursor, key) => cursor.writeStringBody(key),
      (cursor, value) => cursor.writeByte(value));
    const view = new BebopViewReader(writer.toArray()).readMapView("string", 1, cursor => cursor.readByte());
    expect(view.get(b)).toBe(20);
    expect(view.has(prefix)).toBe(false);
    expect(view.has(a + "\0")).toBe(false);
    const [key] = [...view][0]!;
    expect(view.get(key)).toBe(10);
  });
});
