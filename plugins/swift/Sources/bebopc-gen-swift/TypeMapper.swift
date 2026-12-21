import BebopPlugin

enum CodegenError: Error, CustomStringConvertible {
    case malformedType(String)
    case malformedDefinition(String)
    case invalidOption(String)

    var description: String {
        switch self {
        case let .malformedType(msg): "malformed type: \(msg)"
        case let .malformedDefinition(msg): "malformed definition: \(msg)"
        case let .invalidOption(msg): "invalid option: \(msg)"
        }
    }
}

enum TypeMapper {
    @TaskLocal static var shadowedNames: Set<String> = []

    static let swiftPrimitiveNames: Set<String> = [
        "Bool", "String", "Int", "UInt", "Float", "Double",
        "Int8", "Int16", "Int32", "Int64",
        "UInt8", "UInt16", "UInt32", "UInt64",
        "Float16", "Duration",
    ]

    static func unshadow(_ name: String) -> String {
        shadowedNames.contains(name) ? "Swift.\(name)" : name
    }

    static func swiftType(for type: TypeDescriptor) throws -> String {
        guard let kind = type.kind else {
            throw CodegenError.malformedType("missing type kind")
        }
        switch kind {
        case .bool: return unshadow("Bool")
        case .byte: return "UInt8"
        case .int8: return "Int8"
        case .int16: return "Int16"
        case .uint16: return "UInt16"
        case .int32: return "Int32"
        case .uint32: return "UInt32"
        case .int64: return "Int64"
        case .uint64: return "UInt64"
        case .int128: return "Int128"
        case .uint128: return "UInt128"
        case .float16: return "Float16"
        case .float32: return "Float"
        case .float64: return "Double"
        case .bfloat16: return "BFloat16"
        case .string: return unshadow("String")
        case .uuid: return "BebopUUID"
        case .timestamp: return "BebopTimestamp"
        case .duration: return "Duration"
        case .array:
            guard let elem = type.arrayElement else {
                throw CodegenError.malformedType("array missing element type")
            }
            return try "[\(swiftType(for: elem))]"
        case .fixedArray:
            guard let elem = type.fixedArrayElement else {
                throw CodegenError.malformedType("fixedArray missing element type")
            }
            guard let size = type.fixedArraySize else {
                throw CodegenError.malformedType("fixedArray missing size")
            }
            return try "InlineArray<\(size), \(swiftType(for: elem))>"
        case .map:
            guard let key = type.mapKey else {
                throw CodegenError.malformedType("map missing key type")
            }
            guard let val = type.mapValue else {
                throw CodegenError.malformedType("map missing value type")
            }
            return try "[\(mapKeyType(key)): \(swiftType(for: val))]"
        case .defined:
            guard let fqn = type.definedFqn else {
                throw CodegenError.malformedType("defined type missing fqn")
            }
            return NamingPolicy.fqnToTypeName(fqn)
        default:
            throw CodegenError.malformedType("unknown type kind \(kind.rawValue)")
        }
    }

    static func mapKeyType(_ key: TypeDescriptor) throws -> String {
        if key.kind == .string { return "BebopStringKey" }
        return try swiftType(for: key)
    }

    static func writeMapKey(
        _ key: TypeDescriptor, value: String, writer: String = "writer"
    ) throws -> String {
        if key.kind == .string { return "\(writer).writeStringKey(\(value))" }
        return try writeExpression(for: key, value: value, writer: writer)
    }

