import BebopPlugin

enum GenerateViewIndex {
    static func viewInitializers(
        record: String, visibility: String, expectsRoot: Bool = true, open: [String]? = nil
    ) -> [String] {
        let rootArgument = expectsRoot ? "" : ", expectsRoot: false"
        let open = open ?? [
            "var reader = try BebopViewReader(",
            "    encoded, index: index, schemaID: \(record).viewIndexID, mapLookup: mapLookup, limits: limits\(rootArgument))",
            "self = try \(record).readView(from: &reader)",
            "try reader.finishIndexed()",
        ]
        let openBody = open.map { indent($0) }.joined(separator: "\n")
        return [
            """
            \(visibility)init(
                _ bytes: [UInt8], index: BebopViewIndexInput? = nil,
                mapLookup: BebopMapLookup? = nil, limits: BebopDecodeLimits = .default
            ) throws {
                try self.init(BebopView(bytes), index: index, mapLookup: mapLookup, limits: limits)
            }
            """,
            """
            \(visibility)init(
                _ encoded: BebopView, index: BebopViewIndexInput? = nil,
                mapLookup: BebopMapLookup? = nil, limits: BebopDecodeLimits = .default
            ) throws {
            \(openBody)
            }
            """,
        ]
    }

    static func declarations(id: UInt128, visibility: String, lines: [String]) -> [String] {
        let body = lines.map { indent($0) }.joined(separator: "\n")
        return [
            "\(visibility)static var viewIndexID: UInt128 { 0x\(String(id, radix: 16)) }",
            """
            \(visibility)func _encode(
                to writer: inout BebopWriter,
                index: inout BebopWriter,
                state: inout BebopIndexEncoding
            ) throws -> UInt32 {
            \(body)
            }
            """,
        ]
    }

    static func fixed(_ definition: DefinitionDescriptor) -> Bool {
        guard let record = definition.structDef else { return false }
        return (record.fixedSize ?? 0) != 0 || (record.fields ?? []).allSatisfy {
            guard let type = $0.type else { return false }
            return zeroWireSize(type)
        }
    }

    private static func zeroWireSize(_ type: TypeDescriptor) -> Bool {
        if let element = type.fixedArrayElement {
            return zeroWireSize(element)
        }
        guard let name = type.definedFqn, let record = SwiftGenerator.definitionMap[name]?.structDef,
              (record.fixedSize ?? 0) == 0
        else {
            return false
        }
        return (record.fields ?? []).allSatisfy {
            guard let fieldType = $0.type else { return false }
            return zeroWireSize(fieldType)
        }
    }

    static func mapFences(
        key: TypeDescriptor, value: TypeDescriptor
    ) -> (stride: Int, signed: Bool, rawKey: (String) -> String, fromRawKey: (String) -> String)? {
        var kind = key.kind
        let isEnum = kind == .defined
        var enumName = ""
        if kind == .defined, let fqn = key.definedFqn {
            kind = SwiftGenerator.definitionMap[fqn]?.enumDef?.baseType
            enumName = NamingPolicy.fqnToTypeName(fqn)
        }
        guard (kind == .int32 || kind == .uint32), let width = fixedWireSize(value),
              UInt64(width) <= UInt64(UInt32.max) - 4
        else {
            return nil
        }
        let signed = kind == .int32
        let rawKey: (String) -> String = { key in
            let raw = isEnum ? "\(key).rawValue" : key
            return signed ? "UInt32(bitPattern: \(raw))" : raw
        }
        let fromRawKey: (String) -> String = { raw in
            let base = signed ? "Int32(bitPattern: \(raw))" : raw
            return isEnum ? "\(enumName)(rawValue: \(base))" : base
        }
        return (width + 4, signed, rawKey, fromRawKey)
    }

    static func field(_ type: TypeDescriptor, value: String, row: Int) throws -> [String] {
        let entries = [
            "let offset = try state.position(writer.position)",
        ] + (try write(type, value: value, result: "link", depth: 0)) + [
            "state.record(record, row: \(row), offset: offset, child: link, in: &index)",
        ]
        return ["do {\n" + entries.map { indent($0) }.joined(separator: "\n") + "\n}"]
    }

