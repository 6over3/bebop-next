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
