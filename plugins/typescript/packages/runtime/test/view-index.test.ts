import { describe, expect, expectTypeOf, test } from "vitest";
import { BebopViewReader, BebopWriter } from "../src/index.js";
import { BebopIndexWriter, encodeRecord, viewIndexNone, type BebopIndexedEncoding } from "../src/codec.js";
import type { BebopReader } from "../src/wire.js";

function strings(values: readonly string[]): Uint8Array {
  const writer = new BebopWriter();
  writer.writeUint32(values.length);
  for (const value of values) {
    writer.writeString(value);
  }
  return writer.toArray();
}

describe("view indexes", () => {
  test("appends a portable index into reusable output and rolls back failed writes", () => {
    const codec = {
      schemaId: 47n,
      writeInto(writer: BebopWriter, value: readonly string[]) {
        writer.writeDynamicArray(value, (out, item) => out.writeString(item));
      },
      readFrom(reader: BebopReader) {
        return reader.readDynamicArray((item) => item.readString());
      },
      encodedSize(value: readonly string[]) {
        return strings(value).length;
      },
      writeIndexed(writer: BebopWriter, index: BebopIndexWriter, value: readonly string[]) {
        return index.array(value, true, false, (item) => {
          writer.writeString(item);
          return viewIndexNone;
        });
      },
    };
    const payload = new BebopWriter(1);
    const sidecar = new BebopWriter(1);
    payload.writeByte(11);
    sidecar.writeByte(12);
    const value = ["a", "", "east", "west"];
    const encoded: BebopIndexedEncoding = encodeRecord(codec, value, { index: sidecar, payload });
    const plain: Uint8Array = encodeRecord(codec, value, undefined);
    const requestIndex = value.length > 0;
    const fromOption = encodeRecord(codec, value, { index: requestIndex });
    expectTypeOf(fromOption).toEqualTypeOf<BebopIndexedEncoding | Uint8Array>();
    expect(encoded.payload).toEqual(plain);
    expect(payload.toArrayView()[0]).toBe(11);
    expect(sidecar.toArrayView()[0]).toBe(12);

    const reader = BebopViewReader.indexed(encoded.payload, { index: encoded.index }, codec.schemaId);
    const view = reader.readArrayView((item) => item.readStringView());
    reader.finishIndexed();
    expect(view.get(3).string).toBe("west");
    expect(view.get(1).string).toBe("");
    expect(view.get(3).bytes.buffer).toBe(encoded.payload.buffer);

    const tooSmall = new BebopWriter(new Uint8Array(28));
    expect(() => encodeRecord(codec, value, { index: tooSmall, payload })).toThrow("too small");
    expect(tooSmall.length).toBe(0);
    expect(payload.length).toBe(plain.length + 1);
    expect(() => BebopViewReader.indexed(encoded.payload, { index: encoded.index }, 48n)).toThrow("malformed");
  });

  test("uses compact fences for signed integer maps", () => {
    const values = new Map<number, number>();
    for (let key = 19; key > -8; key -= 2) values.set(key, 100 + key);
    const payload = new BebopWriter();
    const metadata = new BebopWriter();
    const id = 123n;
    const index = new BebopIndexWriter(payload, metadata, id);
    index.finish(index.map(values, "scalar", (key) => payload.writeInt32(key), (value) => {
      payload.writeUint32(value);
      return viewIndexNone;
    }, true, true));
    const bytes = payload.toArrayView();
    const directory = metadata.toArrayView();
    expect(directory.length).toBe(45);
    const open = (index: Uint8Array) => {
      const reader = BebopViewReader.indexed(bytes, { index }, id);
      const map = reader.readMapView(
        (key) => key.readInt32(), (value) => value.readUint32(), undefined, undefined,
        { leafValues: true, stringKeys: false,
          fences: { signed: true, stride: 8, readScalar: (bytes, at) => bytes.getUint32(at, true) } },
      );
      reader.finishIndexed();
      return map;
    };
    const view = open(directory);
    expect(view.get(-7)).toBe(93);
    expect(view.get(19)).toBe(119);
    expect(view.get(-8)).toBeUndefined();
    expect(view.get(0)).toBeUndefined();
    expect(view.get(99)).toBeUndefined();
    const bad = directory.slice();
    bad[37] = bad[37]! ^ 1;
    expect(() => open(bad)).toThrow("malformed");
  });

  test("looks up indexed string keys of different lengths", () => {
    const longKey = "long".repeat(100);
    const values = new Map([["prefix-a", 1], [longKey, 2], ["cat", 3], ["prefix-b", 4]]);
    const payload = new BebopWriter();
    const metadata = new BebopWriter();
    const id = 54n;
    const index = new BebopIndexWriter(payload, metadata, id);
    index.finish(index.map(values, "string", (key) => payload.writeString(key), (value) => {
      payload.writeUint32(value);
      return viewIndexNone;
    }, true));
    const reader = BebopViewReader.indexed(payload.toArrayView(), { index: metadata.toArrayView() }, id);
    const view = reader.readMapView(
      (key) => key.readStringView(), (value) => value.readUint32(), undefined, undefined,
      { leafValues: true, stringKeys: true },
    );
    reader.finishIndexed();
    for (const [key, value] of values) expect(view.get(key)).toBe(value);
    expect(view.get("prefix")).toBeUndefined();
    expect(view.get("prefix-c")).toBeUndefined();
  });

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
