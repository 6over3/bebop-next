import { describe, expect, expectTypeOf, test } from "vitest";
import {
  BebopMessageView,
  BebopRuntimeError,
  BebopViewReader,
  BebopWriter,
  readFloat16At,
  readFloat64At,
  readInt64At,
  readUUIDAt,
  readUint32At,
} from "../src/index.js";
import { BebopIndexWriter, encodeRecord, viewIndexNone, type BebopIndexedEncoding } from "../src/codec.js";
import { Null, Value, Value_Bool, Value_List, Value_Map, Value_String } from "../src/json.bb.js";
import { BebopUUID } from "../src/uuid.js";
import { RecordOffset, ViewIndex } from "../src/view_index.bb.js";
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

  test.each([
    { label: "BMP keys", extra: ["\ue000"] },
    { label: "supplementary keys", extra: ["\ue000", "😀"] },
  ])("sorts and looks up indexed string maps with $label", ({ extra }) => {
    const longKey = "long".repeat(100);
    const values = new Map([["prefix-a", 1], [longKey, 2], ["cat", 3], ["prefix-b", 4]]);
    for (const key of extra.toReversed()) values.set(key, values.size + 1);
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
    expect(Array.from(view, ([key]) => key.string)).toEqual([
      "cat", longKey, "prefix-a", "prefix-b", ...extra,
    ]);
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

  test("prepares string keys over the same indexed payload without reading values", () => {
    const payload = new BebopWriter();
    const metadata = new BebopWriter();
    const index = new BebopIndexWriter(payload, metadata, 42n);
    const keys = ["key-127", "key-255", "\ufeffoak", "\ufeff" + "oak".repeat(128), "\ufffd"];
    const input = new Map(keys.map((key, row) => [key, row]));
    index.finish(index.map(input, "string", (key) => payload.writeString(key), (value) => {
      payload.writeUint32(value);
      return viewIndexNone;
    }, true));

    let decoded = 0;
    const decodeValue = (reader: BebopViewReader) => {
      decoded++;
      return reader.readUint32();
    };
    for (const validation of ["checked", "trusted"] as const) {
      const reader = BebopViewReader.indexed(payload.toArrayView(), {
        index: metadata.toArrayView(),
        indexValidation: validation,
        mapLookup: "hash",
      }, 42n);
      decoded = 0;
      const view = reader.readMapView(
        cursor => cursor.readStringView(), decodeValue, undefined, undefined,
        { leafValues: true, stringKeys: true },
      );
      reader.finishIndexed();
      if (validation === "trusted") expect(decoded).toBe(0);
      else expect(decoded).toBe(keys.length);
      decoded = 0;
      keys.forEach((key, row) => expect(view.get(key)).toBe(row));
      expect(view.get("\ud800")).toBe(input.get("\ufffd"));
      expect(view.has("missing")).toBe(false);
      expect(view.get("missing")).toBeUndefined();
      expect(decoded).toBe(keys.length + 1);
    }
  });

  test("prepares nested map lookups from a payload alone", () => {
    const longKey = "\ufeff" + "oak".repeat(128);
    const payload = new BebopWriter();
    payload.writeUint32(1);
    payload.writeString("outer");
    payload.writeUint32(2);
    payload.writeString("inside");
    payload.writeUint32(17);
    payload.writeString(longKey);
    payload.writeUint32(19);

    const bytes = payload.toArrayView();
    const reader = BebopViewReader.indexed(bytes, { mapLookup: "hash" }, 42n);
    const inner = (nested: BebopViewReader) => nested.readMapView(
      key => key.readStringView(), value => value.readUint32(),
      key => key.skipString(), value => { value.skip(4); },
      { leafValues: true, stringKeys: true },
    );
    const outer = reader.readMapView(key => key.readStringView(), inner);
    reader.finishIndexed();
    expect(outer.get("outer")?.get("inside")).toBe(17);
    expect(outer.get("outer")?.get(longKey)).toBe(19);
    expect(outer.get("outer")?.has("missing")).toBe(false);
    expect(outer.get("missing")).toBeUndefined();

    const duplicate = new BebopWriter();
    duplicate.writeUint32(2);
    for (const value of [17, 19]) {
      duplicate.writeString(longKey);
      duplicate.writeUint32(value);
    }
    const repeated = BebopViewReader.indexed(duplicate.toArrayView(), { mapLookup: "hash" }, 42n);
    expect(() => inner(repeated)).toThrow("map contains a duplicate key");
  });

  test("retains decode limits when indexing an array", () => {
    const limited = new BebopViewReader(strings(["nested"]), { maxDepth: 1 }, 1).readArrayView(
      reader => reader.readNestedView({ readFrom: nested => nested.readString() }),
      undefined,
      reader => reader.skipString(),
    );
    const indexed = limited.index(new Uint32Array(2));
    expect(() => indexed.get(0)).toThrow();
  });

  test("rejects malformed checked view indexes with C/C++ parity", () => {
    // 1. Fixed-size structs (0-field Null and non-empty RecordOffset):
    //    valid empty index succeeds; non-viewIndexNone root is rejected.
    const nullEncoded = Null.encode({}, { index: true });
    expect(Null.view(nullEncoded.payload, { index: nullEncoded.index }).decoded()).toEqual({});

    const fakeRoot = new BebopWriter();
    fakeRoot.writeUint128(Null.schemaId);
    fakeRoot.writeUint32(0);
    fakeRoot.writeUint32(28);
    fakeRoot.writeUint32(1);
    fakeRoot.writeIndexBlock(2, 1, 8);
    fakeRoot.patchIndexWord(28 + 9, 0);
    expect(() => Null.view(nullEncoded.payload, { index: fakeRoot.toArray() })).toThrow("malformed");
    expect(() => Null.view(nullEncoded.payload, { index: fakeRoot.toArray(), indexValidation: "trusted" }))
      .toThrow("malformed");

    const fixedEncoded = RecordOffset.encode({ payloadOffset: 1, childOffset: 2 }, { index: true });
    expect(RecordOffset.view(fixedEncoded.payload, { index: fixedEncoded.index }).payloadOffset).toBe(1);
    const fakeFixedRoot = new BebopWriter();
    fakeFixedRoot.writeUint128(RecordOffset.schemaId);
    fakeFixedRoot.writeUint32(fixedEncoded.payload.length);
    fakeFixedRoot.writeUint32(28);
    fakeFixedRoot.writeUint32(1);
    fakeFixedRoot.writeIndexBlock(2, 3, 8);
    fakeFixedRoot.patchIndexWord(28 + 9, 0);
    fakeFixedRoot.patchIndexWord(28 + 9 + 8, 4);
    fakeFixedRoot.patchIndexWord(28 + 9 + 16, 8);
    expect(() => RecordOffset.view(fixedEncoded.payload, { index: fakeFixedRoot.toArray() })).toThrow("malformed");

    // 2. Variable-width records reject viewIndexNone root (header-only index).
    const emptyHeader = (schemaId: bigint, payloadLength: number): Uint8Array => {
      const w = new BebopWriter(28);
      w.writeUint128(schemaId);
      w.writeUint32(payloadLength);
      w.writeUint32(viewIndexNone);
      w.writeUint32(0);
      return w.toArray();
    };
    const strMsg = Value_String.encode({ value: "hi" }, { index: true });
    expect(() => Value_String.view(strMsg.payload, { index: emptyHeader(Value_String.schemaId, strMsg.payload.length) }))
      .toThrow("malformed");
    const unionVal = Value.encode({ kind: "string", value: { value: "hi" } }, { index: true });
    expect(() => Value.view(unionVal.payload, { index: emptyHeader(Value.schemaId, unionVal.payload.length) }))
      .toThrow("malformed");
    const structVal = ViewIndex.encode({
      schemaId: 1n,
      payloadSize: 0,
      rootBlockOffset: viewIndexNone,
      blocks: [],
    }, { index: true });
    expect(() => ViewIndex.view(structVal.payload, { index: emptyHeader(ViewIndex.schemaId, structVal.payload.length) }))
      .toThrow("malformed");

    // 3. Trailing bytes and inflated/deflated blockCount rejected in checked finishIndexed().
    const withTrailing = new Uint8Array(strMsg.index.length + 4);
    withTrailing.set(strMsg.index);
    expect(() => Value_String.view(strMsg.payload, { index: withTrailing })).toThrow("malformed");

    const inflatedCount = strMsg.index.slice();
    new DataView(inflatedCount.buffer).setUint32(24, 2, true);
    expect(() => Value_String.view(strMsg.payload, { index: inflatedCount })).toThrow("malformed");

    // Extra unreferenced block appended + blockCount incremented.
    const extraBlock = new BebopWriter();
    extraBlock.writeBytes(strMsg.index);
    extraBlock.writeIndexBlock(1, 1, 4);
    extraBlock.patchIndexWord(24, 2);
    expect(() => Value_String.view(strMsg.payload, { index: extraBlock.toArray() })).toThrow("malformed");

    // Deflated blockCount on multi-block index (union -> message).
    const deflatedCount = unionVal.index.slice();
    new DataView(deflatedCount.buffer).setUint32(24, 1, true);
    expect(() => Value.view(unionVal.payload, { index: deflatedCount })).toThrow("malformed");

    // 4. Overlapping / in-block / skipped child block offsets rejected.
    const overlappingChild = unionVal.index.slice();
    // Union root block starts at 28, header 9 bytes, row 0 offset at 37, row 0 child delta at 41.
    // Point child delta = 4 (lands at byte 45, INSIDE the union block which ends at 28+9+16=53!).
    new DataView(overlappingChild.buffer).setUint32(41, 4, true);
    expect(() => Value.view(unionVal.payload, { index: overlappingChild })).toThrow("malformed");
    expect(() => Value.view(unionVal.payload, { index: overlappingChild, indexValidation: "trusted" }))
      .toThrow("malformed");

    // 5. viewIndexNone child on field/element requiring child block, and non-viewIndexNone child on leaf.
    const missingUnionChild = unionVal.index.slice();
    new DataView(missingUnionChild.buffer).setUint32(41, viewIndexNone, true);
    expect(() => Value.view(unionVal.payload, { index: missingUnionChild })).toThrow("malformed");

    const nullUnion = Value.encode({ kind: "null", value: {} }, { index: true });
    expect(Value.view(nullUnion.payload, { index: nullUnion.index }).kind).toBe("null");
    const bogusLeafUnionChild = new BebopWriter();
    bogusLeafUnionChild.writeBytes(nullUnion.index);
    const dummyBlockOffset = nullUnion.index.length;
    bogusLeafUnionChild.writeIndexBlock(1, 1, 4);
    bogusLeafUnionChild.patchIndexWord(24, 2);
    bogusLeafUnionChild.patchIndexWord(41, dummyBlockOffset - 41);
    expect(() => Value.view(nullUnion.payload, { index: bogusLeafUnionChild.toArray() })).toThrow("malformed");

    // Non-viewIndexNone child on leaf message field.
    const bogusLeafMsgChild = new BebopWriter();
    bogusLeafMsgChild.writeBytes(strMsg.index);
    const msgDummy = strMsg.index.length;
    bogusLeafMsgChild.writeIndexBlock(1, 1, 4);
    bogusLeafMsgChild.patchIndexWord(24, 2);
    bogusLeafMsgChild.patchIndexWord(41, msgDummy - 41);
    expect(() => Value_String.view(strMsg.payload, { index: bogusLeafMsgChild.toArray() })).toThrow("malformed");

    // 6. Message sentinel end row validation (wrong offset or non-viewIndexNone child).
    // Value_String has 1 field -> row 1 is sentinel at 28 + 9 + 8 = 45 (offset at 45, child at 49).
    const badSentinelOffset = strMsg.index.slice();
    new DataView(badSentinelOffset.buffer).setUint32(45, 0, true);
    expect(() => Value_String.view(strMsg.payload, { index: badSentinelOffset })).toThrow("malformed");

    const badSentinelChild = strMsg.index.slice();
    new DataView(badSentinelChild.buffer).setUint32(49, 12, true);
    expect(() => Value_String.view(strMsg.payload, { index: badSentinelChild })).toThrow("malformed");

    // 7. Unknown union branch rejects non-viewIndexNone child, accepts viewIndexNone child.
    const unknownVal = Value.encode(
      { kind: "unknown", discriminator: 99, data: Uint8Array.of(1, 2, 3) },
      { index: true },
    );
    const unknownView = Value.view(unknownVal.payload, { index: unknownVal.index });
    expect(unknownView.kind).toBe("unknown");
    const badUnknownChild = new BebopWriter();
    badUnknownChild.writeBytes(unknownVal.index);
    const unknownDummy = unknownVal.index.length;
    badUnknownChild.writeIndexBlock(1, 1, 4);
    badUnknownChild.patchIndexWord(24, 2);
    badUnknownChild.patchIndexWord(41, unknownDummy - 41);
    expect(() => Value.view(unknownVal.payload, { index: badUnknownChild.toArray() })).toThrow("malformed");

    // 8. Array block kind mismatch: kind=1 for non-leaf array (Value[]), kind=2 for leaf array (string[]).
    const listMsg = Value_List.encode({ values: [{ kind: "null", value: {} }] }, { index: true });
    // Root block (Value_List message): 28 + 9 + 2*8 = 53. Array block starts at 53; tag byte is at 53 + 4 = 57.
    const wrongKindNonLeaf = new BebopWriter();
    wrongKindNonLeaf.writeUint128(Value_List.schemaId);
    wrongKindNonLeaf.writeUint32(listMsg.payload.length);
    wrongKindNonLeaf.writeUint32(28);
    wrongKindNonLeaf.writeUint32(2);
    const rootBlock = wrongKindNonLeaf.writeIndexBlock(2, 2, 8);
    const arrBlock = wrongKindNonLeaf.writeIndexBlock(1, 2, 4);
    const listView = Value_List.view(listMsg.payload);
    const field1 = listView.field(1)!;
    const fieldStart = field1.byteOffset - listMsg.payload.byteOffset;
    wrongKindNonLeaf.patchIndexWord(rootBlock + 9, fieldStart);
    wrongKindNonLeaf.patchIndexWord(rootBlock + 13, arrBlock - (rootBlock + 13));
    wrongKindNonLeaf.patchIndexWord(rootBlock + 17, fieldStart + field1.byteLength);
    wrongKindNonLeaf.patchIndexWord(arrBlock + 9, fieldStart + 4);
    wrongKindNonLeaf.patchIndexWord(arrBlock + 13, fieldStart + field1.byteLength);
    expect(() => Value_List.view(listMsg.payload, { index: wrongKindNonLeaf.toArray() })).toThrow("malformed");

    // Supplying kind=2 for a leaf array (string[]).
    const leafPayload = strings(["hello"]);
    const badLeafArr = new BebopWriter();
    badLeafArr.writeUint128(77n);
    badLeafArr.writeUint32(leafPayload.length);
    badLeafArr.writeUint32(28);
    badLeafArr.writeUint32(1);
    const leafBlock = badLeafArr.writeIndexBlock(2, 2, 8);
    badLeafArr.patchIndexWord(leafBlock + 9, 4);
    badLeafArr.patchIndexWord(leafBlock + 17, leafPayload.length);
    expect(() => {
      const r = BebopViewReader.indexed(leafPayload, { index: badLeafArr.toArray() }, 77n);
      r.readArrayView((item) => item.readStringView());
      r.finishIndexed();
    }).toThrow("malformed");

    // 9. MapEntries (kind=3) rejects viewIndexNone child and corrupted sentinel.
    const mapMsg = Value_Map.encode(
      { fields: new Map([["a", { kind: "bool", value: { value: true } }]]) },
      { index: true },
    );
    expect(Value_Map.view(mapMsg.payload, { index: mapMsg.index }).fields?.get("a")?.kind).toBe("bool");
    // Root msg block: 28..53 (25 bytes). MapEntries block starts at 53: header 9 bytes, row 0 at 62 (key=62, val=66, child=70), sentinel at 74 (end=74, unused=78, unused=82).
    const missingMapChild = mapMsg.index.slice();
    new DataView(missingMapChild.buffer).setUint32(70, viewIndexNone, true);
    expect(() => Value_Map.view(mapMsg.payload, { index: missingMapChild })).toThrow("malformed");

    const badMapSentinel = mapMsg.index.slice();
    new DataView(badMapSentinel.buffer).setUint32(78, 0, true);
    expect(() => Value_Map.view(mapMsg.payload, { index: badMapSentinel })).toThrow("malformed");

    // 10. Reject payload.length >= viewIndexNone.
    const fakeHugePayload = new Uint8Array(0);
    Object.defineProperty(fakeHugePayload, "length", { value: viewIndexNone });
    expect(() => BebopViewReader.indexed(fakeHugePayload, { index: emptyHeader(1n, viewIndexNone) }, 1n))
      .toThrow("malformed");

    // 11. Struct fields: missing child on non-leaf field, bogus child on leaf field, and corrupted sentinel.
    // ViewIndex struct has 4 fields: schemaId(0,leaf), payloadSize(1,leaf), rootBlockOffset(2,leaf), blocks(3,child).
    // Root Records(5) block: header at 28..37; rows at 37, 45, 53, 61, sentinel at 69 (offset 69, child 73).
    const missingStructChild = structVal.index.slice();
    new DataView(missingStructChild.buffer).setUint32(65, viewIndexNone, true);
    expect(() => ViewIndex.view(structVal.payload, { index: missingStructChild })).toThrow("malformed");

    const bogusLeafStructChild = new BebopWriter();
    bogusLeafStructChild.writeBytes(structVal.index);
    const structDummy = structVal.index.length;
    bogusLeafStructChild.writeIndexBlock(1, 1, 4);
    bogusLeafStructChild.patchIndexWord(24, 3);
    bogusLeafStructChild.patchIndexWord(41, structDummy - 41); // field 0 (schemaId, leaf) child link
    expect(() => ViewIndex.view(structVal.payload, { index: bogusLeafStructChild.toArray() })).toThrow("malformed");

    const badStructSentinelOffset = structVal.index.slice();
    new DataView(badStructSentinelOffset.buffer).setUint32(69, structVal.payload.length - 1, true);
    expect(() => ViewIndex.view(structVal.payload, { index: badStructSentinelOffset })).toThrow("malformed");

    const badStructSentinelChild = structVal.index.slice();
    new DataView(badStructSentinelChild.buffer).setUint32(73, 12, true);
    expect(() => ViewIndex.view(structVal.payload, { index: badStructSentinelChild })).toThrow("malformed");

    // 12. Records array (kind=2): missing element child, corrupted sentinel child, swapped/duplicate child blocks.
    const twoList = Value_List.encode(
      { values: [{ kind: "bool", value: { value: true } }, { kind: "bool", value: { value: false } }] },
      { index: true },
    );
    expect(Value_List.view(twoList.payload, { index: twoList.index }).values?.length).toBe(2);
    // Root Value_List msg block: 28..53 (25 bytes).
    // Array Records(3) block starts at 53: header 53..62; row 0 at 62 (child at 66), row 1 at 70 (child at 74), sentinel at 78 (child at 82).
    const missingArrayElemChild = twoList.index.slice();
    new DataView(missingArrayElemChild.buffer).setUint32(66, viewIndexNone, true);
    expect(() => Value_List.view(twoList.payload, { index: missingArrayElemChild })).toThrow("malformed");

    const badArraySentinelChild = twoList.index.slice();
    new DataView(badArraySentinelChild.buffer).setUint32(82, 8, true);
    expect(() => Value_List.view(twoList.payload, { index: badArraySentinelChild })).toThrow("malformed");

    // Point row 0 to row 1's child block and row 1 to row 0's child block (out-of-order depth-first!).
    const twoListDv = new DataView(twoList.index.buffer, twoList.index.byteOffset, twoList.index.byteLength);
    const child0 = 66 + twoListDv.getUint32(66, true);
    const child1 = 74 + twoListDv.getUint32(74, true);
    const swappedChildren = twoList.index.slice();
    const swappedDv = new DataView(swappedChildren.buffer);
    swappedDv.setUint32(66, child1 - 66, true);
    swappedDv.setUint32(74, child0 - 74, true);
    expect(() => Value_List.view(twoList.payload, { index: swappedChildren })).toThrow("malformed");

    // Duplicate child block: both row 0 and row 1 point to child0.
    const dupChildren = twoList.index.slice();
    new DataView(dupChildren.buffer).setUint32(74, child0 - 74, true);
    expect(() => Value_List.view(twoList.payload, { index: dupChildren })).toThrow("malformed");

    // 13. Fixed-element-size array rejects non-viewIndexNone root block.
    const fixedArrBytes = new BebopWriter();
    fixedArrBytes.writeUint32(2);
    fixedArrBytes.writeUint32(10);
    fixedArrBytes.writeUint32(20);
    const fixedArrPayload = fixedArrBytes.toArray();
    const badFixedArrIndex = new BebopWriter();
    badFixedArrIndex.writeUint128(88n);
    badFixedArrIndex.writeUint32(fixedArrPayload.length);
    badFixedArrIndex.writeUint32(28);
    badFixedArrIndex.writeUint32(1);
    const faBlock = badFixedArrIndex.writeIndexBlock(1, 3, 4);
    badFixedArrIndex.patchIndexWord(faBlock + 9, 4);
    badFixedArrIndex.patchIndexWord(faBlock + 13, 8);
    badFixedArrIndex.patchIndexWord(faBlock + 17, 12);
    expect(() => {
      const r = BebopViewReader.indexed(fixedArrPayload, { index: badFixedArrIndex.toArray() }, 88n);
      r.readArrayView((item) => item.readUint32(), 4);
      r.finishIndexed();
    }).toThrow("malformed");
  });

  test("handles lone-surrogate map key lookups consistently across all MapView modes", () => {
    const input = new Map<string, number>([
      ["\ufffd", 11],
      ["x\ufffdy", 22],
      ["plain", 33],
    ]);
    const payload = new BebopWriter();
    const metadata = new BebopWriter();
    const id = 99n;
    const index = new BebopIndexWriter(payload, metadata, id);
    index.finish(index.map(input, "string", (key) => payload.writeString(key), (value) => {
      payload.writeUint32(value);
      return viewIndexNone;
    }, true));
    const bytes = payload.toArrayView();
    const indexBytes = metadata.toArrayView();

    const modes = [
      undefined,
      { mapLookup: "hash" as const },
      { index: indexBytes },
      { index: indexBytes, indexValidation: "trusted" as const },
      { index: indexBytes, mapLookup: "hash" as const },
      { index: indexBytes, indexValidation: "trusted" as const, mapLookup: "hash" as const },
    ];
    for (const options of modes) {
      const reader = BebopViewReader.indexed(bytes, options, id);
      const view = reader.readMapView(
        (k) => k.readStringView(),
        (v) => v.readUint32(),
        (k) => k.skipString(),
        (v) => { v.skip(4); },
        { leafValues: true, stringKeys: true, valueSize: 4, readValue: readUint32At },
      );
      reader.finishIndexed();
      expect(view.get("\ud800")).toBe(11);
      expect(view.has("\ud800")).toBe(true);
      expect(view.get("\udc00")).toBe(11);
      expect(view.has("\udc00")).toBe(true);
      expect(view.get("x\ud800y")).toBe(22);
      expect(view.has("x\ud800y")).toBe(true);
      expect(view.get("x\udc00y")).toBe(22);
      expect(view.has("x\udc00y")).toBe(true);
      expect(view.get("missing\ud800")).toBeUndefined();
      expect(view.has("missing\ud800")).toBe(false);
    }
  });

  test("uses direct scalar fast paths for non-fenced scalar/UUID maps and arrays, and guards float16", () => {
    const id = 101n;
    // Map<int64, float64>
    const int64Map = new Map<bigint, number>([[10n, 1.5], [-5n, -2.5], [1000n, 3.25]]);
    const payload = new BebopWriter();
    const metadata = new BebopWriter();
    const writer = new BebopIndexWriter(payload, metadata, id);
    writer.finish(writer.map(int64Map, "scalar", (k) => payload.writeInt64(k), (v) => {
      payload.writeFloat64(v);
      return viewIndexNone;
    }, true));
    for (const options of [
      undefined,
      { mapLookup: "hash" as const },
      { index: metadata.toArrayView() },
      { index: metadata.toArrayView(), indexValidation: "trusted" as const },
      { index: metadata.toArrayView(), mapLookup: "hash" as const },
      { index: metadata.toArrayView(), indexValidation: "trusted" as const, mapLookup: "hash" as const },
    ]) {
      const reader = BebopViewReader.indexed(payload.toArrayView(), options, id);
      const view = reader.readMapView(
        (k) => k.readInt64(), (v) => v.readFloat64(),
        (k) => k.skip(8), (v) => v.skip(8),
        { leafValues: true, stringKeys: false, readKey: readInt64At, valueSize: 8, readValue: readFloat64At },
      );
      reader.finishIndexed();
      expect(view.get(-5n)).toBe(-2.5);
      expect(view.get(10n)).toBe(1.5);
      expect(view.get(1000n)).toBe(3.25);
      expect(view.get(0n)).toBeUndefined();
      expect(view.has(10n)).toBe(true);
      expect(view.has(99n)).toBe(false);
      expect([...view]).toEqual([[-5n, -2.5], [10n, 1.5], [1000n, 3.25]]);
    }

    // Map<uuid, uint32>
    const u1 = "00112233-4455-6677-8899-aabbccddeeff";
    const u2 = "ffeeddcc-bbaa-9988-7766-554433221100";
    const uuidMap = new Map<string, number>([[u2.toUpperCase(), 2], [u1, 1]]);
    const uPayload = new BebopWriter();
    const uMeta = new BebopWriter();
    const uWriter = new BebopIndexWriter(uPayload, uMeta, id);
    uWriter.finish(uWriter.map(uuidMap, "uuid", (k) => BebopUUID.writeInto(uPayload, k), (v) => {
      uPayload.writeUint32(v);
      return viewIndexNone;
    }, true));
    for (const options of [
      { index: uMeta.toArrayView() },
      { index: uMeta.toArrayView(), indexValidation: "trusted" as const, mapLookup: "hash" as const },
    ]) {
      const reader = BebopViewReader.indexed(uPayload.toArrayView(), options, id);
      const view = reader.readMapView(
        (k) => k.readUUID(), (v) => v.readUint32(),
        (k) => k.skip(16), (v) => v.skip(4),
        { leafValues: true, stringKeys: false, uuidKeys: true, readKey: readUUIDAt, valueSize: 4, readValue: readUint32At },
      );
      reader.finishIndexed();
      expect(view.get(u1.toUpperCase())).toBe(1);
      expect(view.get(u2)).toBe(2);
      expect(view.get("not-a-uuid")).toBeUndefined();
      expect(view.has("00000000-0000-0000-0000-000000000000")).toBe(false);
    }

    // Direct scalar ArrayView fast path.
    const arrWriter = new BebopWriter();
    arrWriter.writeUint32(3);
    arrWriter.writeUint32(10);
    arrWriter.writeUint32(20);
    arrWriter.writeUint32(30);
    const arrView = new BebopViewReader(arrWriter.toArray()).readArrayView(
      (r) => r.readUint32(), 4, undefined, false, readUint32At,
    );
    expect(arrView.get(0)).toBe(10);
    expect(arrView.at(-1)).toBe(30);
    expect([...arrView]).toEqual([10, 20, 30]);

    // Guarded readFloat16At throws BebopRuntimeError if DataView lacks getFloat16.
    const fakeView = new DataView(new ArrayBuffer(2));
    Object.defineProperty(fakeView, "getFloat16", { value: undefined });
    expect(() => readFloat16At(fakeView, 0)).toThrow(BebopRuntimeError);

    // Generated encode overload typing checks.
    const flag = Math.random() > 2;
    const maybeIndexed: { readonly index: true } | undefined = flag ? { index: true } : undefined;
    expectTypeOf(Value_Bool.encode({ value: true })).toEqualTypeOf<Uint8Array>();
    expectTypeOf(Value_Bool.encode({ value: true }, undefined)).toEqualTypeOf<Uint8Array>();
    expectTypeOf(Value_Bool.encode({ value: true }, { index: false })).toEqualTypeOf<Uint8Array>();
    expectTypeOf(Value_Bool.encode({ value: true }, { index: true })).toEqualTypeOf<BebopIndexedEncoding>();
    expectTypeOf(Value_Bool.encode({ value: true }, { index: flag })).toEqualTypeOf<Uint8Array | BebopIndexedEncoding>();
    expectTypeOf(Value_Bool.encode({ value: true }, maybeIndexed)).toEqualTypeOf<Uint8Array | BebopIndexedEncoding>();

    // Unindexed MessageView does not retain _indexReader.
    const plainMsgView = Value_Bool.view(Value_Bool.encode({ value: true }));
    expect(Reflect.get(plainMsgView, "_indexReader")).toBeUndefined();
  });

  test("uses skipKey in MapView.portableValue for kind=1 non-scalar leaf values", () => {
    const id = 102n;
    const u1 = "00112233-4455-6677-8899-aabbccddeeff";
    const u2 = "ffeeddcc-bbaa-9988-7766-554433221100";

    // UUID -> string (leaf value, no fixed valueSize / readValue)
    const uPayload = new BebopWriter();
    const uMeta = new BebopWriter();
    const uWriter = new BebopIndexWriter(uPayload, uMeta, id);
    uWriter.finish(uWriter.map(new Map([[u2, "beta"], [u1, "alpha"]]), "uuid", (k) => BebopUUID.writeInto(uPayload, k), (v) => {
      uPayload.writeString(v);
      return viewIndexNone;
    }, true));

    let decodeKeyCalls = 0;
    let skipKeyCalls = 0;
    const uReader = BebopViewReader.indexed(uPayload.toArrayView(), {
      index: uMeta.toArrayView(),
      indexValidation: "trusted",
    }, id);
    const uView = uReader.readMapView(
      (k) => { decodeKeyCalls++; return k.readUUID(); },
      (v) => v.readStringView(),
      (k) => { skipKeyCalls++; k.skip(16); },
      (v) => v.skipString(),
      { leafValues: true, stringKeys: false, uuidKeys: true, readKey: readUUIDAt },
    );
    uReader.finishIndexed();
    expect(uView.get(u1)?.string).toBe("alpha");
    expect(uView.get(u2.toUpperCase())?.string).toBe("beta");
    expect(decodeKeyCalls).toBe(0);
    expect(skipKeyCalls).toBe(2);

    // int64 -> string (leaf value, no fixed valueSize / readValue)
    const iPayload = new BebopWriter();
    const iMeta = new BebopWriter();
    const iWriter = new BebopIndexWriter(iPayload, iMeta, id);
    iWriter.finish(iWriter.map(new Map([[10n, "ten"], [-5n, "neg"]]), "scalar", (k) => iPayload.writeInt64(k), (v) => {
      iPayload.writeString(v);
      return viewIndexNone;
    }, true));

    decodeKeyCalls = 0;
    skipKeyCalls = 0;
    const iReader = BebopViewReader.indexed(iPayload.toArrayView(), {
      index: iMeta.toArrayView(),
      indexValidation: "trusted",
    }, id);
    const iView = iReader.readMapView(
      (k) => { decodeKeyCalls++; return k.readInt64(); },
      (v) => v.readStringView(),
      (k) => { skipKeyCalls++; k.skip(8); },
      (v) => v.skipString(),
      { leafValues: true, stringKeys: false, readKey: readInt64At },
    );
    iReader.finishIndexed();
    expect(iView.get(-5n)?.string).toBe("neg");
    expect(iView.get(10n)?.string).toBe("ten");
    expect(decodeKeyCalls).toBe(0);
    expect(skipKeyCalls).toBe(2);
  });

  test("handles non-zero byteOffset slices on payload and index across MapView, ArrayView, and MessageView", () => {
    const sliceWithOffset = (bytes: Uint8Array, prefix: number, suffix = 11): Uint8Array => {
      const backing = new Uint8Array(prefix + bytes.byteLength + suffix);
      backing.fill(0xa5);
      backing.set(bytes, prefix);
      const sliced = backing.subarray(prefix, prefix + bytes.byteLength);
      expect(sliced.byteOffset).toBe(prefix);
      return sliced;
    };

    const id = 103n;

    // 1. Fenced MapView (int32 -> uint32) with non-zero offsets on payload and index.
    const fencedValues = new Map<number, number>();
    for (let k = -11; k <= 21; k += 2) fencedValues.set(k, 1000 + k);
    const fencedPayloadW = new BebopWriter();
    const fencedIndexW = new BebopWriter();
    const fencedIndex = new BebopIndexWriter(fencedPayloadW, fencedIndexW, id);
    fencedIndex.finish(fencedIndex.map(fencedValues, "scalar", (k) => fencedPayloadW.writeInt32(k), (v) => {
      fencedPayloadW.writeUint32(v);
      return viewIndexNone;
    }, true, true));
    const fencedPayload = sliceWithOffset(fencedPayloadW.toArray(), 13);
    const fencedMeta = sliceWithOffset(fencedIndexW.toArray(), 19);
    for (const options of [
      { index: fencedMeta },
      { index: fencedMeta, indexValidation: "trusted" as const },
      { index: fencedMeta, mapLookup: "hash" as const },
      { index: fencedMeta, indexValidation: "trusted" as const, mapLookup: "hash" as const },
    ]) {
      const reader = BebopViewReader.indexed(fencedPayload, options, id);
      const map = reader.readMapView(
        (k) => k.readInt32(), (v) => v.readUint32(),
        (k) => k.skip(4), (v) => v.skip(4),
        {
          leafValues: true, stringKeys: false, valueSize: 4, readValue: readUint32At,
          fences: { signed: true, stride: 8, readScalar: readUint32At },
        },
      );
      reader.finishIndexed();
      expect(map.get(-11)).toBe(989);
      expect(map.get(5)).toBe(1005);
      expect(map.get(21)).toBe(1021);
      expect(map.get(0)).toBeUndefined();
      expect([...map]).toEqual([...fencedValues.entries()].sort((a, b) => a[0] - b[0]));
    }

    // 2. String MapView (kind=1 leaf AND plain hash) with non-zero offsets.
    const strValues = new Map<string, number>([["zeta", 3], ["alpha", 1], ["prefix-long-key", 2]]);
    const strPayloadW = new BebopWriter();
    const strIndexW = new BebopWriter();
    const strIndex = new BebopIndexWriter(strPayloadW, strIndexW, id);
    strIndex.finish(strIndex.map(strValues, "string", (k) => strPayloadW.writeString(k), (v) => {
      strPayloadW.writeUint32(v);
      return viewIndexNone;
    }, true));
    const strPayload = sliceWithOffset(strPayloadW.toArray(), 7);
    const strMeta = sliceWithOffset(strIndexW.toArray(), 23);
    for (const options of [
      undefined,
      { mapLookup: "hash" as const },
      { index: strMeta },
      { index: strMeta, indexValidation: "trusted" as const },
      { index: strMeta, mapLookup: "hash" as const },
      { index: strMeta, indexValidation: "trusted" as const, mapLookup: "hash" as const },
    ]) {
      const reader = BebopViewReader.indexed(strPayload, options, id);
      const map = reader.readMapView(
        (k) => k.readStringView(), (v) => v.readUint32(),
        (k) => k.skipString(), (v) => v.skip(4),
        { leafValues: true, stringKeys: true, valueSize: 4, readValue: readUint32At },
      );
      reader.finishIndexed();
      expect(map.get("alpha")).toBe(1);
      expect(map.get("prefix-long-key")).toBe(2);
      expect(map.get("zeta")).toBe(3);
      expect(map.get("missing")).toBeUndefined();
    }

    // 3. UUID MapView (scalar value + variable leaf value) with non-zero offsets.
    const u1 = "00112233-4455-6677-8899-aabbccddeeff";
    const u2 = "8899aabb-ccdd-eeff-0011-223344556677";
    const uuidPayloadW = new BebopWriter();
    const uuidIndexW = new BebopWriter();
    const uuidIndex = new BebopIndexWriter(uuidPayloadW, uuidIndexW, id);
    uuidIndex.finish(uuidIndex.map(new Map([[u2, "two"], [u1, "one"]]), "uuid", (k) => BebopUUID.writeInto(uuidPayloadW, k), (v) => {
      uuidPayloadW.writeString(v);
      return viewIndexNone;
    }, true));
    const uuidPayload = sliceWithOffset(uuidPayloadW.toArray(), 17);
    const uuidMeta = sliceWithOffset(uuidIndexW.toArray(), 9);
    for (const options of [
      undefined,
      { mapLookup: "hash" as const },
      { index: uuidMeta },
      { index: uuidMeta, indexValidation: "trusted" as const },
      { index: uuidMeta, indexValidation: "trusted" as const, mapLookup: "hash" as const },
    ]) {
      const reader = BebopViewReader.indexed(uuidPayload, options, id);
      const map = reader.readMapView(
        (k) => k.readUUID(), (v) => v.readStringView(),
        (k) => k.skip(16), (v) => v.skipString(),
        { leafValues: true, stringKeys: false, uuidKeys: true, readKey: readUUIDAt },
      );
      reader.finishIndexed();
      expect(map.get(u1.toUpperCase())?.string).toBe("one");
      expect(map.get(u2)?.string).toBe("two");
      expect(map.get("ffffffff-ffff-ffff-ffff-ffffffffffff")).toBeUndefined();
    }

    // 4. Scalar MapView (int64 -> float64) with non-zero offsets.
    const scalarPayloadW = new BebopWriter();
    const scalarIndexW = new BebopWriter();
    const scalarIndex = new BebopIndexWriter(scalarPayloadW, scalarIndexW, id);
    scalarIndex.finish(scalarIndex.map(new Map([[42n, 4.5], [-9n, -1.25], [100n, 9.75]]), "scalar", (k) => scalarPayloadW.writeInt64(k), (v) => {
      scalarPayloadW.writeFloat64(v);
      return viewIndexNone;
    }, true));
    const scalarPayload = sliceWithOffset(scalarPayloadW.toArray(), 11);
    const scalarMeta = sliceWithOffset(scalarIndexW.toArray(), 5);
    for (const options of [
      undefined,
      { mapLookup: "hash" as const },
      { index: scalarMeta },
      { index: scalarMeta, indexValidation: "trusted" as const },
      { index: scalarMeta, indexValidation: "trusted" as const, mapLookup: "hash" as const },
    ]) {
      const reader = BebopViewReader.indexed(scalarPayload, options, id);
      const map = reader.readMapView(
        (k) => k.readInt64(), (v) => v.readFloat64(),
        (k) => k.skip(8), (v) => v.skip(8),
        { leafValues: true, stringKeys: false, readKey: readInt64At, valueSize: 8, readValue: readFloat64At },
      );
      reader.finishIndexed();
      expect(map.get(-9n)).toBe(-1.25);
      expect(map.get(42n)).toBe(4.5);
      expect(map.get(100n)).toBe(9.75);
      expect(map.get(0n)).toBeUndefined();
      expect([...map]).toEqual([[-9n, -1.25], [42n, 4.5], [100n, 9.75]]);
    }

    // 5. Nested plain hash MapView (scalar readValue + nested map) on non-zero byteOffset slice.
    const nestedPlainW = new BebopWriter();
    nestedPlainW.writeUint32(1);
    nestedPlainW.writeString("bucket");
    nestedPlainW.writeUint32(2);
    nestedPlainW.writeString("k1");
    nestedPlainW.writeUint32(77);
    nestedPlainW.writeString("k2");
    nestedPlainW.writeUint32(88);
    const nestedPlainPayload = sliceWithOffset(nestedPlainW.toArray(), 15);
    const nestedReader = BebopViewReader.indexed(nestedPlainPayload, { mapLookup: "hash" }, id);
    const nestedMap = nestedReader.readMapView(
      (k) => k.readStringView(),
      (v) => v.readMapView(
        (ik) => ik.readStringView(), (iv) => iv.readUint32(),
        (ik) => ik.skipString(), (iv) => iv.skip(4),
        { leafValues: true, stringKeys: true, valueSize: 4, readValue: readUint32At },
      ),
    );
    nestedReader.finishIndexed();
    expect(nestedMap.get("bucket")?.get("k1")).toBe(77);
    expect(nestedMap.get("bucket")?.get("k2")).toBe(88);
    expect(nestedMap.get("bucket")?.has("k3")).toBe(false);

    // 6. ArrayView scalar fast paths (dynamic + fixed) on non-zero byteOffset slices.
    const arrW = new BebopWriter();
    arrW.writeUint32(3);
    arrW.writeUint32(101);
    arrW.writeUint32(202);
    arrW.writeUint32(303);
    arrW.writeFloat64(-1.5);
    arrW.writeFloat64(2.25);
    const arrPayload = sliceWithOffset(arrW.toArray(), 13);
    const arrReader = new BebopViewReader(arrPayload);
    const dynArr = arrReader.readArrayView((r) => r.readUint32(), 4, undefined, false, readUint32At);
    const fixArr = arrReader.readFixedArrayView(2, (r) => r.readFloat64(), 8, undefined, false, readFloat64At);
    arrReader.finish();
    expect(dynArr.get(0)).toBe(101);
    expect(dynArr.at(-1)).toBe(303);
    expect([...dynArr]).toEqual([101, 202, 303]);
    expect(fixArr.get(0)).toBe(-1.5);
    expect(fixArr.get(1)).toBe(2.25);
    expect([...fixArr]).toEqual([-1.5, 2.25]);

    // 7. MessageView (direct + generated Value_Map with non-leaf kind=3 map + Value_List) on non-zero offsets.
    const msgEncoded = Value_Map.encode({
      fields: new Map([
        ["name", { kind: "string", value: { value: "bebop" } }],
        ["items", { kind: "list", value: { values: [{ kind: "bool", value: { value: true } }, { kind: "null", value: {} }] } }],
      ]),
    }, { index: true });
    const msgPayload = sliceWithOffset(msgEncoded.payload, 21);
    const msgMeta = sliceWithOffset(msgEncoded.index, 17);

    const directMsg = new BebopMessageView(msgPayload);
    expect(directMsg.field(1)).toBeDefined();

    for (const options of [
      undefined,
      { mapLookup: "hash" as const },
      { index: msgMeta },
      { index: msgMeta, indexValidation: "trusted" as const },
      { index: msgMeta, mapLookup: "hash" as const },
      { index: msgMeta, indexValidation: "trusted" as const, mapLookup: "hash" as const },
    ]) {
      const msgView = Value_Map.view(msgPayload, options);
      const nameVal = msgView.fields?.get("name");
      expect(nameVal?.kind).toBe("string");
      if (nameVal?.kind === "string") expect(nameVal.value.value?.string).toBe("bebop");
      const itemsVal = msgView.fields?.get("items");
      expect(itemsVal?.kind).toBe("list");
      if (itemsVal?.kind === "list") {
        expect(itemsVal.value.values?.length).toBe(2);
        const firstItem = itemsVal.value.values?.get(0);
        expect(firstItem?.kind).toBe("bool");
        if (firstItem?.kind === "bool") expect(firstItem.value.value).toBe(true);
        expect(itemsVal.value.values?.get(1)?.kind).toBe("null");
      }
      expect(msgView.fields?.get("absent")).toBeUndefined();
    }
  });
});
