import BebopPlugin

enum CollectionConformance {
    static func containsFixedArray(_ type: TypeDescriptor) -> Bool {
        switch type.kind {
        case .fixedArray:
            return true
        case .array:
            return type.arrayElement.map(containsFixedArray) ?? false
        case .map:
            return type.mapValue.map(containsFixedArray) ?? false
        default:
            return false
        }
    }

    static func containsStringMap(_ type: TypeDescriptor) -> Bool {
        switch type.kind {
        case .array:
            return type.arrayElement.map(containsStringMap) ?? false
        case .fixedArray:
            return type.fixedArrayElement.map(containsStringMap) ?? false
        case .map:
            return type.mapKey?.kind == .string || (type.mapValue.map(containsStringMap) ?? false)
        default:
            return false
        }
    }

    static func requiresCustomCoding(_ type: TypeDescriptor) -> Bool {
        containsFixedArray(type) || containsStringMap(type)
    }

    // MARK: - Equatable & Hashable

    static func equalityLines(
        type: TypeDescriptor, lhs: String, rhs: String, depth: Int = 0
    ) throws -> [String] {
        guard containsFixedArray(type) else {
            return ["if \(lhs) != \(rhs) {", "    return false", "}"]
        }
        if type.kind == .fixedArray {
            guard let size = type.fixedArraySize, let element = type.fixedArrayElement else {
                throw CodegenError.malformedType("fixed array missing size or element type")
            }
            let index = "_i\(depth)"
            let body = try equalityLines(
                type: element, lhs: "\(lhs)[\(index)]", rhs: "\(rhs)[\(index)]", depth: depth + 1
            )
            return ["for \(index) in 0..<\(size) {"] + body.map { "    " + $0 } + ["}"]
        }
        let body: [String]
        if type.kind == .array, let element = type.arrayElement {
            let index = "_i\(depth)"
            body = ["for \(index) in \(lhs).indices {"]
                + (try equalityLines(
                    type: element, lhs: "\(lhs)[\(index)]", rhs: "\(rhs)[\(index)]", depth: depth + 1
                )).map { "    " + $0 }
                + ["}"]
        } else if type.kind == .map, let value = type.mapValue {
            let key = "_key\(depth)"
            let left = "_left\(depth)"
            let right = "_right\(depth)"
            body = [
                "for (\(key), \(left)) in \(lhs) {",
                "    guard let \(right) = \(rhs)[\(key)] else {",
                "        return false",
                "    }",
            ] + (try equalityLines(type: value, lhs: left, rhs: right, depth: depth + 1))
                .map { "    " + $0 } + ["}"]
        } else {
            throw CodegenError.malformedType("collection missing element type")
        }
        return ["if \(lhs).count != \(rhs).count {", "    return false", "}"] + body
    }

    static func hashLines(
        type: TypeDescriptor, value: String, hasher: String = "hasher", depth: Int = 0
    ) throws -> [String] {
        guard containsFixedArray(type) else {
            return ["\(hasher).combine(\(value))"]
        }
        if type.kind == .fixedArray {
            guard let size = type.fixedArraySize, let element = type.fixedArrayElement else {
                throw CodegenError.malformedType("fixed array missing size or element type")
            }
            let index = "_i\(depth)"
            let body = try hashLines(
                type: element, value: "\(value)[\(index)]", hasher: hasher, depth: depth + 1
            )
            return ["for \(index) in 0..<\(size) {"] + body.map { "    " + $0 } + ["}"]
        }
        if type.kind == .array, let element = type.arrayElement {
            let item = "_item\(depth)"
            return ["\(hasher).combine(\(value).count)", "for \(item) in \(value) {"]
                + (try hashLines(type: element, value: item, hasher: hasher, depth: depth + 1))
                    .map { "    " + $0 } + ["}"]
        }
        if type.kind == .map, let element = type.mapValue {
            let key = "_key\(depth)"
            let item = "_item\(depth)"
            let entryHasher = "_entryHasher\(depth)"
            let combined = "_combined\(depth)"
            return [
                "do {",
            ] + ([
                "var \(combined) = 0",
                "for (\(key), \(item)) in \(value) {",
                "    var \(entryHasher) = Hasher()",
                "    \(entryHasher).combine(\(key))",
            ] + (try hashLines(type: element, value: item, hasher: entryHasher, depth: depth + 1))
                .map { "    " + $0 } + [
                    "    \(combined) ^= \(entryHasher).finalize()",
                    "}",
                    "\(hasher).combine(\(value).count)",
                    "\(hasher).combine(\(combined))",
                ]).map { indent($0) } + ["}"]
        }
        throw CodegenError.malformedType("collection missing element type")
    }

    // MARK: - Codable (unified for top-level and nested collections, no superEncoder/superDecoder)

