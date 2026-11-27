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
    @TaskLocal static var definitionMap: [String: DefinitionDescriptor] = [:]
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
            return try "[\(swiftType(for: key)): \(swiftType(for: val))]"
        case .defined:
            guard let fqn = type.definedFqn else {
                throw CodegenError.malformedType("defined type missing fqn")
            }
            return NamingPolicy.fqnToTypeName(fqn)
        default:
            throw CodegenError.malformedType("unknown type kind \(kind.rawValue)")
        }
    }

    static func readExpression(
        for type: TypeDescriptor,
        reader r: String = "reader",
        depth: Int = 0,
        bounded: Bool = false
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
        case .string: return "try \(r).readString(bounded: \(bounded))"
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
            if elemKind == .byte {
                return "try \(r).readByteArray(bounded: \(bounded))"
            }
            let elemType = try swiftType(for: elem)
            if isBulkScalar(elemKind) {
                return "try \(r).readLengthPrefixedArray(of: \(elemType).self)"
            }
            let elementReader = "_elementReader\(depth)"
            let inner = try readExpression(
                for: elem,
                reader: elementReader,
                depth: depth + 1,
                bounded: true
            )
            return """
                try \(r).readDynamicArray(stride: \(stride(for: elem))) { \(elementReader) in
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
                depth: depth + 1,
                bounded: true
            )
            return """
                (try \(r).readFixedInlineArray(stride: \(stride(for: elem))) { \(elementReader) in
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
            let keyReader = "_keyReader\(depth)"
            let valueReader = "_valueReader\(depth)"
            let keyRead = try readExpression(
                for: mapKey, reader: keyReader, depth: depth + 1, bounded: true
            )
            let valueRead = try readExpression(
                for: mapValue, reader: valueReader, depth: depth + 1, bounded: true
            )
            return """
                try \(r).readDynamicMap(
                    keyStride: \(stride(for: mapKey)), valueStride: \(stride(for: mapValue)),
                    less: BebopMapOrder.less,
                    key: { \(keyReader) in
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
        depth: Int = 0,
        bounded: Bool = false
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
        case .string: return "\(w).writeString(\(value), bounded: \(bounded))"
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
            if elemKind == .byte, bounded {
                return "\(w).writeBytes(\(value))"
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
                depth: depth + 1,
                bounded: true
            )
            return """
                \(w).writeDynamicArray(\(value), variable: \(fixedSize(for: elem) == nil)) { \(elementWriter), \(element) in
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
                depth: depth + 1,
                bounded: true
            )
            return """
                \(w).writeFixedInlineArray(\(value), variable: \(fixedSize(for: elem) == nil)) { \(elementWriter), \(element) in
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
            let keyWrite = try writeExpression(
                for: key, value: keyValue, writer: entryWriter, depth: depth + 1, bounded: true
            )
            let valueWrite = try writeExpression(
                for: val, value: mappedValue, writer: entryWriter, depth: depth + 1, bounded: true
            )
            return """
                \(w).writeDynamicMap(
                    \(value), variableKeys: \(fixedSize(for: key) == nil),
                    variableValues: \(fixedSize(for: val) == nil), less: BebopMapOrder.less,
                    key: { \(entryWriter), \(keyValue) in
                \(indent(keyWrite, 2))
                    },
                    value: { \(entryWriter), \(mappedValue) in
                \(indent(valueWrite, 2))
                    }
                )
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
            return try "BebopMapView<\(viewType(for: key)), \(viewType(for: value))>"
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
        depth: Int = 0,
        bounded: Bool = false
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
        case .string: return "try \(r).readStringView(bounded: \(bounded))"
        case .uuid: return "try \(r).readUUID()"
        case .timestamp: return "try \(r).readTimestamp()"
        case .duration: return "try \(r).readDuration()"
        case .array, .fixedArray:
            guard let element = type.arrayElement ?? type.fixedArrayElement,
                  let elementKind = element.kind else {
                throw CodegenError.malformedType("array missing element type")
            }
            if kind == .array, elementKind == .byte {
                return "try \(r).readByteArrayView(bounded: \(bounded))"
            }
            var count = ""
            if kind == .fixedArray {
                guard let size = type.fixedArraySize else {
                    throw CodegenError.malformedType("fixedArray missing size")
                }
                count = "count: \(size), "
            }
            let elementReader = "_elementReader\(depth)"
            let inner = try viewReadExpression(
                for: element, reader: elementReader, depth: depth + 1, bounded: true
            )
            return """
                try \(r).readArrayView(\(count)stride: \(stride(for: element))\(columnValidationArgument(for: element, label: "elementValidation"))) { \(elementReader) in
                \(indent(inner))
                }
                """
        case .map:
            guard let key = type.mapKey, let value = type.mapValue else {
                throw CodegenError.malformedType("map missing key or value type")
            }
            let valueReader = "_valueReader\(depth)"
            let keyType: String
            if key.kind == .string {
                keyType = "BebopStringView"
            } else {
                keyType = try swiftType(for: key)
            }
            let valueRead = try viewReadExpression(
                for: value,
                reader: valueReader,
                depth: depth + 1,
                bounded: true
            )
            return """
                try \(r).readMapView(
                    key: \(keyType).self, valueStride: \(stride(for: value))\(columnValidationArgument(for: value, label: "valueValidation")),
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
            return "try \(r).readNested { \(nestedReader) in try \(NamingPolicy.fqnToTypeName(fqn)).readView(from: &\(nestedReader)) }"
        default:
            throw CodegenError.malformedType("unknown type kind \(kind.rawValue)")
        }
    }

    // MARK: - Size expressions

    static func sizeExpression(
        for type: TypeDescriptor, value: String, bounded: Bool = false
    ) throws -> String {
        if let size = fixedSize(for: type) { return String(size) }
        switch type.kind {
        case .string:
            let overhead = bounded ? 1 : 5
            return "(\(overhead) + \(value).utf8.count)"
        case .array:
            guard let element = type.arrayElement else {
                throw CodegenError.malformedType("array missing element")
            }
            if element.kind == .byte, bounded {
                return "\(value).count"
            }
            if let stride = fixedSize(for: element) {
                return "(4 + \(value).count * \(stride))"
            }
            let inner = try sizeExpression(for: element, value: "_el", bounded: true)
            return "(4 + 4 * \(value).count + \(value).reduce(0) { _acc, _el in _acc + \(inner) })"
        case .fixedArray:
            guard let element = type.fixedArrayElement, let count = type.fixedArraySize else {
                throw CodegenError.malformedType("fixedArray missing element or size")
            }
            let inner = try sizeExpression(for: element, value: "\(value)[_i]", bounded: true)
            return "(\(4 * UInt64(count)) + (0..<\(count)).reduce(0) { _acc, _i in _acc + \(inner) })"
        case .map:
            guard let key = type.mapKey, let element = type.mapValue else {
                throw CodegenError.malformedType("map missing key or value")
            }
            if let keySize = fixedSize(for: key), let valueSize = fixedSize(for: element) {
                return "(4 + \(value).count * \(keySize + valueSize))"
            }
            let overhead = [key, element].filter { fixedSize(for: $0) == nil }.count * 4
            let keyExpr = try sizeExpression(for: key, value: "_k", bounded: true)
            let valExpr = try sizeExpression(for: element, value: "_v", bounded: true)
            let kBind = keyExpr.contains("_k") ? "_k" : "_"
            let vBind = valExpr.contains("_v") ? "_v" : "_"
            return "(4 + \(overhead) * \(value).count + \(value).reduce(0) { _acc, _kv in let (\(kBind), \(vBind)) = _kv; return _acc + \(keyExpr) + \(valExpr) })"
        case .defined:
            return "\(value).encodedSize"
        default:
            throw CodegenError.malformedType("missing encoded size")
        }
    }

    static func stride(for type: TypeDescriptor) -> String {
        fixedSize(for: type).map { String($0) } ?? "nil"
    }

    private static func columnValidationArgument(for type: TypeDescriptor, label: String) -> String {
        if type.kind == .string {
            return ", \(label): .strings"
        }
        guard let limits = packedLimits(for: type) else { return "" }
        if limits.depth == 0, limits.collection == 0 {
            return ", \(label): .scalar"
        }
        return ", \(label): .packed(.init(maxCollectionElements: \(limits.collection), maxDepth: \(limits.depth)))"
    }

    private static func packedLimits(for type: TypeDescriptor) -> (depth: UInt16, collection: UInt32)? {
        guard let kind = type.kind else { return nil }
        if kind == .bool || isBulkScalar(kind) { return (0, 0) }
        switch kind {
        case .fixedArray:
            guard let count = type.fixedArraySize, let element = type.fixedArrayElement else {
                return nil
            }
            if count == 0 { return (0, 0) }
            guard let limits = packedLimits(for: element) else { return nil }
            return (limits.depth, max(count, limits.collection))
        case .defined:
            guard let fqn = type.definedFqn else { return nil }
            if fqn == "bebop.Empty" { return (1, 0) }
            guard let definition = definitionMap[fqn] else { return nil }
            if definition.enumDef != nil { return (1, 0) }
            guard let body = definition.structDef else { return nil }
            var depth: UInt16 = 0
            var collection: UInt32 = 0
            for field in body.fields ?? [] {
                guard let type = field.type, let limits = packedLimits(for: type) else { return nil }
                depth = max(depth, limits.depth)
                collection = max(collection, limits.collection)
            }
            guard depth < UInt16.max else { return nil }
            return (depth + 1, collection)
        default:
            return nil
        }
    }

    static func fixedSize(for type: TypeDescriptor) -> Int? {
        guard let kind = type.kind else { return nil }
        if let size = scalarSize(kind) { return Int(size) }
        switch kind {
        case .fixedArray:
            guard let element = type.fixedArrayElement, let count = type.fixedArraySize else {
                return nil
            }
            if count == 0 { return 0 }
            guard let stride = fixedSize(for: element) else { return nil }
            let (size, overflow) = Int(count).multipliedReportingOverflow(by: stride)
            if overflow { return nil }
            return size
        case .defined:
            guard let fqn = type.definedFqn else { return nil }
            if fqn == "bebop.Empty" { return 0 }
            guard let definition = definitionMap[fqn] else { return nil }
            if let base = definition.enumDef?.baseType {
                return scalarSize(base).map(Int.init)
            }
            guard let body = definition.structDef else { return nil }
            if let size = body.fixedSize, size != 0 { return Int(size) }
            var size = 0
            for field in body.fields ?? [] {
                guard let type = field.type, let width = fixedSize(for: type) else { return nil }
                size += width
            }
            return size
        default:
            return nil
        }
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
