/// A Bebop type with schema metadata.
public protocol BebopReflectable {
    static var bebopReflection: BebopTypeReflection { get }
}

/// Visits generated fields without erasing their value types.
public protocol BebopFieldVisitor {
    mutating func visit<Value: Sendable>(_ value: Value, field: BebopFieldReflection)
}

public protocol BebopFieldVisitable: BebopReflectable {
    func visitFields<Visitor: BebopFieldVisitor>(_ visitor: inout Visitor)
    func visitPresentFields<Visitor: BebopFieldVisitor>(_ visitor: inout Visitor)
}

/// A schema type, independent of its generated container representation.
public enum BebopFieldType: Sendable, Equatable {
    case unknown
    case bool, byte, int8, int16, uint16, int32, uint32, int64, uint64, int128, uint128
    case float16, bfloat16, float32, float64, string, uuid, timestamp, duration
    indirect case array(element: BebopFieldType)
    indirect case fixedArray(element: BebopFieldType, count: UInt32)
    indirect case map(key: BebopFieldType, value: BebopFieldType)
    case defined(String)
}

public enum BebopLiteral: Sendable, Equatable {
    case bool(Bool)
    case integer(negative: Bool, magnitude: UInt128)
    case float(Double)
    case string(String)
    case uuid(BebopUUID)
    case bytes([UInt8])
    case timestamp(BebopTimestamp)
    case duration(Duration)
}

public struct BebopLiteralEntry: Sendable, Equatable {
    public let name: String
    public let value: BebopLiteral

    public init(name: String, value: BebopLiteral) {
        self.name = name
        self.value = value
    }
}

public struct BebopDecoratorReflection: Sendable, Equatable {
    public let fqn: String
    public let arguments: [BebopLiteralEntry]
    public let exports: [BebopLiteralEntry]

    public init(fqn: String, arguments: [BebopLiteralEntry] = [], exports: [BebopLiteralEntry] = []) {
        self.fqn = fqn
        self.arguments = arguments
        self.exports = exports
    }
}

public struct BebopTypeReflection: Sendable {
    public let name: String
    public let fqn: String
    public let kind: BebopDefinitionKind
    public let detail: Detail
    public let documentation: String?
    public let decorators: [BebopDecoratorReflection]

    public enum Detail: Sendable {
        case `struct`(StructReflection)
        case message(MessageReflection)
        case `enum`(EnumReflection)
        case union(UnionReflection)
    }

    public init(
        name: String, fqn: String, kind: BebopDefinitionKind, detail: Detail,
        documentation: String? = nil, decorators: [BebopDecoratorReflection] = []
    ) {
        self.name = name
        self.fqn = fqn
        self.kind = kind
        self.detail = detail
        self.documentation = documentation
        self.decorators = decorators
    }

    public var fields: [BebopFieldReflection] {
        switch detail {
        case .struct(let record): record.fields
        case .message(let record): record.fields
        default: []
        }
    }
}

public struct BebopFieldReflection: Sendable {
    public let name: String
    public let index: UInt32
    public let typeName: String
    public let type: BebopFieldType
    public let documentation: String?
    public let decorators: [BebopDecoratorReflection]

    public init(
        name: String, index: UInt32, typeName: String, type: BebopFieldType = .unknown,
        documentation: String? = nil, decorators: [BebopDecoratorReflection] = []
    ) {
        self.name = name
        self.index = index
        self.typeName = typeName
        self.type = type
        self.documentation = documentation
        self.decorators = decorators
    }
}

public struct StructReflection: Sendable {
    public let fields: [BebopFieldReflection]
    public let isMutable: Bool

    public init(fields: [BebopFieldReflection], isMutable: Bool = false) {
        self.fields = fields
        self.isMutable = isMutable
    }
}

public struct MessageReflection: Sendable {
    public let fields: [BebopFieldReflection]

    public init(fields: [BebopFieldReflection]) {
        self.fields = fields
    }
}

public struct BebopEnumMemberReflection: Sendable {
    public let name: String
    public let value: Int128
    public let documentation: String?
    public let decorators: [BebopDecoratorReflection]

    public init(
        name: String, value: Int128, documentation: String? = nil,
        decorators: [BebopDecoratorReflection] = []
    ) {
        self.name = name
        self.value = value
        self.documentation = documentation
        self.decorators = decorators
    }
}

public struct EnumReflection: Sendable {
    public let members: [BebopEnumMemberReflection]
    public let isFlags: Bool
    public let baseType: BebopFieldType

    public init(members: [BebopEnumMemberReflection], isFlags: Bool, baseType: BebopFieldType) {
        self.members = members
        self.isFlags = isFlags
        self.baseType = baseType
    }


}

public struct BebopUnionBranchReflection: Sendable {
    public let discriminator: UInt8
    public let name: String
    public let typeName: String
    public let fqn: String
    public let documentation: String?
    public let decorators: [BebopDecoratorReflection]

    public init(
        discriminator: UInt8, name: String, typeName: String, fqn: String,
        documentation: String? = nil, decorators: [BebopDecoratorReflection] = []
    ) {
        self.discriminator = discriminator
        self.name = name
        self.typeName = typeName
        self.fqn = fqn
        self.documentation = documentation
        self.decorators = decorators
    }
}

public struct UnionReflection: Sendable {
    public let branches: [BebopUnionBranchReflection]

    public init(branches: [BebopUnionBranchReflection]) {
        self.branches = branches
    }


}

public enum BebopDefinitionKind: Sendable {
    case `struct`, message, `enum`, union
}
