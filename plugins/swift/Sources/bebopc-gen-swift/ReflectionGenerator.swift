import BebopPlugin

enum ReflectionGenerator {
    static func type(_ type: TypeDescriptor) throws -> String {
        guard let kind = type.kind else {
            throw CodegenError.malformedType("reflection type missing kind")
        }
        switch kind {
        case .bool: return ".bool"
        case .byte: return ".byte"
        case .int8: return ".int8"
        case .int16: return ".int16"
        case .uint16: return ".uint16"
        case .int32: return ".int32"
        case .uint32: return ".uint32"
        case .int64: return ".int64"
        case .uint64: return ".uint64"
        case .int128: return ".int128"
        case .uint128: return ".uint128"
        case .float16: return ".float16"
        case .bfloat16: return ".bfloat16"
        case .float32: return ".float32"
        case .float64: return ".float64"
        case .string: return ".string"
        case .uuid: return ".uuid"
        case .timestamp: return ".timestamp"
        case .duration: return ".duration"
        case .array:
            guard let element = type.arrayElement else {
                throw CodegenError.malformedType("array missing element")
            }
            return try ".array(element: \(Self.type(element)))"
        case .fixedArray:
            guard let element = type.fixedArrayElement, let count = type.fixedArraySize else {
                throw CodegenError.malformedType("fixed array missing element or count")
            }
            return try ".fixedArray(element: \(Self.type(element)), count: \(count))"
        case .map:
            guard let key = type.mapKey, let value = type.mapValue else {
                throw CodegenError.malformedType("map missing key or value")
            }
            return try ".map(key: \(Self.type(key)), value: \(Self.type(value)))"
        case .defined:
            guard let fqn = type.definedFqn else {
                throw CodegenError.malformedType("defined type missing fqn")
            }
            return ".defined(\(quoted(fqn)))"
        default:
            throw CodegenError.malformedType("unsupported reflection type \(kind.rawValue)")
        }
    }

    static func literal(_ value: LiteralValue) throws -> String {
        if value.kind == .int {
            if let integer = value.integerValue {
                return ".integer(negative: \(integer.negative), magnitude: \(integer.magnitude))"
            }
            guard let integer = value.intValue else {
                throw CodegenError.malformedDefinition("integer literal missing value")
            }
            return ".integer(negative: \(integer < 0), magnitude: \(integer.magnitude))"
        }
        let name: String
        switch value.kind {
        case .bool: name = "bool"
        case .float: name = "float"
        case .string: name = "string"
        case .uuid: name = "uuid"
        case .bytes: name = "bytes"
        case .timestamp: name = "timestamp"
        case .duration: name = "duration"
        default: throw CodegenError.malformedDefinition("unsupported reflection literal")
        }
        return try ".\(name)(\(GenerateConst.literalExpression(value, constName: "reflection")))"
    }

    static func metadata(_ documentation: String?, _ decorators: [DecoratorUsage]?) throws -> [String] {
        var arguments: [String] = []
        if let documentation, !documentation.isEmpty {
            arguments.append("documentation: \(quoted(documentation))")
        }
        if let decorators, !decorators.isEmpty {
            let values = try decorators.map { usage in
                guard let fqn = usage.fqn else {
                    throw CodegenError.malformedDefinition("decorator missing fqn")
                }
                let inputs = try (usage.args ?? []).map { argument in
                    call("BebopLiteralEntry", [
                        "name: \(quoted(argument.name))",
                        "value: \(try literal(argument.value))",
                    ])
                }
                let exports = try (usage.exportData ?? [:]).sorted { $0.key < $1.key }.map { name, value in
                    call("BebopLiteralEntry", ["name: \(quoted(name.string))", "value: \(try literal(value))"])
                }
                return call("BebopDecoratorReflection", [
                    "fqn: \(quoted(fqn))", "arguments: \(array(inputs))", "exports: \(array(exports))",
                ])
            }
            arguments.append("decorators: \(array(values))")
        }
        return arguments
    }

    static func record(_ fields: [FieldDescriptor], message: Bool, mutable: Bool = false) throws -> String {
        let entries = try fields.map { field in
            guard let name = field.name, let type = field.type else {
                throw CodegenError.malformedDefinition("reflection field missing name or type")
            }
            var index: UInt32 = 0
            if message {
                index = field.index ?? 0
            }
            var arguments = [
                "name: \(quoted(name))", "index: \(index)",
                "typeName: \(quoted(try TypeMapper.swiftType(for: type)))",
                "type: \(try Self.type(type))",
            ]
            arguments += try metadata(field.documentation, field.decorators)
            return call("BebopFieldReflection", arguments)
        }
        if message {
            return call("MessageReflection", ["fields: \(array(entries))"])
        }
        return call("StructReflection", ["fields: \(array(entries))", "isMutable: \(mutable)"])
    }