    static func readExpression(
        for type: TypeDescriptor,
        reader r: String = "reader",
        depth: Int = 0
    ) throws -> String {
        guard let kind = type.kind else {
            throw CodegenError.malformedType("missing type kind")
        }
        switch kind {
        case .bool: return "try \(r).readBool()"
        case .byte: return "try \(r).readByte()"
        case .int8: return "try \(r).readInt8()"
        case .int16: return "try \(r).readInt16()"
        case .uint16: return "try \(r).readUInt16()"
        case .int32: return "try \(r).readInt32()"
        case .uint32: return "try \(r).readUInt32()"
        case .int64: return "try \(r).readInt64()"
        case .uint64: return "try \(r).readUInt64()"
        case .int128: return "try \(r).readInt128()"
        case .uint128: return "try \(r).readUInt128()"
        case .float16: return "try \(r).readFloat16()"
        case .float32: return "try \(r).readFloat32()"
        case .float64: return "try \(r).readFloat64()"
        case .bfloat16: return "try \(r).readBFloat16()"
        case .string: return "try \(r).readString()"
        case .uuid: return "try \(r).readUUID()"
        case .timestamp: return "try \(r).readTimestamp()"
        case .duration: return "try \(r).readDuration()"
        case .array:
            guard let elem = type.arrayElement else {
                throw CodegenError.malformedType("array missing element type")
            }
            guard let elemKind = elem.kind else {
                throw CodegenError.malformedType("array element missing type kind")
            }
            let elemType = try swiftType(for: elem)
            if isBulkScalar(elemKind) {
                return "try \(r).readLengthPrefixedArray(of: \(elemType).self)"
            }
            let elementReader = "_elementReader\(depth)"
            let inner = try readExpression(
                for: elem,
                reader: elementReader,
                depth: depth + 1
            )
            return """
                try \(r).readDynamicArray { \(elementReader) in
                \(indent(inner))
                }
                """
        case .fixedArray:
            guard let elem = type.fixedArrayElement else {
                throw CodegenError.malformedType("fixedArray missing element type")
            }
            guard let elemKind = elem.kind else {
                throw CodegenError.malformedType("fixedArray element missing type kind")
            }
            guard let size = type.fixedArraySize else {
                throw CodegenError.malformedType("fixedArray missing size")
            }
            let elemType = try swiftType(for: elem)
            let fullType = "InlineArray<\(size), \(elemType)>"
            if isBulkScalar(elemKind) {
                return "(try \(r).readInlineArray(of: \(elemType).self) as \(fullType))"
            }
            let elementReader = "_elementReader\(depth)"
            let inner = try readExpression(
                for: elem,
                reader: elementReader,
                depth: depth + 1
            )
            return """
                (try \(r).readFixedInlineArray { \(elementReader) in
                \(indent(inner))
                } as \(fullType))
                """
        case .map:
            guard let mapKey = type.mapKey else {
                throw CodegenError.malformedType("map missing key type")
            }
            guard let mapValue = type.mapValue else {
                throw CodegenError.malformedType("map missing value type")
            }
            let entryReader = "_entryReader\(depth)"
            var keyRead = try readExpression(
                for: mapKey,
                reader: entryReader,
                depth: depth + 1
            )
            if mapKey.kind == .string {
                keyRead = "BebopStringKey(\(keyRead))"
            }
            let valueRead = try readExpression(
                for: mapValue,
                reader: entryReader,
                depth: depth + 1
            )
            let body = [
                "let key = \(keyRead)",
                "let value = \(valueRead)",
                "return (key, value)",
            ].map { indent($0) }.joined(separator: "\n")
            return "try \(r).readDynamicMap { \(entryReader) in\n\(body)\n}"
        case .defined:
            guard let fqn = type.definedFqn else {
                throw CodegenError.malformedType("defined type missing fqn")
            }
            let typeName = NamingPolicy.fqnToTypeName(fqn)
            let nestedReader = "_nestedReader\(depth)"
            return "try \(r).readNested { \(nestedReader) in try \(typeName).decode(from: &\(nestedReader)) }"
        default:
            throw CodegenError.malformedType("unknown type kind \(kind.rawValue)")
        }
    }

