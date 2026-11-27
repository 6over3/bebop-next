import SwiftBebop
import Testing

@Test func directArrayViewAccess() throws {
    let strings = ["first", "", "é", "a\0b"]
    var writer = BebopWriter()
    writer.writeDynamicArray(strings, variable: true) { writer, value in
        writer.writeString(value, bounded: true)
    }

    var reader = BebopViewReader(BebopView(writer.toBytes()))
    let view = try reader.readArrayView(stride: nil) { reader in
        try reader.readStringView(bounded: true)
    }
    try reader.finish()

    #expect(view.count == strings.count)
    #expect(view[3].string == "a\0b")
    #expect(view.last?.string == strings.last)
    #expect(view.reversed().map(\.string) == Array(strings.reversed()))

    var malformed = writer.toBytes()
    malformed[8] = 255
    var badReader = BebopViewReader(BebopView(malformed))
    #expect(throws: BebopDecodingError.malformedMessage) {
        try badReader.readArrayView(stride: nil) { reader in
            try reader.readStringView(bounded: true)
        }
    }
}

@Test func sortedMapViewAccess() throws {
    let map: [String: UInt32] = ["tail": 30, "a": 10, "\0b": 20]
    var writer = BebopWriter()
    writer.writeDynamicMap(map, variableKeys: true, variableValues: false,
        less: BebopMapOrder.less,
        key: { $0.writeString($1, bounded: true) },
        value: { $0.writeUInt32($1) })

    var reader = BebopViewReader(BebopView(writer.toBytes()))
    let view = try reader.readMapView(keyStride: nil, valueStride: 4, less: BebopMapOrder.less,
        key: { try $0.readStringView(bounded: true) },
        value: { try $0.readUInt32() })
    try reader.finish()

    #expect(view["a"] == 10)
    #expect(view["\0b"] == 20)
    #expect(view["absent"] == nil)
    #expect(view.map { $0.key.string } == ["\0b", "a", "tail"])
}
