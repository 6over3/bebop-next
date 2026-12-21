import Foundation
import Synchronization
import Testing

@testable import SwiftBebop

private final class DecodeCounter: Sendable {
    private let value = Mutex(0)

    func increment() {
        value.withLock { $0 += 1 }
    }

    func reset() {
        value.withLock { $0 = 0 }
    }

    var count: Int {
        value.withLock { $0 }
    }
}

@Test func arrayViewIndexDecodesOnlyTheRequestedElement() throws {
    var writer = BebopWriter()
    writer.writeUInt32(256)
    for index in 0..<256 {
        writer.writeString("value-\(index)")
    }
    let bytes = writer.toBytes()
    let counter = DecodeCounter()
    var reader = BebopViewReader(BebopView(bytes))
    let view = try reader.readArrayView { reader in
        counter.increment()
        return try reader.readStringView()
    }
    counter.reset()
    #expect(view[200].string == "value-200")
    #expect(counter.count == 201)

    var offsets: [Int] = []
    offsets.reserveCapacity(view.count + 1)
    counter.reset()
    let indexed = try view.index(into: &offsets)
    #expect(counter.count == 256)
    #expect(offsets.first == 4)
    #expect(offsets.last == bytes.count)
    counter.reset()
    for index in (0..<256).reversed() {
        #expect(indexed[index].string == "value-\(index)")
    }
    #expect(counter.count == 256)
    offsets.removeAll()
    #expect(indexed[100].string == "value-100")
    #expect(indexed.map(\.string) == view.map(\.string))
}

@Test func arrayViewValidationDoesNotMaterializeElements() throws {
    var writer = BebopWriter()
    writer.writeUInt32(2)
    writer.writeString("first")
    writer.writeString("second")
    let counter = DecodeCounter()
    let validate: @Sendable (inout BebopViewReader) throws -> Void = {
        let _: BebopStringView = try $0.readStringView()
    }
    let decode: @Sendable (inout BebopViewReader) throws -> BebopStringView = {
        counter.increment()
        return try $0.readStringView()
    }

    var bytes = writer.toBytes()
    var reader = BebopViewReader(BebopView(bytes))
    let array = try reader.readArrayView(validating: validate, decode)
    #expect(counter.count == 0)
    #expect(array[1].string == "second")
    #expect(counter.count == 1)
    var offsets: [Int] = []
    let indexed = try array.index(into: &offsets)
    #expect(counter.count == 1)
    #expect(indexed[1].string == "second")

    bytes[bytes.count - 2] = 0xff
    var invalid = BebopViewReader(BebopView(bytes))
    #expect(throws: BebopDecodingError.invalidUTF8) {
        try invalid.readArrayView(validating: validate, decode)
    }
    #expect(counter.count == 2)
}

@Test func fixedAndEmptyArrayIndexesPreserveTheirBounds() throws {
    var writer = BebopWriter()
    writer.writeString("first")
    writer.writeString("second")
    var reader = BebopViewReader(BebopView(writer.toBytes()))
    let fixed = try reader.readFixedArrayView(count: 2) { try $0.readStringView() }
    var offsets: [Int] = []
    let indexed = try fixed.index(into: &offsets)
    #expect(offsets.first == 0)
    #expect(indexed[1].string == "second")

    var emptyReader = BebopViewReader(BebopView([0, 0, 0, 0]))
    let empty = try emptyReader.readArrayView { try $0.readStringView() }
    #expect(try empty.index(into: &offsets).isEmpty)
    #expect(offsets == [4])

    var scalarReader = BebopViewReader(BebopView([1, 0, 0, 0, 42]))
    let scalar = try scalarReader.readContiguousArrayView(elementSize: 1) { try $0.readByte() }
    #expect(try scalar.index(into: &offsets)[0] == 42)
    #expect(offsets == [4])
}

private func stringMap(
    _ pairs: [(String, UInt32)]
) throws -> (payload: [UInt8], index: [UInt8]) {
    var payload = BebopWriter()
    var index = BebopWriter()
    var state = BebopIndexEncoding(payloadStart: 0, indexStart: 0)
    index.writeUInt128(29)
    index.writeUInt32(0)
    index.writeUInt32(BebopIndexEncoding.none)
    index.writeUInt32(0)
    payload.writeMapLength(UInt32(pairs.count))
    let root = try state.reserve(.offsets, count: pairs.count + 1, in: &index)
    for (row, entry) in pairs.enumerated() {
        state.word(root, row: row, member: 0, value: try state.position(payload.position), in: &index)
        payload.writeString(entry.0)
        payload.writeUInt32(entry.1)
    }
    state.word(root, row: pairs.count, member: 0, value: try state.position(payload.position), in: &index)
    try state.finish(payload: payload.position, index: &index, root: root.offset)
    return (payload.toBytes(), index.toBytes())
}

@Test func mapKeyOrderUsesUTF8Bytes() {
    let keys = ["\u{1F600}", "é", "\u{E000}", "e\u{301}", "prefix-more", "prefix", ""]
    let expected = keys.sorted { $0.utf8.lexicographicallyPrecedes($1.utf8) }
    let actual = keys.sorted(by: BebopIndexEncoding._utf8Less)
    #expect(actual.map { Array($0.utf8) } == expected.map { Array($0.utf8) })
}

