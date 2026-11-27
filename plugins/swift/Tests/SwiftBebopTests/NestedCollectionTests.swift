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