    static func encodeFieldLines(
        type: TypeDescriptor, value: String, key: String, container: String = "container"
    ) throws -> [String] {
        let local = "_container0"
        if type.kind == .array || type.kind == .fixedArray {
            return ["var \(local) = \(container).nestedUnkeyedContainer(forKey: .\(key))"]
                + (try encodeUnkeyedElements(type: type, value: value, container: local, depth: 0))
        }
        if type.kind == .map, type.mapKey?.kind == .string {
            return ["var \(local) = \(container).nestedContainer(keyedBy: _BebopDictionaryKey.self, forKey: .\(key))"]
                + (try encodeStringMapEntries(type: type, value: value, container: local, depth: 0))
        }
        if type.kind == .map {
            return ["var \(local) = \(container).nestedUnkeyedContainer(forKey: .\(key))"]
                + (try encodeUnkeyedMapEntries(type: type, value: value, container: local, depth: 0))
        }
        throw CodegenError.malformedType("unsupported custom coding field type")
    }

    private static func encodeUnkeyedElements(
        type: TypeDescriptor, value: String, container: String, depth: Int
    ) throws -> [String] {
        guard let element = type.arrayElement ?? type.fixedArrayElement else {
            throw CodegenError.malformedType("collection missing element type")
        }
        let index = "_i\(depth)"
        let item = "\(value)[\(index)]"
        let body = try encodeIntoUnkeyed(type: element, value: item, container: container, depth: depth)
        return ["for \(index) in \(value).indices {"] + body.map { indent($0) } + ["}"]
    }

    private static func encodeIntoUnkeyed(
        type: TypeDescriptor, value: String, container: String, depth: Int
    ) throws -> [String] {
        guard requiresCustomCoding(type) else {
            return ["try \(container).encode(\(value))"]
        }
        let next = "_container\(depth + 1)"
        if type.kind == .array || type.kind == .fixedArray {
            return ["var \(next) = \(container).nestedUnkeyedContainer()"]
                + (try encodeUnkeyedElements(type: type, value: value, container: next, depth: depth + 1))
        }
        if type.kind == .map, type.mapKey?.kind == .string {
            return ["var \(next) = \(container).nestedContainer(keyedBy: _BebopDictionaryKey.self)"]
                + (try encodeStringMapEntries(type: type, value: value, container: next, depth: depth + 1))
        }
        if type.kind == .map {
            return ["var \(next) = \(container).nestedUnkeyedContainer()"]
                + (try encodeUnkeyedMapEntries(type: type, value: value, container: next, depth: depth + 1))
        }
        throw CodegenError.malformedType("unsupported custom coding element type")
    }

    private static func encodeStringMapEntries(
        type: TypeDescriptor, value: String, container: String, depth: Int
    ) throws -> [String] {
        guard let valueType = type.mapValue else {
            throw CodegenError.malformedType("map missing value type")
        }
        let key = "_key\(depth)"
        let item = "_value\(depth)"
        let seen = "_keys\(depth)"
        let spelling = "_spelling\(depth)"
        let dictKey = "_BebopDictionaryKey(stringValue: \(spelling))"
        let valueLines: [String]
        if !requiresCustomCoding(valueType) {
            valueLines = ["try \(container).encode(\(item), forKey: \(dictKey))"]
        } else {
            let next = "_container\(depth + 1)"
            if valueType.kind == .array || valueType.kind == .fixedArray {
                valueLines = ["var \(next) = \(container).nestedUnkeyedContainer(forKey: \(dictKey))"]
                    + (try encodeUnkeyedElements(type: valueType, value: item, container: next, depth: depth + 1))
            } else if valueType.kind == .map, valueType.mapKey?.kind == .string {
                valueLines = ["var \(next) = \(container).nestedContainer(keyedBy: _BebopDictionaryKey.self, forKey: \(dictKey))"]
                    + (try encodeStringMapEntries(type: valueType, value: item, container: next, depth: depth + 1))
            } else if valueType.kind == .map {
                valueLines = ["var \(next) = \(container).nestedUnkeyedContainer(forKey: \(dictKey))"]
                    + (try encodeUnkeyedMapEntries(type: valueType, value: item, container: next, depth: depth + 1))
            } else {
                throw CodegenError.malformedType("unsupported custom coding map value type")
            }
        }
        return [
            "var \(seen) = Set<Swift.String>(minimumCapacity: \(value).count)",
            "for (\(key), \(item)) in \(value) {",
            "    let \(spelling) = \(key).string",
            "    guard \(seen).insert(\(spelling)).inserted else {",
            "        throw EncodingError.invalidValue(\(spelling), .init(codingPath: \(container).codingPath, debugDescription: \"Bebop map keys collide as Swift strings\"))",
            "    }",
        ] + valueLines.map { indent($0) } + ["}"]
    }