    static func reserveRecord(fields: Int) -> String {
        "let record = try state.reserve(.records, count: \(fields + 1), in: &index)"
    }

    static func finishRecord(fields: Int) -> String {
        "state.record(record, row: \(fields), offset: try state.position(writer.position), child: BebopIndexEncoding.none, in: &index)"
    }

    static func write(
        _ type: TypeDescriptor, value: String, result: String, depth: Int
    ) throws -> [String] {
        guard hasBlock(type) else {
            return [
                try TypeMapper.writeExpression(for: type, value: value),
                "let \(result) = BebopIndexEncoding.none",
            ]
        }
        if type.kind == .defined {
            return ["let \(result) = try \(value)._encode(to: &writer, index: &index, state: &state)"]
        }
        var lines: [String]
        if type.kind == .map {
            lines = try map(type, value: value, depth: depth)
        } else {
            lines = try array(type, value: value, depth: depth)
        }
        lines.append("\(result) = block.offset")
        let body = lines.map { indent($0) }.joined(separator: "\n")
        return ["let \(result): UInt32", "do {\n\(body)\n}"]
    }

    private static func array(_ type: TypeDescriptor, value: String, depth: Int) throws -> [String] {
        let dynamic = type.kind == .array
        guard let element = dynamic ? type.arrayElement : type.fixedArrayElement else {
            throw CodegenError.malformedType("array missing element")
        }
        let row = "_bebopRow\(depth)"
        let item = "_bebopItem\(depth)"
        var lines: [String] = []
        if dynamic {
            lines.append("let count = \(value).count")
            lines.append("guard UInt64(count) < UInt64(UInt32.max) else { throw BebopIndexError.sizeOverflow }")
            lines.append("writer.writeArrayLength(UInt32(count))")
        } else if let count = type.fixedArraySize {
            lines.append("let count = \(count)")
        } else {
            throw CodegenError.malformedType("fixed array missing count")
        }
        let kind = hasBlock(element) ? "records" : "offsets"
        lines.append("let block = try state.reserve(.\(kind), count: count + 1, in: &index)")
        let body = [
            "let \(item) = \(value)[\(row)]",
            "let start = try state.position(writer.position)",
        ] + (try write(element, value: item, result: "child", depth: depth + 1)) + [
            "state.record(block, row: \(row), offset: start, child: child, in: &index)",
        ]
        lines.append("for \(row) in 0..<count {\n" + body.map { indent($0) }.joined(separator: "\n") + "\n}")
        lines.append("state.record(block, row: count, offset: try state.position(writer.position), child: BebopIndexEncoding.none, in: &index)")
        return lines
    }

    private static func map(_ type: TypeDescriptor, value: String, depth: Int) throws -> [String] {
        guard let key = type.mapKey, let element = type.mapValue else {
            throw CodegenError.malformedType("map missing key or value")
        }
        let row = "_bebopRow\(depth)"
        let entry = "_bebopEntry\(depth)"
        var lines = [
            "let count = \(value).count",
            "guard UInt64(count) < UInt64(UInt32.max) else { throw BebopIndexError.sizeOverflow }",
            "writer.writeMapLength(UInt32(count))",
        ]
        let fences = mapFences(key: key, value: element)
        let keyWrite = try TypeMapper.writeMapKey(key, value: "\(entry).key")
        let leafValues = !hasBlock(element)
        let body: [String]
        if let fences {
            lines.append("let block = try state.reserve(.integerFences, count: (count + 7) / 8, in: &index)")
            var raw = fences.rawKey("\(entry).key")
            if fences.signed { raw += " ^ 0x8000_0000" }
            body = [
                "if \(row) % 8 == 0 {",
                "    state.word(block, row: \(row) / 8, member: 0, value: \(raw), in: &index)",
                "}",
                keyWrite,
                try TypeMapper.writeExpression(for: element, value: "\(entry).value"),
            ]
        } else if leafValues {
            lines.append("let block = try state.reserve(.offsets, count: count + 1, in: &index)")
            body = [
                "state.word(block, row: \(row), member: 0, value: try state.position(writer.position), in: &index)",
                keyWrite,
                try TypeMapper.writeExpression(for: element, value: "\(entry).value"),
            ]
        } else {
            lines.append("let block = try state.reserve(.mapEntries, count: count + 1, in: &index)")
            body = [
                "state.word(block, row: \(row), member: 0, value: try state.position(writer.position), in: &index)",
                keyWrite,
                "state.word(block, row: \(row), member: 1, value: try state.position(writer.position), in: &index)",
            ] + (try write(element, value: "\(entry).value", result: "child", depth: depth + 1)) + [
                "state.link(block, row: \(row), member: 2, child: child, in: &index)",
            ]
        }
        let compare: String
        switch key.kind {
        case .bool:
            compare = "!$0 && $1"
        case .uuid:
            compare = "BebopIndexEncoding.uuidLess($0, $1)"
        case .defined:
            compare = "$0.rawValue < $1.rawValue"
        default:
            compare = "$0 < $1"
        }
        var call = "BebopIndexEncoding.forEachSortedEntry"
        if fences == nil {
            call = "try " + call
        }
        let loop = "\(call)(\(value), orderedBy: { \(compare) }) { \(row), \(entry) in\n"
        lines.append(loop + body.map { indent($0) }.joined(separator: "\n") + "\n}")
        if fences == nil {
            lines.append("state.word(block, row: count, member: 0, value: try state.position(writer.position), in: &index)")
        }
        return lines
    }