@Test func mapLookupsBorrowKeysAndPreserveByteEquality() throws {
    let bytes = try stringMap([("e\u{301}", 1), ("oak", 2), ("é", 3)])
    for validation in [BebopViewIndexInput.Validation.checked, .trusted] {
        let counter = DecodeCounter()
        var reader = try BebopViewReader(
            BebopView(bytes.payload), index: .init(bytes.index, validation: validation),
            schemaID: 29, mapLookup: .hash
        )
        let view = try reader.readMapView(
            orderedBy: (<),
            leafValues: true, key: { try $0.readStringKey() },
            value: {
                counter.increment()
                return try $0.readUInt32()
            }
        )
        try reader.finishIndexed()
        if validation == .trusted { #expect(counter.count == 0) }
        else { #expect(counter.count == 3) }
        counter.reset()
        #expect(view["e\u{301}"] == 1)
        #expect(view["é"] == 3)
        #expect(view["missing"] == nil)
        #expect(counter.count == 2)
        let key = try #require(view.first?.key)
        #expect(view[key] == 1)
    }
}

@Test func checkedHashLookupRejectsDuplicateKeys() throws {
    let bytes = try stringMap([("same", 1), ("same", 2)])
    var reader = try BebopViewReader(
        BebopView(bytes.payload), index: .init(bytes.index), schemaID: 29, mapLookup: .hash
    )
    #expect(throws: BebopIndexError.malformedIndex) {
        try reader.readMapView(
            orderedBy: (<),
            leafValues: true, key: { try $0.readStringKey() }, value: { try $0.readUInt32() }
        )
    }
}

@Test func checkedMessageIndexRejectsAnInvalidLeafOffset() throws {
    let payload = DeprecationWire(current: 42).encode()
    var index = BebopWriter()
    var state = BebopIndexEncoding(payloadStart: 0, indexStart: 0)
    index.writeUInt128(DeprecationWire.viewIndexID)
    index.writeUInt32(0)
    index.writeUInt32(BebopIndexEncoding.none)
    index.writeUInt32(0)
    let root = try state.reserve(.records, count: 5, in: &index)
    state.record(root, row: 1, offset: 5, child: BebopIndexEncoding.none, in: &index)
    state.record(root, row: 4, offset: UInt32(payload.count), child: BebopIndexEncoding.none, in: &index)
    try state.finish(payload: payload.count, index: &index, root: root.offset)

    #expect(throws: BebopIndexError.malformedIndex) {
        try DeprecationWire.View(payload, index: BebopViewIndexInput(index.toBytes()))
    }

    var rootless = BebopWriter()
    rootless.writeUInt128(DeprecationWire.viewIndexID)
    rootless.writeUInt32(UInt32(payload.count))
    rootless.writeUInt32(BebopIndexEncoding.none)
    rootless.writeUInt32(0)
    #expect(throws: BebopIndexError.malformedIndex) {
        try DeprecationWire.View(payload, index: BebopViewIndexInput(rootless.toBytes()))
    }
}

@Test func nestedMessageViewRollsBackOnFailure() throws {
    let payload = DeprecationWire(current: 42).encode()
    var reader = BebopViewReader(BebopView(payload))
    #expect(throws: BebopIndexError.malformedIndex) {
        try reader.readNestedMessageView { _ in throw BebopIndexError.malformedIndex }
    }
    #expect(reader.position == 0)
    #expect(try DeprecationWire.readView(from: &reader, nested: true).current == 42)
    #expect(reader.position == payload.count)

    var limited = BebopViewReader(BebopView(payload), limits: .init(maxDepth: 0))
    #expect(throws: BebopDecodingError.limitExceeded) {
        try DeprecationWire.readView(from: &limited, nested: true)
    }
    #expect(limited.position == 0)
}

@Test func mapValidationDoesNotMaterializeValues() throws {
    let bytes = try stringMap([("ash", 1), ("oak", 2)])
    for index in [nil, BebopViewIndexInput(bytes.index)] {
        let counter = DecodeCounter()
        var reader = try BebopViewReader(
            BebopView(bytes.payload), index: index, schemaID: 29, mapLookup: .hash
        )
        let view = try reader.readMapView(
            orderedBy: (<),
            leafValues: true, validatingValue: { try $0.skipBytes(count: 4) },
            key: { try $0.readStringKey() },
            value: {
                counter.increment()
                return try $0.readUInt32()
            }
        )
        try reader.finishIndexed()
        #expect(counter.count == 0)
        #expect(view["oak"] == 2)
        #expect(counter.count == 1)
    }
}

@Test func stringMapsUseTheSameByteEqualityInRecordsAndViews() throws {
    let composed = "é"
    let decomposed = "e\u{301}"
    let bytes = try stringMap([(decomposed, 1), ("oak", 7), (composed, 9)])
    let decoded = try bytes.payload.withUnsafeBytes { buffer in
        var reader = BebopReader(data: buffer)
        return try reader.readDynamicMap { reader in
            (BebopStringKey(try reader.readString()), try reader.readUInt32())
        }
    }
    #expect(decoded.count == 3)
    #expect(decoded[BebopStringKey(decomposed)] == 1)
    #expect(decoded[BebopStringKey(composed)] == 9)

    for index in [nil, BebopViewIndexInput(bytes.index), .init(bytes.index, validation: .trusted)] {
        for lookup in [nil, .hash] as [BebopMapLookup?] {
            var reader = try BebopViewReader(
                BebopView(bytes.payload), index: index, schemaID: 29, mapLookup: lookup
            )
            let view = try reader.readMapView(
                orderedBy: (<), leafValues: true,
                key: { try $0.readStringKey() }, value: { try $0.readUInt32() }
            )
            try reader.finishIndexed()
            #expect(view[composed] == 9)
            #expect(view[decomposed] == 1)
            #expect(view["missing"] == nil)
        }
    }
}


@Test func generatedStringMapPreservesBothWireKeys() throws {
    let composed = BebopStringKey("é")
    let decomposed = BebopStringKey("e\u{301}")
    let object = Object(fields: [
        composed: .number(.init(value: 9)), decomposed: .number(.init(value: 1)),
    ])
    let bytes = object.encode()
    let view = try Object.View(BebopView(bytes), mapLookup: .hash)
    let decoded = try view.decoded()
    #expect(decoded == object)
    #expect(decoded.fields?.count == 2)
    #expect(throws: EncodingError.self) {
        try JSONEncoder().encode(object)
    }

    let ordinary = Object(fields: ["woody": .number(.init(value: 7))])
    let json = try JSONEncoder().encode(ordinary)
    let fields = try #require((JSONSerialization.jsonObject(with: json) as? [String: Any])?["fields"])
    #expect(fields is [String: Any])
    #expect(try JSONDecoder().decode(Object.self, from: json) == ordinary)
}

