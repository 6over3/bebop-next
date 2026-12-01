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

@Test func mapIndexesPreserveKeyEqualityAndDecodeOneValue() throws {
    var writer = BebopWriter()
    writer.writeMapLength(64)
    for index in 0..<64 {
        writer.writeString("key-\(index)")
        writer.writeUInt32(UInt32(index))
    }
    let counter = DecodeCounter()
    var reader = BebopViewReader(BebopView(writer.toBytes()))
    let view = try reader.readMapView(
        key: { try $0.readStringView() },
        value: { reader in
            counter.increment()
            return try reader.readUInt32()
        }
    )
    var strings: [String: Int] = [:]
    strings.reserveCapacity(view.count)
    let indexed = try view.index(into: &strings)
    counter.reset()
    #expect(indexed["key-63"] == 63)
    #expect(indexed["missing"] == nil)
    #expect(counter.count == 1)
    let key = try #require(view.first?.key)
    #expect(indexed[key] == 0)
    strings.removeAll()
    #expect(indexed["key-63"] == 63)

    var keys: [BebopStringView: Int] = [:]
    let keyed = try view.index(into: &keys)
    counter.reset()
    #expect(keyed["key-63"] == 63)
    #expect(keyed[key] == 0)
    #expect(counter.count == 2)
    #expect(indexed.map(\.value) == view.map(\.value))
}

@Test func mapIndexesRejectDuplicateKeys() throws {
    var writer = BebopWriter()
    writer.writeMapLength(2)
    for _ in 0..<2 {
        writer.writeString("same")
        writer.writeUInt32(1)
    }
    var reader = BebopViewReader(BebopView(writer.toBytes()))
    let view = try reader.readMapView(key: { try $0.readStringView() }, value: { try $0.readUInt32() })
    var strings: [String: Int] = [:]
    #expect(throws: BebopDecodingError.duplicateMapKey) {
        try view.index(into: &strings)
    }
    var keys: [BebopStringView: Int] = [:]
    #expect(throws: BebopDecodingError.duplicateMapKey) {
        try view.index(into: &keys)
    }
}
