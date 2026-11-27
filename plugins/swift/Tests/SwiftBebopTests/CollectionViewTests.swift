import SwiftBebop
import Testing

@Test func directArrayViewAccess() throws {
    let strings = ["first", "", "é", "a\0b"]
    var writer = BebopWriter()
    writer.writeDynamicArray(strings, variable: true) { writer, value in
        writer.writeString(value, bounded: true)
    }

    var reader = BebopViewReader(BebopView(writer.toBytes()))
    let view = try reader.readArrayView(stride: nil, elementValidation: .strings) { reader in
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
        try badReader.readArrayView(stride: nil, elementValidation: .strings) { reader in
            try reader.readStringView(bounded: true)
        }
    }
}

@Test func checkedStringColumnsRejectInvalidSlots() throws {
    var writer = BebopWriter()
    writer.writeDynamicArray(["é", "b"], variable: true) { writer, value in
        writer.writeString(value, bounded: true)
    }
    var invalidUTF8 = writer.toBytes()
    invalidUTF8[13] = 0x41
    var reader = BebopViewReader(BebopView(invalidUTF8))
    #expect(throws: BebopDecodingError.invalidUTF8) {
        try reader.readArrayView(stride: nil, elementValidation: .strings) {
            try $0.readStringView(bounded: true)
        }
    }

    var missingTerminator = writer.toBytes()
    missingTerminator[14] = 0x41
    reader = BebopViewReader(BebopView(missingTerminator))
    #expect(throws: BebopDecodingError.invalidStringTerminator) {
        try reader.readArrayView(stride: nil, elementValidation: .strings) {
            try $0.readStringView(bounded: true)
        }
    }
}

@Test func packedColumnsHonorNestedLimits() throws {
    let bytes: [UInt8] = [1, 0, 0, 0, 7, 8, 9]
    let validation = BebopColumnValidation.packed(.init(maxCollectionElements: 3, maxDepth: 1))
    for limits in [
        BebopDecodeLimits(maxCollectionElements: 2),
        BebopDecodeLimits(maxDepth: 0),
    ] {
        var reader = BebopViewReader(BebopView(bytes), limits: limits)
        #expect(throws: BebopDecodingError.limitExceeded) {
            try reader.readArrayView(stride: 3, elementValidation: validation) { reader in
                try reader.readNested { try $0.readByteArrayView(bounded: true) }
            }
        }
    }

    var empty = BebopViewReader(BebopView([0, 0, 0, 0]), limits: .init(maxDepth: 0))
    let view = try empty.readArrayView(stride: 3, elementValidation: validation) { reader in
        try reader.readNested { try $0.readByteArrayView(bounded: true) }
    }
    #expect(view.isEmpty)
}

@Test func fixedStrideDecodeCannotReadIntoNextSlot() throws {
    let data: [UInt8] = [2, 0, 0, 0, 11, 22]
    try data.withUnsafeBytes { bytes in
        var reader = BebopReader(data: bytes)
        let decoded = try reader.readDynamicArray(stride: 1) { try $0.readByte() }
        #expect(decoded == [11, 22])

        reader = BebopReader(data: bytes)
        #expect(throws: BebopDecodingError.unexpectedEndOfData) {
            try reader.readDynamicArray(stride: 1) { try $0.readUInt16() }
        }

        reader = BebopReader(data: bytes)
        #expect(throws: BebopDecodingError.trailingData) {
            try reader.readDynamicArray(stride: 1) { _ in 0 }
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
    let view = try reader.readMapView(key: BebopStringView.self, valueStride: 4, valueValidation: .scalar,
        value: { try $0.readUInt32() })
    try reader.finish()

    #expect(view["a"] == 10)
    #expect(view["\0b"] == 20)
    #expect(view["absent"] == nil)
    #expect(view.map { $0.key.string } == ["\0b", "a", "tail"])
    #expect(view[try #require(view.first?.key)] == 20)
}

@Test func mapLookupUsesNumericOrderForSignedKeys() throws {
    let map: [Int128: UInt16] = [.min: 10, -256: 20, 0: 30, .max: 40]
    var writer = BebopWriter()
    writer.writeDynamicMap(map, variableKeys: false, variableValues: false,
        less: BebopMapOrder.less,
        key: { $0.writeInt128($1) },
        value: { $0.writeUInt16($1) })

    var reader = BebopViewReader(BebopView(writer.toBytes()))
    let view = try reader.readMapView(key: Int128.self, valueStride: 2, valueValidation: .scalar) {
        try $0.readUInt16()
    }
    #expect(view[.min] == 10)
    #expect(view[-256] == 20)
    #expect(view[.max] == 40)
    #expect(view[1] == nil)
}

@Test func mapLookupChecksSignedKeysAcrossColumnLengths() throws {
    for count in 0...24 {
        var map: [Int32: UInt8] = [:]
        for index in 0..<count {
            map[Int32(index) * 3 - 24] = UInt8(index)
        }
        var writer = BebopWriter()
        writer.writeDynamicMap(map, variableKeys: false, variableValues: false,
            less: BebopMapOrder.less,
            key: { $0.writeInt32($1) },
            value: { $0.writeByte($1) })

        var reader = BebopViewReader(BebopView(writer.toBytes()))
        let view = try reader.readMapView(key: Int32.self, valueStride: 1, valueValidation: .scalar) {
            try $0.readByte()
        }
        for (key, value) in map {
            #expect(view[key] == value)
            #expect(view[key + 1] == nil)
        }
        #expect(view[-25] == nil)
        #expect(view[48] == nil)
    }
}

@Test func mapLookupChecksStringPrefixesAndSuffixes() throws {
    let prefix = "世界🏔️\0"
    let a = prefix + "east"
    let b = prefix + "east\0"
    var writer = BebopWriter()
    writer.writeDynamicMap([b: UInt8(20), a: 10], variableKeys: true, variableValues: false,
        less: BebopMapOrder.less,
        key: { $0.writeString($1, bounded: true) },
        value: { $0.writeByte($1) })

    var reader = BebopViewReader(BebopView(writer.toBytes()))
    let view = try reader.readMapView(key: BebopStringView.self, valueStride: 1, valueValidation: .scalar) {
        try $0.readByte()
    }
    #expect(view[a] == 10)
    #expect(view[b] == 20)
    #expect(view[prefix] == nil)
    #expect(view[b + "west"] == nil)
    let key = try #require(view.first?.key)
    #expect(view[key] == 10)
}