// MARK: - Helpers for malformed-index & regression tests

private func encodeWithIndex<T: BebopIndexedRecord>(_ value: T) throws -> (payload: [UInt8], index: [UInt8]) {
    var payload = BebopWriter()
    var metadata = BebopWriter()
    try value.encode(to: &payload, index: &metadata)
    return (payload.toBytes(), metadata.toBytes())
}

private func readUInt32LE(_ bytes: [UInt8], at offset: Int) -> UInt32 {
    bytes.withUnsafeBytes {
        UInt32(littleEndian: $0.loadUnaligned(fromByteOffset: offset, as: UInt32.self))
    }
}

private func writeUInt32LE(_ bytes: inout [UInt8], at offset: Int, _ value: UInt32) {
    let le = value.littleEndian
    withUnsafeBytes(of: le) { raw in
        for i in 0..<4 {
            bytes[offset + i] = raw[i]
        }
    }
}

/// Returns byte offsets of every block in a valid ViewIndex buffer.
private func blockOffsets(in index: [UInt8]) -> [Int] {
    let count = Int(readUInt32LE(index, at: 24))
    var offsets: [Int] = []
    var pos = 28
    for _ in 0..<count {
        offsets.append(pos)
        let bodyLen = Int(readUInt32LE(index, at: pos))
        pos += 4 + bodyLen
    }
    return offsets
}

// MARK: - Decode limits on contiguous arrays & .trusted views

@Test func contiguousArrayViewsEnforceNestedDepthAndElementLimitsUpfront() throws {
    let leaf = FixedLeaf(a: 11, b: 22)
    let wrapper = FixedWrapper(leaf: leaf, coords: InlineArray<5, UInt32> { UInt32($0 + 1) })
    let nested = InlineArray<2, InlineArray<5, UInt32>> { r in
        InlineArray<5, UInt32> { c in UInt32(r * 10 + c) }
    }
    let record = ContiguousLimits(leaves: [leaf], wrappers: [wrapper], nestedFixed: nested)
    let wire = record.encode()
    #expect(wire.count == record.encodedSize)

    // Depth 0 rejects leaves (FixedLeaf requires depth 1).
    #expect(throws: BebopDecodingError.limitExceeded) {
        try ContiguousLimits.View(wire, limits: BebopDecodeLimits(maxCollectionElements: 100, maxDepth: 0))
    }
    // Depth 1 rejects wrappers (FixedWrapper -> FixedLeaf requires depth 2).
    #expect(throws: BebopDecodingError.limitExceeded) {
        try ContiguousLimits.View(wire, limits: BebopDecodeLimits(maxCollectionElements: 100, maxDepth: 1))
    }
    // maxCollectionElements 4 rejects inner uint32[5] upfront (instead of trapping on subscript).
    #expect(throws: BebopDecodingError.limitExceeded) {
        try ContiguousLimits.View(wire, limits: BebopDecodeLimits(maxCollectionElements: 4, maxDepth: 10))
    }
    // Exact sufficient limits succeed and subscripting/iterating works without trapping.
    let view = try ContiguousLimits.View(wire, limits: BebopDecodeLimits(maxCollectionElements: 5, maxDepth: 2))
    #expect(view.leaves[0].a == 11)
    #expect(view.wrappers[0].leaf.b == 22)
    #expect(view.wrappers[0].coords[4] == 5)
    #expect(view.nestedFixed[1][4] == 14)
    #expect(Array(view.leaves).count == 1)

    // Empty contiguous array of structs succeeds even at maxDepth == 0.
    let emptyOffsets = RecordOffsets(entries: []).encode()
    let emptyView = try RecordOffsets.View(emptyOffsets, limits: BebopDecodeLimits(maxCollectionElements: 0, maxDepth: 0))
    #expect(emptyView.entries.isEmpty)
}

