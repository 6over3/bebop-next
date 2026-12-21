import SwiftBebop
import Testing

@Test func reflectionRetainsTypedMetadata() throws {
    let definition = Values.bebopReflection
    #expect(definition.documentation == "Values exposed through reflection.")
    let decorator = try #require(definition.decorators.first)
    #expect(decorator.fqn == "inspection.metadata")
    #expect(decorator.arguments[0].value == .integer(negative: false, magnitude: UInt128.max))
    #expect(decorator.arguments[1].value == .integer(negative: true, magnitude: UInt128(1) << 127))
    #expect(decorator.arguments[2].value == .string("left\0right"))
    #expect(decorator.arguments[4].value == .timestamp(BebopTimestamp(seconds: 0, nanoseconds: 0)))
    #expect(decorator.arguments[5].value == .duration(.milliseconds(1500)))
    #expect(decorator.arguments[7].value == .bool(true))
    guard case .float(let weight) = decorator.arguments[6].value else {
        Issue.record("Expected floating-point metadata")
        return
    }
    #expect(weight.bitPattern == (-0.0 as Double).bitPattern)
    #expect(decorator.exports.first { $0.name == "magnitude" }?.value
            == .integer(negative: false, magnitude: UInt128.max))

    let fields = Containers.bebopReflection.fields
    #expect(fields[0].documentation == "Retained for compatibility.")
    #expect(fields[0].decorators[0].fqn == "bebop.deprecated")
    #expect(fields[1].type == .map(key: .string, value: .map(
        key: .uint64, value: .array(element: .defined("inspection.Values")))))
    #expect(fields[2].type == .fixedArray(element: .defined("inspection.Values"), count: 2))
    #expect(fields[3].type == .defined("inspection.Values"))
}

@Test func reflectionPreservesEnumSignsAndUnionTypes() {
    guard case .enum(let signed) = Signed.bebopReflection.detail,
          case .enum(let unsigned) = Unsigned.bebopReflection.detail,
          case .enum(let aliases) = Alias.bebopReflection.detail,
          case .union(let choice) = ReflectChoice.bebopReflection.detail,
          case .struct(let mutable) = MutableRecord.bebopReflection.detail else {
        Issue.record("Unexpected reflected definition kind")
        return
    }
    #expect(signed.baseType == .int64)
    #expect(signed.members[0].value == Int128(Int64.min))
    #expect(signed.members[2].decorators[0].fqn == "bebop.deprecated")
    #expect(unsigned.baseType == .uint64)
    #expect(unsigned.members[0].value == Int128(UInt64.max))
    #expect(aliases.isFlags)
    #expect(aliases.members.count == 2)
    #expect(aliases.members[0].value == aliases.members[1].value)
    #expect(choice.branches[0].name == "Value")
    #expect(choice.branches[0].fqn == "inspection.Values")
    #expect(choice.branches[0].documentation == "A reflected value.")
    #expect(mutable.isMutable)

    guard case .enum(let signed32) = SignedKey.bebopReflection.detail else {
        Issue.record("Expected enum reflection for SignedKey")
        return
    }
    #expect(signed32.baseType == .int32)
    #expect(signed32.members[0].value == -2)
    #expect(signed32.members[1].value == 0)
    #expect(signed32.members[2].value == 2)
}

private struct FieldCollector: BebopFieldVisitor {
    var names: [String] = []
    var optionalIntegers = 0
    var requiredIntegers = 0

    mutating func visit<Value: Sendable>(_ value: Value, field: BebopFieldReflection) {
        names.append(field.name)
        if Value.self == Int32?.self {
            optionalIntegers += 1
        }
        if Value.self == Int32.self {
            requiredIntegers += 1
        }
    }
}

@Test func fieldVisitorsPreserveValueTypesAndPresence() {
    let value = Values(number: 17)
    var all = FieldCollector()
    value.visitFields(&all)
    #expect(all.names == ["number"])
    #expect(all.optionalIntegers == 1)
    var present = FieldCollector()
    value.visitPresentFields(&present)
    #expect(present.names == ["number"])
    #expect(present.requiredIntegers == 1)
    var absent = FieldCollector()
    Values().visitPresentFields(&absent)
    #expect(absent.names.isEmpty)

    var any = FieldCollector()
    BebopAny(typeURL: "test", value: []).visitFields(&any)
    #expect(any.names == ["type_url", "value"])
    BebopEmpty().visitFields(&absent)
    #expect(absent.names.isEmpty)
}