    static func writeExpression(
        for type: TypeDescriptor,
        value: String,
        writer w: String = "writer",
        depth: Int = 0
    ) throws -> String
    {
        guard let kind = type.kind else {
            throw CodegenError.malformedType("missing type kind")
        }
        switch kind {
        case .bool: return "\(w).writeBool(\(value))"
        case .byte: return "\(w).writeByte(\(value))"
        case .int8: return "\(w).writeInt8(\(value))"
        case .int16: return "\(w).writeInt16(\(value))"
        case .uint16: return "\(w).writeUInt16(\(value))"
        case .int32: return "\(w).writeInt32(\(value))"
        case .uint32: return "\(w).writeUInt32(\(value))"
        case .int64: return "\(w).writeInt64(\(value))"
        case .uint64: return "\(w).writeUInt64(\(value))"
        case .int128: return "\(w).writeInt128(\(value))"
        case .uint128: return "\(w).writeUInt128(\(value))"
        case .float16: return "\(w).writeFloat16(\(value))"
        case .float32: return "\(w).writeFloat32(\(value))"
        case .float64: return "\(w).writeFloat64(\(value))"
        case .bfloat16: return "\(w).writeBFloat16(\(value))"
        case .string: return "\(w).writeString(\(value))"
        case .uuid: return "\(w).writeUUID(\(value))"
        case .timestamp: return "\(w).writeTimestamp(\(value))"
        case .duration: return "\(w).writeDuration(\(value))"
        case .array:
            guard let elem = type.arrayElement else {
                throw CodegenError.malformedType("array missing element type")
            }
            guard let elemKind = elem.kind else {
                throw CodegenError.malformedType("array element missing type kind")
            }
            if isBulkScalar(elemKind) {
                return "\(w).writeLengthPrefixedArray(\(value))"
            }
            let elementWriter = "_elementWriter\(depth)"
            let element = "_element\(depth)"
            let inner = try writeExpression(
                for: elem,
                value: element,
                writer: elementWriter,
                depth: depth + 1
            )
            return """
                \(w).writeDynamicArray(\(value)) { \(elementWriter), \(element) in
                \(indent(inner))
                }
                """
        case .fixedArray:
            guard let elem = type.fixedArrayElement else {
                throw CodegenError.malformedType("fixedArray missing element type")
            }
            guard let elemKind = elem.kind else {
                throw CodegenError.malformedType("fixedArray element missing type kind")
            }
            if isBulkScalar(elemKind) {
                return "\(w).writeInlineArray(\(value))"
            }
            let elementWriter = "_elementWriter\(depth)"
            let element = "_element\(depth)"
            let inner = try writeExpression(
                for: elem,
                value: element,
                writer: elementWriter,
                depth: depth + 1
            )
            return """
                \(w).writeFixedInlineArray(\(value)) { \(elementWriter), \(element) in
                \(indent(inner))
                }
                """
        case .map:
            guard let key = type.mapKey else {
                throw CodegenError.malformedType("map missing key type")
            }
            guard let val = type.mapValue else {
                throw CodegenError.malformedType("map missing value type")
            }
            let entryWriter = "_entryWriter\(depth)"
            let keyValue = "_key\(depth)"
            let mappedValue = "_value\(depth)"
            let keyWrite = try writeMapKey(key, value: keyValue, writer: entryWriter)
            let valueWrite = try writeExpression(
                for: val,
                value: mappedValue,
                writer: entryWriter,
                depth: depth + 1
            )
            return """
                \(w).writeDynamicMap(\(value)) { \(entryWriter), \(keyValue), \(mappedValue) in
                \(indent(keyWrite))
                \(indent(valueWrite))
                }
                """
        case .defined:
            return "\(value).encode(to: &\(w))"
        default:
            throw CodegenError.malformedType("unknown type kind \(kind.rawValue)")
        }
    }

    // MARK: - View expressions

    static func viewType(for type: TypeDescriptor) throws -> String {
        guard let kind = type.kind else {
            throw CodegenError.malformedType("missing type kind")
        }
        switch kind {
        case .string:
            return "BebopStringView"
        case .array:
            guard let element = type.arrayElement else {
                throw CodegenError.malformedType("array missing element type")
            }
            return try "BebopArrayView<\(viewType(for: element))>"
        case .fixedArray:
            guard let element = type.fixedArrayElement else {
                throw CodegenError.malformedType("fixedArray missing element type")
            }
            return try "BebopArrayView<\(viewType(for: element))>"
        case .map:
            guard let key = type.mapKey, let value = type.mapValue else {
                throw CodegenError.malformedType("map missing key or value type")
            }
            return try "BebopMapView<\(mapKeyType(key)), \(viewType(for: value))>"
        case .defined:
            guard let fqn = type.definedFqn else {
                throw CodegenError.malformedType("defined type missing fqn")
            }
            return "\(NamingPolicy.fqnToTypeName(fqn)).View"
        default:
            return try swiftType(for: type)
        }
    }