@Test func trustedViewsNeverTrapOnTightDecodeLimits() throws {
    let record = TrustedLimitsRecord(
        tags: ["a", "b", "c", "d", "e"],
        nestedTags: [["x0", "x1", "x2", "x3", "x4"], ["y0", "y1", "y2", "y3", "y4"]],
        lookup: [
            "k0": ["v00", "v01", "v02"],
            "k1": ["v10", "v11", "v12"],
            "k2": ["v20", "v21", "v22"],
            "k3": ["v30", "v31", "v32", "v33", "v34"],
        ],
        child: VariableReaderField(reader: "nested-reader", other: 77)
    )
    let (payload, index) = try encodeWithIndex(record)
    let tight = BebopDecodeLimits(maxCollectionElements: 1, maxDepth: 0)

    // `.checked` enforces tight limits cleanly at open time.
    #expect(throws: BebopDecodingError.limitExceeded) {
        try TrustedLimitsRecord.View(payload, index: .init(index, validation: .checked), limits: tight)
    }

    // `.trusted` succeeds and accessing nested properties/subscripts/iterators never traps.
    let trusted = try TrustedLimitsRecord.View(payload, index: .init(index, validation: .trusted), limits: tight)
    #expect(trusted.tags.count == 5)
    #expect(trusted.tags[4].string == "e")
    #expect(trusted.tags.map(\.string) == ["a", "b", "c", "d", "e"])
    #expect(trusted.nestedTags[1][4].string == "y4")
    #expect(trusted.nestedTags.map { $0.map(\.string) } == [["x0", "x1", "x2", "x3", "x4"], ["y0", "y1", "y2", "y3", "y4"]])
    #expect(trusted.lookup["k3"]?[4].string == "v34")
    #expect(trusted.lookup[BebopStringKey("k3")]?[4].string == "v34")
    #expect(trusted.lookup.map { ($0.key.string, $0.value.count) }.count == 4)
    #expect(trusted.child.reader.string == "nested-reader")
    #expect(trusted.child.other == 77)

    // Same for a `.trusted` message view.
    let msg = IndexedEnvelopeMessage(leaf: 9, items: ["p0", "p1", "p2", "p3"], empty: EmptyMessage())
    let (msgPayload, msgIndex) = try encodeWithIndex(msg)
    #expect(throws: BebopDecodingError.limitExceeded) {
        try IndexedEnvelopeMessage.View(msgPayload, index: .init(msgIndex, validation: .checked), limits: tight)
    }
    let trustedMsg = try IndexedEnvelopeMessage.View(msgPayload, index: .init(msgIndex, validation: .trusted), limits: tight)
    let items = try #require(try trustedMsg.items)
    #expect(items[3].string == "p3")
    #expect(items.map(\.string) == ["p0", "p1", "p2", "p3"])

    // Same for `.trusted` union views (fixed, variable struct, and nested collection/map branches).
    let choice = IndexedChoice.variable(VariableReaderField(reader: "union-reader", other: 99))
    let (choicePayload, choiceIndex) = try encodeWithIndex(choice)
    #expect(throws: BebopDecodingError.limitExceeded) {
        try IndexedChoice.View(choicePayload, index: .init(choiceIndex, validation: .checked), limits: tight)
    }
    let trustedChoice = try IndexedChoice.View(choicePayload, index: .init(choiceIndex, validation: .trusted), limits: tight)
    guard case .variable(let branch) = trustedChoice.value else {
        Issue.record("Expected variable branch in trusted union view")
        return
    }
    #expect(branch.reader.string == "union-reader")
    #expect(branch.other == 99)

    let jsonUnion = Value.map(.init(fields: [
        "a": .list(.init(values: [.number(.init(value: 1)), .number(.init(value: 2)), .number(.init(value: 3))])),
        "b": .number(.init(value: 42)),
    ]))
    let (jsonPayload, jsonIndex) = try encodeWithIndex(jsonUnion)
    #expect(throws: BebopDecodingError.limitExceeded) {
        try Value.View(jsonPayload, index: .init(jsonIndex, validation: .checked), mapLookup: .hash, limits: tight)
    }
    let trustedJson = try Value.View(jsonPayload, index: .init(jsonIndex, validation: .trusted), mapLookup: .hash, limits: tight)
    guard case .map(let mapView) = trustedJson.value,
          let fields = try mapView.fields,
          let aVal = fields["a"],
          case .list(let listView) = aVal.value,
          let listValues = try listView.values,
          case .number(let third) = listValues[2].value
    else {
        Issue.record("Expected nested map/list/number in trusted Value union view")
        return
    }
    #expect(listValues.count == 3)
    #expect(try third.value == 3)
}

// MARK: - C/C++-parity .checked ViewIndex validation tests

@Test func checkedIndexValidatesHeaderRootPresenceAndTrailingBytes() throws {
    // 1. Fixed-size struct (non-empty and 0-field) requires root == 0xffffffff, blockCount == 0, length == 28.
    let leaf = FixedLeaf(a: 1, b: 2)
    let (leafPayload, leafIndex) = try encodeWithIndex(leaf)
    #expect(leafIndex.count == 28)
    let leafView = try FixedLeaf.View(leafPayload, index: .init(leafIndex))
    #expect(leafView.a == 1 && leafView.b == 2)

    // Fixed-size struct with non-0xffffffff root block must be rejected.
    var badLeafIndex = leafIndex
    writeUInt32LE(&badLeafIndex, at: 20, 28)
    writeUInt32LE(&badLeafIndex, at: 24, 1)
    badLeafIndex += [5, 0, 0, 0, 1, 0, 0, 0, 0] // dummy Offsets(0) block
    #expect(throws: BebopIndexError.malformedIndex) {
        try FixedLeaf.View(leafPayload, index: .init(badLeafIndex))
    }

    // Zero-field struct (ZeroStruct & built-in Null) accepts rootless 28-byte index, rejects rooted index.
    let (zeroPayload, zeroIndex) = try encodeWithIndex(ZeroStruct())
    #expect(zeroIndex.count == 28)
    _ = try ZeroStruct.View(zeroPayload, index: .init(zeroIndex))
    var badZeroIndex = zeroIndex
    writeUInt32LE(&badZeroIndex, at: 20, 28)
    writeUInt32LE(&badZeroIndex, at: 24, 1)
    badZeroIndex += [5, 0, 0, 0, 1, 0, 0, 0, 0]
    #expect(throws: BebopIndexError.malformedIndex) {
        try ZeroStruct.View(zeroPayload, index: .init(badZeroIndex))
    }

    let (nullPayload, nullIndex) = try encodeWithIndex(Null())
    #expect(nullIndex.count == 28)
    _ = try Null.View(nullPayload, index: .init(nullIndex))
    var badNullIndex = nullIndex
    writeUInt32LE(&badNullIndex, at: 20, 28)
    writeUInt32LE(&badNullIndex, at: 24, 1)
    badNullIndex += [5, 0, 0, 0, 1, 0, 0, 0, 0]
    #expect(throws: BebopIndexError.malformedIndex) {
        try Null.View(nullPayload, index: .init(badNullIndex))
    }

    // 2. Non-fixed struct, message, and union reject root == 0xffffffff.
    let pair = IndexedPair(head: "hi", items: ["a", "b"], child: VariableReaderField(reader: "r", other: 3))
    let (pairPayload, pairIndex) = try encodeWithIndex(pair)
    var rootlessPair = Array(pairIndex.prefix(28))
    writeUInt32LE(&rootlessPair, at: 20, BebopIndexEncoding.none)
    writeUInt32LE(&rootlessPair, at: 24, 0)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(pairPayload, index: .init(rootlessPair))
    }

    // 3. Trailing bytes after valid blocks must be rejected.
    var trailing = pairIndex
    trailing.append(contentsOf: [0, 0, 0, 0])
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(pairPayload, index: .init(trailing))
    }

    // 4. Inflated blockCount (even with trailing unvisited block!) must be rejected.
    var inflated = pairIndex
    let origBlocks = readUInt32LE(inflated, at: 24)
    writeUInt32LE(&inflated, at: 24, origBlocks + 1)
    inflated += [5, 0, 0, 0, 1, 0, 0, 0, 0] // extra unreferenced valid Offsets(0) block
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(pairPayload, index: .init(inflated))
    }

    // 5. Deflated blockCount must be rejected.
    var deflated = pairIndex
    writeUInt32LE(&deflated, at: 24, origBlocks - 1)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(pairPayload, index: .init(deflated))
    }

    // 6. payload_size == UInt32.max (0xffffffff) must be rejected.
    var badPayloadSize = pairIndex
    writeUInt32LE(&badPayloadSize, at: 16, UInt32.max)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(pairPayload, index: .init(badPayloadSize))
    }

    // 7. Built-in ViewIndex schema decodes and re-encodes the generated index identically.
    let parsedSchema = try ViewIndex.decode(from: pairIndex)
    #expect(parsedSchema.schemaId == IndexedPair.viewIndexID)
    #expect(Int(parsedSchema.payloadSize) == pairPayload.count)
    #expect(parsedSchema.encode() == pairIndex)
}