    private static func encodeUnkeyedMapEntries(
        type: TypeDescriptor, value: String, container: String, depth: Int
    ) throws -> [String] {
        guard let valueType = type.mapValue else {
            throw CodegenError.malformedType("map missing value type")
        }
        let key = "_key\(depth)"
        let item = "_value\(depth)"
        let valueLines = try encodeIntoUnkeyed(type: valueType, value: item, container: container, depth: depth)
        return [
            "for (\(key), \(item)) in \(value) {",
            "    try \(container).encode(\(key))",
        ] + valueLines.map { indent($0) } + ["}"]
    }

    static func decodeFieldExpression(
        type: TypeDescriptor, key: String, container: String = "container"
    ) throws -> String {
        let initExpr: String
        if type.kind == .map, type.mapKey?.kind == .string {
            initExpr = "try \(container).nestedContainer(keyedBy: _BebopDictionaryKey.self, forKey: .\(key))"
        } else {
            initExpr = "try \(container).nestedUnkeyedContainer(forKey: .\(key))"
        }
        return try decodeContainerExpression(type: type, containerInit: initExpr, depth: 0)
    }

    private static func decodeFromUnkeyed(
        type: TypeDescriptor, container: String, depth: Int
    ) throws -> String {
        let swiftType = try TypeMapper.swiftType(for: type)
        guard requiresCustomCoding(type) else {
            return "try \(container).decode(\(swiftType).self)"
        }
        let initExpr = (type.kind == .map && type.mapKey?.kind == .string)
            ? "try \(container).nestedContainer(keyedBy: _BebopDictionaryKey.self)"
            : "try \(container).nestedUnkeyedContainer()"
        return "try " + (try decodeContainerExpression(type: type, containerInit: initExpr, depth: depth))
    }

    private static func decodeFromKeyed(
        type: TypeDescriptor, container: String, key: String, depth: Int
    ) throws -> String {
        let swiftType = try TypeMapper.swiftType(for: type)
        guard requiresCustomCoding(type) else {
            return "try \(container).decode(\(swiftType).self, forKey: \(key))"
        }
        let initExpr = (type.kind == .map && type.mapKey?.kind == .string)
            ? "try \(container).nestedContainer(keyedBy: _BebopDictionaryKey.self, forKey: \(key))"
            : "try \(container).nestedUnkeyedContainer(forKey: \(key))"
        return "try " + (try decodeContainerExpression(type: type, containerInit: initExpr, depth: depth))
    }

    private static func decodeContainerExpression(
        type: TypeDescriptor, containerInit: String, depth: Int
    ) throws -> String {
        let swiftType = try TypeMapper.swiftType(for: type)
        let container = "_container\(depth)"
        var lines: [String]
        if let element = type.arrayElement ?? type.fixedArrayElement {
            let item = try decodeFromUnkeyed(type: element, container: container, depth: depth + 1)
                .replacingOccurrences(of: "\n", with: "\n    ")
            lines = ["var \(container) = \(containerInit)"]
            if type.kind == .fixedArray {
                lines += [
                    "let result = try \(swiftType) { _ in",
                    "    \(item)",
                    "}",
                    "guard \(container).isAtEnd else {",
                    "    throw DecodingError.dataCorrupted(.init(codingPath: \(container).codingPath, debugDescription: \"Too many fixed-array elements\"))",
                    "}",
                ]
            } else {
                lines += [
                    "var result: \(swiftType) = []",
                    "if let count = \(container).count {",
                    "    result.reserveCapacity(count)",
                    "}",
                    "while !\(container).isAtEnd {",
                    "    result.append(\(item))",
                    "}",
                ]
            }
        } else if let key = type.mapKey, let value = type.mapValue {
            if key.kind == .string {
                let keyVar = "_key\(depth)"
                let item = try decodeFromKeyed(type: value, container: container, key: keyVar, depth: depth + 1)
                    .replacingOccurrences(of: "\n", with: "\n    ")
                lines = [
                    "let \(container) = \(containerInit)",
                    "var result: \(swiftType) = [:]",
                    "result.reserveCapacity(\(container).allKeys.count)",
                    "for \(keyVar) in \(container).allKeys {",
                    "    result[BebopStringKey(\(keyVar).stringValue)] = \(item)",
                    "}",
                ]
            } else {
                let keyType = try TypeMapper.swiftType(for: key)
                let keyVar = "_key\(depth)"
                let item = try decodeFromUnkeyed(type: value, container: container, depth: depth + 1)
                    .replacingOccurrences(of: "\n", with: "\n    ")
                lines = [
                    "var \(container) = \(containerInit)",
                    "var result: \(swiftType) = [:]",
                    "if let count = \(container).count {",
                    "    result.reserveCapacity(count / 2)",
                    "}",
                    "while !\(container).isAtEnd {",
                    "    let \(keyVar) = try \(container).decode(\(keyType).self)",
                    "    result[\(keyVar)] = \(item)",
                    "}",
                ]
            }
        } else {
            throw CodegenError.malformedType("collection missing element type")
        }
        lines.append("return result")
        return "{ () throws -> \(swiftType) in\n\(indent(lines.joined(separator: "\n")))\n}()"
    }
}