    static func viewReadExpression(
        for type: TypeDescriptor,
        reader r: String = "reader",
        depth: Int = 0
    ) throws -> String {
        guard let kind = type.kind else {
            throw CodegenError.malformedType("missing type kind")
        }
        switch kind {
        case .bool: return "try \(r).readBool()"
        case .byte: return "try \(r).readByte()"
        case .int8: return "try \(r).readInt8()"
        case .int16: return "try \(r).readInt16()"
        case .uint16: return "try \(r).readUInt16()"
        case .int32: return "try \(r).readInt32()"
        case .uint32: return "try \(r).readUInt32()"
        case .int64: return "try \(r).readInt64()"
        case .uint64: return "try \(r).readUInt64()"
        case .int128: return "try \(r).readInt128()"
        case .uint128: return "try \(r).readUInt128()"
        case .float16: return "try \(r).readFloat16()"
        case .float32: return "try \(r).readFloat32()"
        case .float64: return "try \(r).readFloat64()"
        case .bfloat16: return "try \(r).readBFloat16()"
        case .string: return "try \(r).readStringView()"
        case .uuid: return "try \(r).readUUID()"
        case .timestamp: return "try \(r).readTimestamp()"
        case .duration: return "try \(r).readDuration()"
        case .array:
            guard let element = type.arrayElement else {
                throw CodegenError.malformedType("array missing element type")
            }
            let elementReader = "_elementReader\(depth)"
            let inner = try viewReadExpression(
                for: element,
                reader: elementReader,
                depth: depth + 1
            )
            if let size = GenerateViewIndex.fixedWireSize(element) {
                let limits = GenerateViewIndex.fixedTypeLimits(element)
                var args = "elementSize: \(size)"
                if limits.depth > 0 {
                    args += ", nestedDepth: \(limits.depth)"
                }
                if limits.maxElements > 0 {
                    args += ", maxElementCount: \(limits.maxElements)"
                }
                return """
                    try \(r).readContiguousArrayView(\(args)) { \(elementReader) in
                    \(indent(inner))
                    }
                    """
            }
            var argList: [String] = []
            if GenerateViewIndex.hasBlock(element) {
                argList.append("leafElements: false")
            }
            if let validation = viewValidator(for: element, reader: elementReader) {
                argList.append("validating: " + validation)
            }
            let arguments = argList.isEmpty ? "" : "(\n\(indent(argList.joined(separator: ",\n")))\n)"
            return """
                try \(r).readArrayView\(arguments) { \(elementReader) in
                \(indent(inner))
                }
                """
        case .fixedArray:
            guard let element = type.fixedArrayElement, let count = type.fixedArraySize else {
                throw CodegenError.malformedType("fixedArray missing element type or size")
            }
            let elementReader = "_elementReader\(depth)"
            let inner = try viewReadExpression(
                for: element,
                reader: elementReader,
                depth: depth + 1
            )
            if let size = GenerateViewIndex.fixedWireSize(element) {
                let limits = GenerateViewIndex.fixedTypeLimits(element)
                var args = [
                    "count: \(count)",
                    "elementSize: \(size)",
                ]
                if limits.depth > 0 {
                    args.append("nestedDepth: \(limits.depth)")
                }
                if limits.maxElements > 0 {
                    args.append("maxElementCount: \(limits.maxElements)")
                }
                return """
                    try \(r).readContiguousFixedArrayView(
                    \(indent(args.joined(separator: ",\n")))
                    ) { \(elementReader) in
                    \(indent(inner))
                    }
                    """
            }
            var argList = ["count: \(count)"]
            if GenerateViewIndex.hasBlock(element) {
                argList.append("leafElements: false")
            }
            if let validation = viewValidator(for: element, reader: elementReader) {
                argList.append("validating: " + validation)
            }
            let arguments = argList.count == 1
                ? argList[0]
                : "\n" + indent(argList.joined(separator: ",\n")) + "\n"
            return """
                try \(r).readFixedArrayView(\(arguments)) { \(elementReader) in
                \(indent(inner))
                }
                """
        case .map:
            guard let key = type.mapKey, let value = type.mapValue else {
                throw CodegenError.malformedType("map missing key or value type")
            }
            let keyReader = "_keyReader\(depth)"
            let valueReader = "_valueReader\(depth)"
            let keyRead: String
            if key.kind == .string {
                keyRead = "try \(keyReader).readStringKey()"
            } else {
                keyRead = try viewReadExpression(for: key, reader: keyReader, depth: depth + 1)
            }
            let valueRead = try viewReadExpression(
                for: value,
                reader: valueReader,
                depth: depth + 1
            )
            let less: String
            switch key.kind {
            case .bool: less = "!$0 && $1"
            case .string: less = "$0 < $1"
            case .uuid: less = "BebopIndexEncoding.uuidLess($0, $1)"
            case .defined: less = "$0.rawValue < $1.rawValue"
            default: less = "$0 < $1"
            }
            var geometry = ""
            if let fences = GenerateViewIndex.mapFences(key: key, value: value) {
                let scalar = try packedMapValueClosure(value)
                geometry = "fences: BebopIndexFences(stride: \(fences.stride), signed: \(fences.signed), key: { \(fences.rawKey("$0")) }\(scalar)),\n    fromRawKey: { \(fences.fromRawKey("$0")) },\n    "
            }
            var validation = ""
            if let validateValue = viewValidator(for: value, reader: valueReader) {
                validation = "validatingValue: \(validateValue),\n"
            }
            return """
                try \(r).readMapView(
                    orderedBy: { \(less) },
                    \(geometry)leafValues: \(!GenerateViewIndex.hasBlock(value)),
                \(indent(validation + "key: { \(keyReader) in"))
                \(indent(keyRead, 2))
                    },
                    value: { \(valueReader) in
                \(indent(valueRead, 2))
                    }
                )
                """
        case .defined:
            guard let fqn = type.definedFqn else {
                throw CodegenError.malformedType("defined type missing fqn")
            }
            let nestedReader = "_nestedReader\(depth)"
            let name = NamingPolicy.fqnToTypeName(fqn)
            if SwiftGenerator.definitionMap[fqn]?.messageDef != nil {
                return "try \(name).readView(from: &\(r), nested: true)"
            }
            return "try \(r).readNested { \(nestedReader) in try \(name).readView(from: &\(nestedReader)) }"
        default:
            throw CodegenError.malformedType("unknown type kind \(kind.rawValue)")
        }
    }