    static func enumeration(_ members: [EnumMemberDescriptor], base: TypeKind, flags: Bool) throws -> String {
        let entries = try members.map { member in
            guard let name = member.name, let raw = member.value else {
                throw CodegenError.malformedDefinition("reflection enum member missing name or value")
            }
            let value = GenerateEnum.enumMemberLiteral(raw, baseKind: base)
            var arguments = ["name: \(quoted(name))", "value: \(value)"]
            arguments += try metadata(member.documentation, member.decorators)
            return call("BebopEnumMemberReflection", arguments)
        }
        return try call("EnumReflection", [
            "members: \(array(entries))", "isFlags: \(flags)", "baseType: \(type(TypeDescriptor(kind: base)))",
        ])
    }

    static func union(_ branches: [UnionBranchDescriptor]) throws -> String {
        let entries = try branches.map { branch in
            guard let discriminator = branch.discriminator,
                  let fqn = branch.typeRefFqn ?? branch.inlineFqn else {
                throw CodegenError.malformedDefinition("reflection branch missing discriminator or type")
            }
            let name = branch.name ?? String(fqn.split(separator: ".").last ?? "")
            var arguments = [
                "discriminator: \(discriminator)", "name: \(quoted(name))",
                "typeName: \(quoted(NamingPolicy.fqnToTypeName(fqn)))", "fqn: \(quoted(fqn))",
            ]
            arguments += try metadata(branch.documentation, branch.decorators)
            return call("BebopUnionBranchReflection", arguments)
        }
        return call("UnionReflection", ["branches: \(array(entries))"])
    }

    static func definition(
        _ def: DefinitionDescriptor, name: String, fqn: String, kind: String,
        detail: String, visibility: String
    ) throws -> String {
        var arguments = [
            "name: \(quoted(name))", "fqn: \(quoted(fqn))", "kind: .\(kind)",
            "detail: .\(kind)(\n\(indent(detail))\n)",
        ]
        arguments += try metadata(def.documentation, def.decorators)
        return "\(visibility)static let bebopReflection = \(call("BebopTypeReflection", arguments))"
    }

    static func visitors(_ fields: [FieldDescriptor], message: Bool, visibility: String) throws -> [String] {
        var visitLines: [String] = []
        if !fields.isEmpty {
            visitLines.append("let fields = Self.bebopReflection.fields")
        }
        for (index, field) in fields.enumerated() {
            guard let name = field.name else {
                throw CodegenError.malformedDefinition("visitor field missing name")
            }
            let access = message
                ? "_bebopStorage.\(NamingPolicy.fieldName(name))"
                : "self.\(NamingPolicy.fieldName(name))"
            visitLines.append("visitor.visit(\(access), field: fields[\(index)])")
        }
        let visitBody = visitLines.map { indent($0) }.joined(separator: "\n")
        let visitFields = "\(visibility)func visitFields<Visitor: BebopFieldVisitor>(_ visitor: inout Visitor) {\n\(visitBody)\n}"

        if !message {
            let visitPresent = "\(visibility)func visitPresentFields<Visitor: BebopFieldVisitor>(_ visitor: inout Visitor) {\n    visitFields(&visitor)\n}"
            return [visitFields, visitPresent]
        }

        var presentLines: [String] = []
        if !fields.isEmpty {
            presentLines.append("let fields = Self.bebopReflection.fields")
        }
        for (index, field) in fields.enumerated() {
            guard let name = field.name else {
                throw CodegenError.malformedDefinition("visitor field missing name")
            }
            let access = "_bebopStorage.\(NamingPolicy.fieldName(name))"
            presentLines.append("if let value = \(access) {")
            presentLines.append("    visitor.visit(value, field: fields[\(index)])")
            presentLines.append("}")
        }
        let presentBody = presentLines.map { indent($0) }.joined(separator: "\n")
        let visitPresent = "\(visibility)func visitPresentFields<Visitor: BebopFieldVisitor>(_ visitor: inout Visitor) {\n\(presentBody)\n}"
        return [visitFields, visitPresent]
    }

    private static func call(_ name: String, _ arguments: [String]) -> String {
        let body = arguments.map { indent($0) }.joined(separator: ",\n")
        return "\(name)(\n\(body)\n)"
    }

    private static func array(_ elements: [String]) -> String {
        if elements.isEmpty {
            return "[]"
        }
        let body = elements.map { indent($0) }.joined(separator: ",\n")
        return "[\n\(body)\n]"
    }
}