@Test func checkedIndexRejectsOutOfOrderOverlappingAndMissingOrExtraChildren() throws {
    let pair = IndexedPair(head: "hi", items: ["a", "b"], child: VariableReaderField(reader: "r", other: 3))
    let (payload, validIndex) = try encodeWithIndex(pair)
    let blocks = blockOffsets(in: validIndex)
    // Blocks in DFS order:
    // blocks[0] = IndexedPair Records(4) [head, items, child, end]
    // blocks[1] = items Offsets(3)
    // blocks[2] = VariableReaderField Records(3)
    #expect(blocks.count == 3)

    // Verify valid open works in checked + trusted.
    for validation in [BebopViewIndexInput.Validation.checked, .trusted] {
        let view = try IndexedPair.View(payload, index: .init(validIndex, validation: validation))
        #expect(view.head.string == "hi")
        #expect(view.items.map(\.string) == ["a", "b"])
        #expect(view.child.reader.string == "r")
        #expect(view.child.other == 3)
    }

    // 1. Out-of-order DFS blocks (swap blocks[1] and blocks[2] and retarget child_offset deltas).
    let b0 = Array(validIndex[blocks[0]..<blocks[1]])
    let b1 = Array(validIndex[blocks[1]..<blocks[2]])
    let b2 = Array(validIndex[blocks[2]...])
    var swapped = Array(validIndex[0..<28]) + b0 + b2 + b1
    let newB2Pos = 28 + b0.count
    let newB1Pos = newB2Pos + b2.count
    let row1LinkPos = 28 + 9 + 1 * 8 + 4
    let row2LinkPos = 28 + 9 + 2 * 8 + 4
    writeUInt32LE(&swapped, at: row1LinkPos, UInt32(newB1Pos - row1LinkPos))
    writeUInt32LE(&swapped, at: row2LinkPos, UInt32(newB2Pos - row2LinkPos))
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(payload, index: .init(swapped))
    }

    // 2. Missing required child (child_offset == 0xffffffff on items row 1).
    var missingChild = validIndex
    writeUInt32LE(&missingChild, at: row1LinkPos, BebopIndexEncoding.none)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(payload, index: .init(missingChild))
    }

    // 3. Unexpected child on leaf field (head row 0 given non-0xffffffff child_offset).
    var extraLeafChild = validIndex
    let row0LinkPos = 28 + 9 + 0 * 8 + 4
    writeUInt32LE(&extraLeafChild, at: row0LinkPos, UInt32(blocks[1] - row0LinkPos))
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(payload, index: .init(extraLeafChild))
    }

    // 3b. Overlapping / in-block child_offset jump (points inside root block, or zero delta).
    var zeroDeltaChild = validIndex
    writeUInt32LE(&zeroDeltaChild, at: row1LinkPos, 0)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(payload, index: .init(zeroDeltaChild))
    }
    var inBlockJump = validIndex
    writeUInt32LE(&inBlockJump, at: row1LinkPos, 8) // points to row 2 inside root block
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(payload, index: .init(inBlockJump))
    }
    // 3c. Aliased child (row 2 jumps backwards/aliases blocks[1] instead of blocks[2]).
    var aliasedChild = validIndex
    writeUInt32LE(&aliasedChild, at: row2LinkPos, UInt32(blocks[1] - row2LinkPos + 4))
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(payload, index: .init(aliasedChild))
    }

    // 4. Corrupted sentinel end row on struct Records block (child_offset != none).
    var badSentinelChild = validIndex
    let endRowLinkPos = 28 + 9 + 3 * 8 + 4
    writeUInt32LE(&badSentinelChild, at: endRowLinkPos, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(payload, index: .init(badSentinelChild))
    }

    // 5. Wrong array block kind: leaf string[] encoded as .records instead of .offsets.
    let itemsStart = readUInt32LE(validIndex, at: blocks[1] + 9)
    let itemsMid = readUInt32LE(validIndex, at: blocks[1] + 13)
    let itemsEnd = readUInt32LE(validIndex, at: blocks[1] + 17)
    var wrongArrayKind = Array(validIndex[0..<blocks[1]])
    var fakeRecordsBlock = BebopWriter()
    fakeRecordsBlock.writeUInt32(UInt32(5 + 3 * 8))
    fakeRecordsBlock.writeByte(BebopIndexEncoding.Kind.records.rawValue)
    fakeRecordsBlock.writeUInt32(3)
    for off in [itemsStart, itemsMid, itemsEnd] {
        fakeRecordsBlock.writeUInt32(off)
        fakeRecordsBlock.writeUInt32(BebopIndexEncoding.none)
    }
    let fakeBytes = fakeRecordsBlock.toBytes()
    wrongArrayKind += fakeBytes + b2
    // Update row 2 (child) link to point to shifted b2 so only block[1]'s kind is wrong.
    let shiftedB2Pos = blocks[1] + fakeBytes.count
    writeUInt32LE(&wrongArrayKind, at: row2LinkPos, UInt32(shiftedB2Pos - row2LinkPos))
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedPair.View(payload, index: .init(wrongArrayKind))
    }

    // 6. Nested array (string[][]) encoded as .offsets instead of .records must be rejected.
    let nestedArr = TrustedLimitsRecord(
        tags: [],
        nestedTags: [["a"]],
        lookup: [:],
        child: VariableReaderField(reader: "x", other: 1)
    )
    let (nPayload, nIndex) = try encodeWithIndex(nestedArr)
    let nBlocks = blockOffsets(in: nIndex)
    // nBlocks[0]=root, nBlocks[1]=tags(.offsets), nBlocks[2]=nestedTags(.records), nBlocks[3]=nestedTags[0](.offsets), ...
    #expect(nIndex[nBlocks[2] + 4] == BebopIndexEncoding.Kind.records.rawValue)
    // Replace nBlocks[2] element 0 child_offset with none -> missing required child on array element.
    var missingElemChild = nIndex
    writeUInt32LE(&missingElemChild, at: nBlocks[2] + 9 + 4, BebopIndexEncoding.none)
    #expect(throws: BebopIndexError.malformedIndex) {
        try TrustedLimitsRecord.View(nPayload, index: .init(missingElemChild))
    }
    // Corrupted array .records sentinel row (member 1 != none).
    var badArrSentinel = nIndex
    writeUInt32LE(&badArrSentinel, at: nBlocks[2] + 9 + 8 + 4, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try TrustedLimitsRecord.View(nPayload, index: .init(badArrSentinel))
    }
    // Corrupted map .mapEntries missing child and corrupted sentinel row.
    let mapRec = TrustedLimitsRecord(
        tags: [],
        nestedTags: [],
        lookup: ["k": ["v"]],
        child: VariableReaderField(reader: "x", other: 1)
    )
    let (mPayload, mIndex) = try encodeWithIndex(mapRec)
    let mBlocks = blockOffsets(in: mIndex)
    // mBlocks[3] is lookup (.mapEntries, 2 rows: entry 0 + sentinel 1)
    #expect(mIndex[mBlocks[3] + 4] == BebopIndexEncoding.Kind.mapEntries.rawValue)
    var mapMissingChild = mIndex
    writeUInt32LE(&mapMissingChild, at: mBlocks[3] + 9 + 8, BebopIndexEncoding.none)
    #expect(throws: BebopIndexError.malformedIndex) {
        try TrustedLimitsRecord.View(mPayload, index: .init(mapMissingChild))
    }
    var mapBadSentinelValue = mIndex
    writeUInt32LE(&mapBadSentinelValue, at: mBlocks[3] + 9 + 12 + 4, 0)
    #expect(throws: BebopIndexError.malformedIndex) {
        try TrustedLimitsRecord.View(mPayload, index: .init(mapBadSentinelValue))
    }
    var mapBadSentinelChild = mIndex
    writeUInt32LE(&mapBadSentinelChild, at: mBlocks[3] + 9 + 12 + 8, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try TrustedLimitsRecord.View(mPayload, index: .init(mapBadSentinelChild))
    }
}

