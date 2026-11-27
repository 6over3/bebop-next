import Testing

@testable import SwiftBebop

@Test func deprecatedFieldsAreOmitted() throws {
    let value = DeprecationCurrent(
        oldText: "omit", current: 42, oldBlock: "omit", oldSparse: "omit"
    )
    let bytes = value.encode()
    #expect(bytes.count == value.encodedSize)
    let wire = try DeprecationWire.decode(from: bytes)
    #expect(wire.current == 42)
    #expect(wire.oldText == nil)
    #expect(wire.oldBlock == nil)
    #expect(wire.oldSparse == nil)
    #expect(DeprecationEmpty(oldText: "omit").encode().count == 6)
}

@Test func deprecatedFieldsAreIgnored() throws {
    for tag: UInt8 in [1, 33, 255] {
        var wire = DeprecationWire(current: 17)
        switch tag {
        case 1: wire.oldText = "obsolete"
        case 33: wire.oldBlock = "obsolete"
        default: wire.oldSparse = "obsolete"
        }
        var bytes = wire.encode()
        let field = try #require(DeprecationWire.View(bytes).field(tag))
        bytes[field.bounds.upperBound - 1] = 255
        let value = try DeprecationCurrent.decode(from: bytes)
        #expect(value.oldText == nil)
        #expect(value.oldBlock == nil)
        #expect(value.oldSparse == nil)
        #expect(value.current == 17)
        let view = try DeprecationCurrent.View(bytes)
        #expect(view.oldText == nil)
        #expect(view.oldBlock == nil)
        #expect(view.oldSparse == nil)
        #expect(try view.current == 17)
        #expect(try DeprecationEmpty.decode(from: bytes).oldText == nil)
    }
}
