import { describe, expect, test } from "vitest";
import { BebopViewReader, BebopWriter } from "../src/index.js";

function strings(values: readonly string[]): Uint8Array {
  const writer = new BebopWriter();
  writer.writeUint32(values.length);
  for (const value of values) {
    writer.writeString(value);
  }
  return writer.toArray();
}

describe("view indexes", () => {
  test("reuses caller storage for constant-time variable-length access", () => {
    const values = Array.from({ length: 256 }, (_, index) => `value-${index}`);
    let decoded = 0;
    let skipped = 0;
    const view = new BebopViewReader(strings(values)).readArrayView(
      reader => {
        decoded++;
        return reader.readString();
      },
      undefined,
      reader => {
        skipped++;
        reader.skipString();
      },
    );
    decoded = 0;
    skipped = 0;
    expect(view.get(200)).toBe(values[200]);
    expect(decoded).toBe(1);
    expect(skipped).toBe(200);

    const offsets = new Uint32Array(values.length + 1);
    skipped = 0;
    const indexed = view.index(offsets);
    expect(indexed.encoded).toBe(view.encoded);
    expect(skipped).toBe(values.length);
    expect(offsets[0]).toBe(0);
    expect(offsets[values.length]).toBe(view.encoded.length - 4);
    decoded = 0;
    skipped = 0;
    for (let index = values.length - 1; index >= 0; index--) {
      expect(indexed.get(index)).toBe(values[index]);
    }
    expect(decoded).toBe(values.length);
    expect(skipped).toBe(0);
    expect(indexed.at(-1)).toBe(values.at(-1));
    expect(indexed.at(values.length)).toBeUndefined();
    expect(() => indexed.get(-1)).toThrow(RangeError);
    expect(indexed.toArray()).toEqual(values);
    const wideOffsets = new Float64Array(values.length + 1);
    const wideIndex = view.index(wideOffsets);
    expect(wideOffsets[values.length]).toBe(view.encoded.length - 4);
    expect(wideIndex.get(200)).toBe(values[200]);
  });

  test("checks index capacity and leaves fixed-size access direct", () => {
    const variable = new BebopViewReader(strings(["one"])).readArrayView(reader => reader.readString());
    expect(() => variable.index(new Uint32Array(1))).toThrow(RangeError);
    const empty = new BebopViewReader(strings([])).readArrayView(reader => reader.readString());
    expect(empty.index(new Uint32Array(1)).toArray()).toEqual([]);
    const writer = new BebopWriter();
    writer.writeUint32(2);
    writer.writeUint32(7);
    writer.writeUint32(9);
    const fixed = new BebopViewReader(writer.toArray()).readArrayView(reader => reader.readUint32(), 4);
    expect(fixed.index(new Uint32Array(0))).toBe(fixed);
    expect(fixed.get(1)).toBe(9);
  });

  test("indexes map keys without decoding values or changing wire order", () => {
    const writer = new BebopWriter();
    writer.writeUint32(256);
    for (let index = 0; index < 256; index++) {
      writer.writeString(`key-${index}`);
      writer.writeString(`value-${index}`);
    }
    let decoded = 0;
    let skipped = 0;
    const view = new BebopViewReader(writer.toArray()).readMapView(
      reader => reader.readStringView(),
      reader => {
        decoded++;
        return reader.readString();
      },
      reader => reader.skipString(),
      reader => {
        skipped++;
        reader.skipString();
      },
    );
    decoded = 0;
    skipped = 0;
    expect(view.get("key-255")).toBe("value-255");
    expect(decoded).toBe(1);
    expect(skipped).toBe(255);
    const storage = new Map<unknown, number>();
    storage.set("stale", 999);
    const indexed = view.index(storage);
    expect(storage.size).toBe(256);
    expect(storage.has("stale")).toBe(false);
    decoded = 0;
    skipped = 0;
    expect(indexed.get("key-255")).toBe("value-255");
    expect(indexed.has("key-127")).toBe(true);
    expect(indexed.has("missing")).toBe(false);
    expect(indexed.get("missing")).toBeUndefined();
    expect(decoded).toBe(1);
    expect(skipped).toBe(0);
    expect(Array.from(indexed, ([key]) => key.string)).toEqual(
      Array.from(view, ([key]) => key.string),
    );
  });

  test("rejects duplicate indexed keys and retains decode limits", () => {
    const writer = new BebopWriter();
    writer.writeUint32(2);
    writer.writeString("duplicate");
    writer.writeByte(1);
    writer.writeString("duplicate");
    writer.writeByte(2);
    const view = new BebopViewReader(writer.toArray()).readMapView(
      reader => reader.readStringView(), reader => reader.readByte(),
    );
    expect(() => view.index(new Map())).toThrow("duplicate key");

    const limited = new BebopViewReader(strings(["nested"]), { maxDepth: 1 }, 1).readArrayView(
      reader => reader.readNestedView({ readFrom: nested => nested.readString() }),
      undefined,
      reader => reader.skipString(),
    );
    const indexed = limited.index(new Uint32Array(2));
    expect(() => indexed.get(0)).toThrow();
  });
});