@Test func checkedMessageIndexValidatesSentinelDeprecatedAndZeroActiveFieldMessages() throws {
    let msg = IndexedEnvelopeMessage(
        leaf: 42,
        items: ["alpha", "beta"],
        empty: EmptyMessage()
    )
    let (payload, validIndex) = try encodeWithIndex(msg)
    let blocks = blockOffsets(in: validIndex)
    // blocks[0] = IndexedEnvelopeMessage Records(5) [leaf, items, empty, deprecated old, end]
    // blocks[1] = items Offsets(3)
    // blocks[2] = EmptyMessage Records(1) [end]
    #expect(blocks.count == 3)

    // Valid checked & trusted & hash opens succeed.
    for validation in [BebopViewIndexInput.Validation.checked, .trusted] {
        for lookup in [nil, .hash] as [BebopMapLookup?] {
            let view = try IndexedEnvelopeMessage.View(
                payload, index: .init(validIndex, validation: validation), mapLookup: lookup
            )
            #expect(try view.leaf == 42)
            #expect(try view.items?.map(\.string) == ["alpha", "beta"])
            #expect(try view.empty != nil)
            #expect(view.field(4) == nil)
        }
    }

    // 1. Corrupted sentinel end row payload_offset (row 4).
    var badEndOffset = validIndex
    writeUInt32LE(&badEndOffset, at: 28 + 9 + 4 * 8, UInt32(payload.count))
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedEnvelopeMessage.View(payload, index: .init(badEndOffset))
    }

    // 2. Corrupted sentinel end row child_offset != none (row 4, member 1).
    var badEndChild = validIndex
    writeUInt32LE(&badEndChild, at: 28 + 9 + 4 * 8 + 4, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedEnvelopeMessage.View(payload, index: .init(badEndChild))
    }

    // 3. Corrupted deprecated field slot (row 3: non-none payload_offset).
    var badDeprecatedOffset = validIndex
    writeUInt32LE(&badDeprecatedOffset, at: 28 + 9 + 3 * 8, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedEnvelopeMessage.View(payload, index: .init(badDeprecatedOffset))
    }

    // 4. Corrupted deprecated field slot (row 3: non-none child_offset).
    var badDeprecatedChild = validIndex
    writeUInt32LE(&badDeprecatedChild, at: 28 + 9 + 3 * 8 + 4, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedEnvelopeMessage.View(payload, index: .init(badDeprecatedChild))
    }

    // 5. Corrupted nested EmptyMessage sentinel row.
    var badNestedEmpty = validIndex
    writeUInt32LE(&badNestedEmpty, at: blocks[2] + 9, 0)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedEnvelopeMessage.View(payload, index: .init(badNestedEmpty))
    }

    // 6. Top-level zero-field message (EmptyMessage): valid accepted, malformed rejected.
    let (emptyPayload, emptyIndex) = try encodeWithIndex(EmptyMessage())
    _ = try EmptyMessage.View(emptyPayload, index: .init(emptyIndex))
    var badEmptySentinel = emptyIndex
    writeUInt32LE(&badEmptySentinel, at: 28 + 9, 0) // should be 4 (boundariesOffset)
    #expect(throws: BebopIndexError.malformedIndex) {
        try EmptyMessage.View(emptyPayload, index: .init(badEmptySentinel))
    }
    var emptyTrailing = emptyIndex
    emptyTrailing.append(0)
    #expect(throws: BebopIndexError.malformedIndex) {
        try EmptyMessage.View(emptyPayload, index: .init(emptyTrailing))
    }

    // 7. Top-level all-deprecated message (DeprecationEmpty): valid accepted, corrupted deprecated slot rejected.
    let (depPayload, depIndex) = try encodeWithIndex(DeprecationEmpty())
    _ = try DeprecationEmpty.View(depPayload, index: .init(depIndex))
    var badDepSlot = depIndex
    writeUInt32LE(&badDepSlot, at: 28 + 9, 4) // row 0 is deprecated, must be 0xffffffff
    #expect(throws: BebopIndexError.malformedIndex) {
        try DeprecationEmpty.View(depPayload, index: .init(badDepSlot))
    }
    var badDepEnd = depIndex
    writeUInt32LE(&badDepEnd, at: 28 + 9 + 8, 5) // row 1 sentinel should be 4, not 5
    #expect(throws: BebopIndexError.malformedIndex) {
        try DeprecationEmpty.View(depPayload, index: .init(badDepEnd))
    }
}