    static func hasBlock(_ type: TypeDescriptor) -> Bool {
        switch type.kind {
        case .defined:
            guard let name = type.definedFqn, let definition = SwiftGenerator.definitionMap[name] else {
                return false
            }
            return definition.viewIndexId != nil && !fixed(definition)
        case .array, .fixedArray:
            guard let element = type.arrayElement ?? type.fixedArrayElement else { return false }
            return fixedWireSize(element) == nil
        case .map:
            return true
        default:
            return false
        }
    }

    static func fixedWireSize(_ type: TypeDescriptor) -> Int? {
        if let kind = type.kind, let size = TypeMapper.scalarSize(kind) { return Int(size) }
        if let element = type.fixedArrayElement, let count = type.fixedArraySize,
           let width = fixedWireSize(element), let countInt = Int(exactly: count)
        {
            let (size, overflow) = width.multipliedReportingOverflow(by: countInt)
            return overflow ? nil : size
        }
        if let name = type.definedFqn, let definition = SwiftGenerator.definitionMap[name] {
            if let base = definition.enumDef?.baseType, let size = TypeMapper.scalarSize(base) {
                return Int(size)
            }
            if fixed(definition) {
                return Int(exactly: definition.structDef?.fixedSize ?? 0)
            }
        }
        return nil
    }

    /// Computes nested decode depth and maximum inner fixed-array element count for a fixed-width type.
    static func fixedTypeLimits(_ type: TypeDescriptor) -> (depth: Int, maxElements: UInt32) {
        guard let kind = type.kind else { return (0, 0) }
        switch kind {
        case .fixedArray:
            guard let element = type.fixedArrayElement, let count = type.fixedArraySize, count > 0 else {
                return (0, 0)
            }
            let inner = fixedTypeLimits(element)
            return (inner.depth, max(count, inner.maxElements))
        case .defined:
            guard let fqn = type.definedFqn, let definition = SwiftGenerator.definitionMap[fqn] else {
                return (1, 0)
            }
            if definition.enumDef != nil {
                return (1, 0)
            }
            guard let structDef = definition.structDef else { return (1, 0) }
            let fields = structDef.fields ?? []
            let scalarSize = structDef.fixedSize ?? 0
            let scalarFields = scalarSize != 0 && fields.allSatisfy { field in
                guard let fieldKind = field.type?.kind else { return false }
                return TypeMapper.scalarSize(fieldKind) != nil
            }
            if scalarFields {
                return (1, 0)
            }
            var maxDepth = 0
            var maxElements: UInt32 = 0
            for field in fields {
                if let fieldType = field.type {
                    let inner = fixedTypeLimits(fieldType)
                    maxDepth = max(maxDepth, inner.depth)
                    maxElements = max(maxElements, inner.maxElements)
                }
            }
            return (1 + maxDepth, maxElements)
        default:
            return (0, 0)
        }
    }
}
