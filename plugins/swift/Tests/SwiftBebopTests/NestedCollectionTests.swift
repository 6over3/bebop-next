import Foundation
import SwiftBebop
import Testing

private func nestedCollections() -> NestedCollections {
    let pair = InlineArray<2, UInt32> { UInt32($0 + 1) }
    let names = InlineArray<2, String> { "name\($0)" }
    let leaves = InlineArray<2, NestedLeaf> { NestedLeaf(label: "leaf\($0)") }
    return NestedCollections(
        arrays: [pair, pair],
        tables: ["first": pair, "second": pair],
        numbered: [42: [names]],
        mixed: InlineArray { _ in ["items": leaves] }
    )
}

@Test func nestedCollectionsRoundTrip() throws {
    let value = nestedCollections()
    let wire = value.encode()
    #expect(wire.count == value.encodedSize)
    #expect(try NestedCollections.decode(from: wire) == value)
    let view = try NestedCollections.View(wire)
    #expect(try view.decoded() == value)
    let json = try JSONEncoder().encode(value)
    #expect(try JSONDecoder().decode(NestedCollections.self, from: json) == value)
    let object = try #require(JSONSerialization.jsonObject(with: json) as? [String: Any])
    let tables = try #require(object["tables"] as? [String: [Int]])
    #expect(tables["first"] == [1, 2])
    let numbered = try #require(object["numbered"] as? [Any])
    #expect(numbered.count == 2)
}

@Test func nestedCollectionsViewIndex() throws {
    let value = nestedCollections()
    var payload = BebopWriter(capacity: 1)
    var metadata = BebopWriter(capacity: 1)
    payload.writeByte(37)
    metadata.writeByte(38)
    try value.encode(to: &payload, index: &metadata)
    let bytes = Array(payload.toBytes().dropFirst())
    let index = Array(metadata.toBytes().dropFirst())
    #expect(try NestedCollections.decode(from: bytes) == value)
    let validations: [BebopViewIndexInput.Validation] = [.checked, .trusted]
    for validation in validations {
        let view = try NestedCollections.View(bytes, index: BebopViewIndexInput(index, validation: validation))
        #expect(view.arrays[1][1] == 2)
        #expect(view.tables["second"]?[0] == 1)
        #expect(view.numbered[42]?[0][1].string == "name1")
        #expect(view.mixed[1]["items"]?[1].label.string == "leaf1")
        #expect(view.tables["missing"] == nil)
    }
    #expect(payload.toBytes().first == 37)
    #expect(metadata.toBytes().first == 38)
    payload.reset()
    metadata.reset()
    try value.encode(to: &payload, index: &metadata)
    #expect(payload.toBytes() == bytes)
    #expect(metadata.toBytes() == index)
    #expect(throws: BebopIndexError.self) {
        try NestedCollections.View(bytes, index: BebopViewIndexInput(Array(index.prefix(27))))
    }
}

@Test func nestedCollectionHashIgnoresDictionaryOrder() {
    let first = nestedCollections()
    var second = first
    second.tables = [:]
    second.tables["second"] = first.tables["second"]
    second.tables["first"] = first.tables["first"]
    #expect(first == second)
    #expect(first.hashValue == second.hashValue)
    #expect(Set([first, second]).count == 1)
    second.arrays[0][1] = 99
    #expect(first != second)
}

@Test func optionalNestedCollectionsPreservePresence() throws {
    let pair = InlineArray<2, UInt32> { UInt32($0) }
    for value in [OptionalCollections(), OptionalCollections(arrays: [], tables: [:]),
                  OptionalCollections(arrays: [pair], tables: ["pair": pair])] {
        #expect(try OptionalCollections.decode(from: value.encode()) == value)
        #expect(try JSONDecoder().decode(OptionalCollections.self, from: JSONEncoder().encode(value)) == value)
    }
    let nulls = Data(#"{"arrays":null,"tables":null}"#.utf8)
    #expect(try JSONDecoder().decode(OptionalCollections.self, from: nulls) == OptionalCollections())
}

@Test func nestedFixedArraysRejectWrongLengths() {
    for json in [#"{"arrays":[[1]]}"#, #"{"arrays":[[1,2,3]]}"#,
                 #"{"tables":{"pair":[1]}}"#, #"{"tables":{"pair":[1,2,3]}}"#] {
        #expect(throws: DecodingError.self) {
            try JSONDecoder().decode(OptionalCollections.self, from: Data(json.utf8))
        }
    }
}

@Test func asymmetricNestedStringFixedArraysRoundTripAndMatchEncodedSize() throws {
    let wide = InlineArray<2, InlineArray<5, String>> { row in
        InlineArray<5, String> { col in
            if row == 0 && col == 0 { return "" }
            return "w-\(row)-\(col)-\(String(repeating: "é", count: row + col))"
        }
    }
    let tall = InlineArray<5, InlineArray<2, String>> { row in
        InlineArray<2, String> { col in
            "t-\(row)-\(col)-\(String(repeating: "x", count: row * 3 + col))"
        }
    }
    let grid = StringGrid(wide: wide, tall: tall)
    let wire = grid.encode()
    #expect(wire.count == grid.encodedSize)
    #expect(try StringGrid.decode(from: wire) == grid)

    var payload = BebopWriter()
    var metadata = BebopWriter()
    try grid.encode(to: &payload, index: &metadata)
    let indexedBytes = payload.toBytes()
    let indexBytes = metadata.toBytes()
    #expect(indexedBytes == wire)

    for input in [nil, BebopViewIndexInput(indexBytes, validation: .checked), .init(indexBytes, validation: .trusted)] {
        let view = try StringGrid.View(indexedBytes, index: input)
        #expect(view.wide.count == 2)
        #expect(view.tall.count == 5)
        for row in 0..<2 {
            for col in 0..<5 {
                #expect(view.wide[row][col].string == wide[row][col])
            }
        }
        for row in 0..<5 {
            for col in 0..<2 {
                #expect(view.tall[row][col].string == tall[row][col])
            }
        }
        #expect(try view.decoded() == grid)
    }

    let json = try JSONEncoder().encode(grid)
    #expect(try JSONDecoder().decode(StringGrid.self, from: json) == grid)
}