@Test func checkedUnionIndexValidatesKnownAndUnknownBranches() throws {
    // 1. Unknown branch validates root Records(2) block, start/end, child == none, and sentinel.
    let unknown = IndexedChoice.unknown(discriminator: 77, data: [10, 20, 30, 40])
    let (uPayload, uIndex) = try encodeWithIndex(unknown)
    for validation in [BebopViewIndexInput.Validation.checked, .trusted] {
        let view = try IndexedChoice.View(uPayload, index: .init(uIndex, validation: validation))
        guard case .unknown(let disc, let data) = view.value else {
            Issue.record("Expected unknown union branch")
            return
        }
        #expect(disc == 77)
        #expect(Array(data) == [10, 20, 30, 40])
    }

    // Corrupted unknown branch: wrong start offset.
    var badUnknownStart = uIndex
    writeUInt32LE(&badUnknownStart, at: 28 + 9, 4) // should be 5
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedChoice.View(uPayload, index: .init(badUnknownStart))
    }
    // Corrupted unknown branch: wrong end offset.
    var badUnknownEnd = uIndex
    writeUInt32LE(&badUnknownEnd, at: 28 + 9 + 8, UInt32(uPayload.count - 1))
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedChoice.View(uPayload, index: .init(badUnknownEnd))
    }
    // Corrupted unknown branch: non-none child_offset on row 0.
    var badUnknownChild = uIndex
    writeUInt32LE(&badUnknownChild, at: 28 + 9 + 4, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedChoice.View(uPayload, index: .init(badUnknownChild))
    }
    // Corrupted unknown branch: non-none child_offset on sentinel row 1.
    var badUnknownSentinelChild = uIndex
    writeUInt32LE(&badUnknownSentinelChild, at: 28 + 9 + 8 + 4, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedChoice.View(uPayload, index: .init(badUnknownSentinelChild))
    }
    // Corrupted unknown branch: trailing bytes.
    var unknownTrailing = uIndex
    unknownTrailing.append(contentsOf: [5, 0, 0, 0, 1, 0, 0, 0, 0])
    writeUInt32LE(&unknownTrailing, at: 24, 2)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedChoice.View(uPayload, index: .init(unknownTrailing))
    }

    // 2. Known fixed branch (FixedLeaf) rejects non-none child_offset.
    let fixedChoice = IndexedChoice.fixed(FixedLeaf(a: 3, b: 4))
    let (fPayload, fIndex) = try encodeWithIndex(fixedChoice)
    _ = try IndexedChoice.View(fPayload, index: .init(fIndex))
    var badFixedChild = fIndex
    writeUInt32LE(&badFixedChild, at: 28 + 9 + 4, 4)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedChoice.View(fPayload, index: .init(badFixedChild))
    }

    // 3. Known variable branch (VariableReaderField) rejects missing child_offset.
    let varChoice = IndexedChoice.variable(VariableReaderField(reader: "abc", other: 5))
    let (vPayload, vIndex) = try encodeWithIndex(varChoice)
    _ = try IndexedChoice.View(vPayload, index: .init(vIndex))
    var badVarChild = vIndex
    writeUInt32LE(&badVarChild, at: 28 + 9 + 4, BebopIndexEncoding.none)
    #expect(throws: BebopIndexError.malformedIndex) {
        try IndexedChoice.View(vPayload, index: .init(badVarChild))
    }
}

// MARK: - Packed fenced maps, string maps, uuidLess, and forEachSortedEntry