    private static func viewValidator(for element: TypeDescriptor, reader: String) -> String? {
        guard let name = element.definedFqn,
              let definition = SwiftGenerator.definitionMap[name],
              definition.structDef != nil, definition.viewIndexId != nil,
              !GenerateViewIndex.fixed(definition)
        else { return nil }
        let type = NamingPolicy.fqnToTypeName(name)
        return """
            { \(reader) in
                try \(reader).readNested { nested in
                    try \(type).skipView(from: &nested)
                }
            }
            """
    }

    private static func packedMapValueClosure(_ type: TypeDescriptor) throws -> String {
        switch type.kind {
        case .bool:
            return ", scalar: { $0[$1] != 0 }"
        case .byte, .int8, .int16, .uint16, .int32, .uint32, .int64, .uint64, .int128, .uint128:
            let name = try swiftType(for: type)
            return ", scalar: { \(name)(littleEndian: $0.loadUnaligned(fromByteOffset: $1, as: \(name).self)) }"
        case .float16:
            return ", scalar: { Float16(bitPattern: UInt16(littleEndian: $0.loadUnaligned(fromByteOffset: $1, as: UInt16.self))) }"
        case .bfloat16:
            return ", scalar: { BFloat16(bitPattern: UInt16(littleEndian: $0.loadUnaligned(fromByteOffset: $1, as: UInt16.self))) }"
        case .float32:
            return ", scalar: { Float(bitPattern: UInt32(littleEndian: $0.loadUnaligned(fromByteOffset: $1, as: UInt32.self))) }"
        case .float64:
            return ", scalar: { Double(bitPattern: UInt64(littleEndian: $0.loadUnaligned(fromByteOffset: $1, as: UInt64.self))) }"
        case .uuid:
            return ", scalar: { $0.loadUnaligned(fromByteOffset: $1, as: BebopUUID.self) }"
        case .timestamp:
            return ", scalar: { BebopTimestamp(seconds: Int64(littleEndian: $0.loadUnaligned(fromByteOffset: $1, as: Int64.self)), nanoseconds: Int32(littleEndian: $0.loadUnaligned(fromByteOffset: $1 + 8, as: Int32.self)), offsetMs: Int32(littleEndian: $0.loadUnaligned(fromByteOffset: $1 + 12, as: Int32.self))) }"
        case .duration:
            return ", scalar: { Duration(secondsComponent: Int64(littleEndian: $0.loadUnaligned(fromByteOffset: $1, as: Int64.self)), attosecondsComponent: Int64(Int32(littleEndian: $0.loadUnaligned(fromByteOffset: $1 + 8, as: Int32.self))) * 1_000_000_000) }"
        case .defined:
            guard let fqn = type.definedFqn,
                  let baseKind = SwiftGenerator.definitionMap[fqn]?.enumDef?.baseType
            else { return "" }
            let enumName = NamingPolicy.fqnToTypeName(fqn)
            let baseType = try enumBaseType(baseKind)
            return ", scalar: { \(enumName)(rawValue: \(baseType)(littleEndian: $0.loadUnaligned(fromByteOffset: $1, as: \(baseType).self))) }"
        default:
            return ""
        }
    }