@Test func topLevelFixedArraysCodableValidationAndMessageNulls() throws {
    let nums = InlineArray<3, UInt32> { UInt32($0 + 10) }
    let grid = InlineArray<3, InlineArray<2, UInt32>> { r in
        InlineArray<2, UInt32> { c in UInt32(r * 10 + c) }
    }
    let labels = InlineArray<2, String> { "lbl-\($0)" }

    let record = TopLevelFixedStruct(nums: nums, grid: grid, labels: labels)
    let recordJson = try JSONEncoder().encode(record)
    #expect(try JSONDecoder().decode(TopLevelFixedStruct.self, from: recordJson) == record)

    let badStructJsons = [
        #"{"nums":[1,2,3,4],"grid":[[1,2],[3,4],[5,6]],"labels":["a","b"]}"#,
        #"{"nums":[1,2],"grid":[[1,2],[3,4],[5,6]],"labels":["a","b"]}"#,
        #"{"nums":[1,2,3],"grid":[[1,2,99],[3,4],[5,6]],"labels":["a","b"]}"#,
        #"{"nums":[1,2,3],"grid":[[1,2],[3,4],[5,6],[7,8]],"labels":["a","b"]}"#,
        #"{"nums":[1,2,3],"grid":[[1,2],[3,4],[5,6]],"labels":["a","b","c"]}"#,
    ]
    for bad in badStructJsons {
        #expect(throws: DecodingError.self) {
            try JSONDecoder().decode(TopLevelFixedStruct.self, from: Data(bad.utf8))
        }
    }

    let msg = TopLevelFixedMessage(nums: nums, grid: grid, labels: labels)
    let msgJson = try JSONEncoder().encode(msg)
    #expect(try JSONDecoder().decode(TopLevelFixedMessage.self, from: msgJson) == msg)

    let nullsJson = Data(#"{"nums":null,"grid":null,"labels":null}"#.utf8)
    #expect(try JSONDecoder().decode(TopLevelFixedMessage.self, from: nullsJson) == TopLevelFixedMessage())

    for bad in [
        #"{"nums":[1,2,3,4]}"#,
        #"{"grid":[[1,2,3],[4,5],[6,7]]}"#,
        #"{"labels":["a","b","c"]}"#,
    ] {
        #expect(throws: DecodingError.self) {
            try JSONDecoder().decode(TopLevelFixedMessage.self, from: Data(bad.utf8))
        }
    }
}

@Test func boolArraysUseContiguousO1Views() throws {
    let fixed = InlineArray<4, Bool> { $0 % 2 == 0 }
    let value = BoolArrays(dynamicFlags: [true, false, true, true, false], fixedFlags: fixed)
    let wire = value.encode()
    #expect(wire.count == value.encodedSize)
    #expect(try BoolArrays.decode(from: wire) == value)

    var payload = BebopWriter()
    var metadata = BebopWriter()
    try value.encode(to: &payload, index: &metadata)

    for input in [nil, BebopViewIndexInput(metadata.toBytes(), validation: .checked), .init(metadata.toBytes(), validation: .trusted)] {
        let view = try BoolArrays.View(payload.toBytes(), index: input)
        #expect(view.dynamicFlags.count == 5)
        #expect(view.dynamicFlags[0] == true)
        #expect(view.dynamicFlags[1] == false)
        #expect(view.dynamicFlags[3] == true)
        #expect(Array(view.dynamicFlags) == [true, false, true, true, false])
        #expect(view.fixedFlags.count == 4)
        #expect(Array(view.fixedFlags) == [true, false, true, false])
        #expect(try view.decoded() == value)
    }

    // Non-zero wire bytes normalize to true in both decode and view.
    var nonCanonical = wire
    nonCanonical[4] = 42
    let view = try BoolArrays.View(nonCanonical)
    #expect(view.dynamicFlags[0] == true)
    #expect(try BoolArrays.decode(from: nonCanonical).dynamicFlags[0] == true)
}

@Test func structFieldsNamedReaderCompileAndRoundTrip() throws {
    let scalar = ScalarReaderField(reader: 7, other: 99)
    let scalarWire = scalar.encode()
    #expect(scalarWire.count == scalar.encodedSize)
    #expect(try ScalarReaderField.decode(from: scalarWire) == scalar)
    let scalarView = try ScalarReaderField.View(scalarWire)
    #expect(scalarView.reader == 7)
    #expect(scalarView.other == 99)

    let variable = VariableReaderField(reader: "hello", other: 12)
    let variableWire = variable.encode()
    #expect(variableWire.count == variable.encodedSize)
    #expect(try VariableReaderField.decode(from: variableWire) == variable)
    var payload = BebopWriter()
    var index = BebopWriter()
    try variable.encode(to: &payload, index: &index)
    for input in [nil, BebopViewIndexInput(index.toBytes(), validation: .checked), .init(index.toBytes(), validation: .trusted)] {
        let view = try VariableReaderField.View(payload.toBytes(), index: input)
        #expect(view.reader.string == "hello")
        #expect(view.other == 12)
        #expect(try view.decoded() == variable)
    }
}