@Test func fencedAndStringMapsCoverAllPackedValueTypesAndLookups() throws {
    let u1 = BebopUUID(uuidString: "00112233-4455-6677-8899-AABBCCDDEEFF")!
    let u2 = BebopUUID(uuidString: "FFEEDDCC-BBAA-9988-7766-554433221100")!
    let ts1 = BebopTimestamp(seconds: 1_700_000_000, nanoseconds: 123_456_789, offsetMs: -18_000)
    let ts2 = BebopTimestamp(seconds: -42, nanoseconds: 500, offsetMs: 3_600)
    let dur1 = Duration.seconds(12) + Duration.nanoseconds(345_000_000)
    let dur2 = Duration.seconds(-3)

    // Populate > 8 entries in floats so multi-group fence binary search is exercised.
    var floats: [Int32: Float] = [:]
    for i: Int32 in -10...10 {
        floats[i * 100] = Float(i) * 0.5
    }

    let record = FencedMapsRecord(
        floats: floats,
        doubles: [1: 1.25, 200: -99.5, 3000: 0.0],
        halfs: [-5: Float16(1.5), 0: Float16(-2.25), 5: Float16(4.0)],
        bfloats: [10: BFloat16(3.5), 20: BFloat16(-7.0)],
        uuids: [-1: u1, 1: u2],
        timestamps: [7: ts1, 99: ts2],
        durations: [-100: dur1, 100: dur2],
        colors: [-3: .red, 0: .green, 9: .blue],
        signedEnums: [1: .neg, 2: .zero, 3: .pos],
        fixedStructs: [1: FixedLeaf(a: 10, b: 20), 2: FixedLeaf(a: 30, b: 40)],
        fixedArrays: [-1: InlineArray<2, UInt32> { UInt32($0 + 1) }, 1: InlineArray<2, UInt32> { UInt32($0 + 5) }],
        longStrings: [
            "": 0,
            "short": 1,
            "shared-prefix-00000001": 2,
            "shared-prefix-00000002": 3,
            "shared-prefix-00000003-longer": 4,
        ],
        nestedStrings: [
            "shared-prefix-alpha": VariableReaderField(reader: "r1", other: 10),
            "shared-prefix-beta": VariableReaderField(reader: "r2", other: 20),
        ]
    )

    let wire = record.encode()
    #expect(wire.count == record.encodedSize)
    let (payload, index) = try encodeWithIndex(record)
    #expect(try FencedMapsRecord.decode(from: payload) == record)

    let inputs: [BebopViewIndexInput?] = [
        nil,
        BebopViewIndexInput(index, validation: .checked),
        BebopViewIndexInput(index, validation: .trusted),
    ]
    for input in inputs {
        for lookup in [nil, .hash] as [BebopMapLookup?] {
            let view = try FencedMapsRecord.View(payload, index: input, mapLookup: lookup)
            #expect(view.floats[-1000] == -5.0)
            #expect(view.floats[0] == 0.0)
            #expect(view.floats[1000] == 5.0)
            #expect(view.floats[999] == nil)
            #expect(view.floats.count == 21)
            #expect(Array(view.floats).count == 21)

            #expect(view.doubles[200] == -99.5)
            #expect(view.doubles[999] == nil)
            #expect(view.halfs[-5] == Float16(1.5))
            #expect(view.bfloats[20] == BFloat16(-7.0))
            #expect(view.uuids[-1] == u1)
            #expect(view.uuids[1] == u2)
            #expect(view.timestamps[7] == ts1)
            #expect(view.timestamps[99] == ts2)
            #expect(view.durations[-100] == dur1)
            #expect(view.durations[100] == dur2)
            #expect(view.colors[-3] == .red)
            #expect(view.colors[9] == .blue)
            #expect(view.signedEnums[1] == .neg)
            #expect(view.signedEnums[3] == .pos)
            #expect(view.fixedStructs[2]?.b == 40)
            #expect(view.fixedArrays[-1]?[1] == 2)
            #expect(view.fixedArrays[1]?[0] == 5)

            // Both String and BebopStringKey lookups on .offsets and .mapEntries string maps.
            #expect(view.longStrings[""] == 0)
            #expect(view.longStrings[BebopStringKey("")] == 0)
            #expect(view.longStrings["short"] == 1)
            #expect(view.longStrings["shared-prefix-00000001"] == 2)
            #expect(view.longStrings["shared-prefix-00000002"] == 3)
            #expect(view.longStrings[BebopStringKey("shared-prefix-00000002")] == 3)
            #expect(view.longStrings["shared-prefix-00000003-longer"] == 4)
            #expect(view.longStrings["shared-prefix-00000004"] == nil)
            #expect(view.longStrings.map { ($0.key.string, $0.value) }.count == 5)

            #expect(view.nestedStrings["shared-prefix-alpha"]?.reader.string == "r1")
            #expect(view.nestedStrings[BebopStringKey("shared-prefix-beta")]?.other == 20)
            #expect(view.nestedStrings["missing"] == nil)
            #expect(view.nestedStrings.map { ($0.key.string, $0.value.other) }.count == 2)

            #expect(try view.decoded() == record)
        }
    }
}

@Test func uuidLessMatchesRFCByteOrder() {
    let uuids = [
        BebopUUID(uuidString: "00000000-0000-0000-0000-000000000000")!,
        BebopUUID(uuidString: "00000000-0000-0000-0000-000000000001")!,
        BebopUUID(uuidString: "00000000-0000-0000-8000-000000000000")!,
        BebopUUID(uuidString: "01000000-0000-0000-0000-000000000000")!,
        BebopUUID(uuidString: "01000000-0000-0000-FFFF-FFFFFFFFFFFF")!,
        BebopUUID(uuidString: "80000000-0000-0000-0000-000000000000")!,
        BebopUUID(uuidString: "FFFFFFFF-FFFF-FFFF-FFFF-FFFFFFFFFFFF")!,
    ]
    for a in uuids {
        for b in uuids {
            let expected = withUnsafeBytes(of: a.uuid) { ab in
                withUnsafeBytes(of: b.uuid) { bb in
                    ab.lexicographicallyPrecedes(bb)
                }
            }
            #expect(BebopIndexEncoding.uuidLess(a, b) == expected)
        }
    }
}

@Test func forEachSortedEntryVisitsEveryElementInOrderAcrossAllSizes() {
    for count in [0, 1, 2, 3, 4, 15] {
        var dict: [Int: String] = [:]
        for i in 0..<count {
            dict[i * 7 - 3] = "v-\(i)"
        }
        var visited: [(Int, Int, String)] = []
        BebopIndexEncoding.forEachSortedEntry(dict, orderedBy: <) { row, entry in
            visited.append((row, entry.key, entry.value))
        }
        let expected = dict.sorted { $0.key < $1.key }
        #expect(visited.count == expected.count)
        for (i, item) in visited.enumerated() {
            #expect(item.0 == i)
            #expect(item.1 == expected[i].key)
            #expect(item.2 == expected[i].value)
        }
    }
}