    // MARK: - Size expressions

    static func sizeExpression(for type: TypeDescriptor, value: String, depth: Int = 0) throws -> String {
        guard let kind = type.kind else {
            throw CodegenError.malformedType("missing type kind")
        }
        switch kind {
        case .bool: return "1"
        case .byte: return "1"
        case .int8: return "1"
        case .int16: return "2"
        case .uint16: return "2"
        case .int32: return "4"
        case .uint32: return "4"
        case .int64: return "8"
        case .uint64: return "8"
        case .int128: return "16"
        case .uint128: return "16"
        case .float16: return "2"
        case .float32: return "4"
        case .float64: return "8"
        case .bfloat16: return "2"
        case .string: return "(4 + \(value).utf8.count + 1)"
        case .uuid: return "16"
        case .timestamp: return "16"
        case .duration: return "12"
        case .array:
            guard let elem = type.arrayElement else {
                throw CodegenError.malformedType("array missing element type")
            }
            guard elem.kind != nil else {
                throw CodegenError.malformedType("array element missing type kind")
            }
            if let fixedSize = GenerateViewIndex.fixedWireSize(elem) {
                return fixedSize == 0 ? "4" : "(4 + \(value).count * \(fixedSize))"
            }
            let acc = "_acc\(depth)"
            let el = "_el\(depth)"
            let inner = try sizeExpression(for: elem, value: el, depth: depth + 1)
            return "(4 + \(value).reduce(0) { \(acc), \(el) in \(acc) + \(inner) })"
        case .fixedArray:
            guard let elem = type.fixedArrayElement else {
                throw CodegenError.malformedType("fixedArray missing element type")
            }
            guard elem.kind != nil else {
                throw CodegenError.malformedType("fixedArray element missing type kind")
            }
            guard let size = type.fixedArraySize else {
                throw CodegenError.malformedType("fixedArray missing size")
            }
            if let fixedSize = GenerateViewIndex.fixedWireSize(elem) {
                guard let count = Int(exactly: size) else {
                    throw CodegenError.malformedType("fixedArray size exceeds Int")
                }
                let (result, overflow) = count.multipliedReportingOverflow(by: fixedSize)
                guard !overflow else {
                    throw CodegenError.malformedType("fixedArray encoded size exceeds Int")
                }
                return "\(result)"
            }
            let acc = "_acc\(depth)"
            let idx = "_i\(depth)"
            let inner = try sizeExpression(for: elem, value: "\(value)[\(idx)]", depth: depth + 1)
            if inner.contains("[\(idx)]") {
                return "(0..<\(size)).reduce(0) { \(acc), \(idx) in \(acc) + \(inner) }"
            } else {
                return "(\(size) * \(inner))"
            }
        case .map:
            guard let key = type.mapKey else {
                throw CodegenError.malformedType("map missing key type")
            }
            guard let val = type.mapValue else {
                throw CodegenError.malformedType("map missing value type")
            }
            guard key.kind != nil else {
                throw CodegenError.malformedType("map key missing type kind")
            }
            guard val.kind != nil else {
                throw CodegenError.malformedType("map value missing type kind")
            }
            if let kSize = GenerateViewIndex.fixedWireSize(key),
               let vSize = GenerateViewIndex.fixedWireSize(val)
            {
                let entrySize = kSize + vSize
                return entrySize == 0 ? "4" : "(4 + \(value).count * \(entrySize))"
            }
            let acc = "_acc\(depth)"
            let kv = "_kv\(depth)"
            let k = "_k\(depth)"
            let v = "_v\(depth)"
            let keyExpr: String
            if key.kind == .string {
                keyExpr = "(5 + \(k).utf8Count)"
            } else {
                keyExpr = try sizeExpression(for: key, value: k, depth: depth + 1)
            }
            let valExpr = try sizeExpression(for: val, value: v, depth: depth + 1)
            let kBind = keyExpr.contains(k) ? k : "_"
            let vBind = valExpr.contains(v) ? v : "_"
            return
                "(4 + \(value).reduce(0) { \(acc), \(kv) in let (\(kBind), \(vBind)) = \(kv); return \(acc) + \(keyExpr) + \(valExpr) })"
        case .defined:
            if let fixedSize = GenerateViewIndex.fixedWireSize(type) {
                return "\(fixedSize)"
            }
            return "\(value).encodedSize"
        default:
            throw CodegenError.malformedType("unknown type kind \(kind.rawValue)")
        }
    }

    static func fixedSize(for type: TypeDescriptor) -> Int? {
        GenerateViewIndex.fixedWireSize(type)
    }

    static func scalarSize(_ kind: TypeKind) -> UInt32? {
        switch kind {
        case .bool, .byte, .int8: 1
        case .int16, .uint16, .float16, .bfloat16: 2
        case .int32, .uint32, .float32: 4
        case .int64, .uint64, .float64: 8
        case .int128, .uint128: 16
        case .uuid: 16
        case .timestamp: 16
        case .duration: 12
        default: nil
        }
    }

    static func enumScalarSize(_ kind: TypeKind) throws -> Int {
        switch kind {
        case .byte, .int8: return 1
        case .int16, .uint16: return 2
        case .int32, .uint32: return 4
        case .int64, .uint64: return 8
        default:
            throw CodegenError.malformedDefinition("unsupported enum base type \(kind.rawValue)")
        }
    }

    static func isBulkScalar(_ kind: TypeKind) -> Bool {
        switch kind {
        case .byte, .int8, .int16, .uint16, .int32, .uint32,
             .int64, .uint64, .int128, .uint128,
             .float16, .float32, .float64, .bfloat16, .uuid:
            true
        default:
            false
        }
    }

    static func enumBaseType(_ kind: TypeKind) throws -> String {
        switch kind {
        case .byte: return "UInt8"
        case .int8: return "Int8"
        case .int16: return "Int16"
        case .uint16: return "UInt16"
        case .int32: return "Int32"
        case .uint32: return "UInt32"
        case .int64: return "Int64"
        case .uint64: return "UInt64"
        default:
            throw CodegenError.malformedDefinition("unsupported enum base type \(kind.rawValue)")
        }
    }

    static func enumReadMethod(_ kind: TypeKind) throws -> String {
        switch kind {
        case .byte: return "readByte"
        case .int8: return "readInt8"
        case .int16: return "readInt16"
        case .uint16: return "readUInt16"
        case .int32: return "readInt32"
        case .uint32: return "readUInt32"
        case .int64: return "readInt64"
        case .uint64: return "readUInt64"
        default:
            throw CodegenError.malformedDefinition("unsupported enum base type \(kind.rawValue)")
        }
    }

    static func enumWriteMethod(_ kind: TypeKind) throws -> String {
        switch kind {
        case .byte: return "writeByte"
        case .int8: return "writeInt8"
        case .int16: return "writeInt16"
        case .uint16: return "writeUInt16"
        case .int32: return "writeInt32"
        case .uint32: return "writeUInt32"
        case .int64: return "writeInt64"
        case .uint64: return "writeUInt64"
        default:
            throw CodegenError.malformedDefinition("unsupported enum base type \(kind.rawValue)")
        }
    }
}
