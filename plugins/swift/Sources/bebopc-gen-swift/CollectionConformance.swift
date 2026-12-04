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

    static let dictionaryKey = """
    private struct _BebopDictionaryKey: CodingKey {
        let stringValue: Swift.String
        var intValue: Swift.Int? { nil }

        init(stringValue: Swift.String) {
            self.stringValue = stringValue
        }

        init?(intValue: Swift.Int) {
            return nil
        }
    }
    """

    static func equalityLines(
        type: TypeDescriptor, lhs: String, rhs: String, depth: Int = 0
    ) throws -> [String] {
        guard containsFixedArray(type) else {
            return ["if \(lhs) != \(rhs) {", "    return false", "}"]
        }
        if type.kind == .fixedArray {
            return try fixedArrayEqualityLines(type: type, lhs: lhs, rhs: rhs, depth: depth)
        }
        let body: [String]
        if type.kind == .array, let element = type.arrayElement {
            let index = "_i\(depth)"
            body = ["for \(index) in \(lhs).indices {"]
                + (try equalityLines(type: element, lhs: "\(lhs)[\(index)]", rhs: "\(rhs)[\(index)]", depth: depth + 1))
                    .map { "    " + $0 }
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
            return try fixedArrayHashLines(type: type, value: value, depth: depth, hasher: hasher)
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

    static func encodeLines(
        type: TypeDescriptor, value: String, encoder: String, depth: Int = 0
    ) throws -> [String] {
        guard requiresCustomCoding(type) else {
            return ["try \(value).encode(to: \(encoder))"]
        }
        let container = "_container\(depth)"
        let nested = "_encoder\(depth)"
        if let element = type.arrayElement ?? type.fixedArrayElement {
            let index = "_i\(depth)"
            return [
                "var \(container) = \(encoder).unkeyedContainer()",
                "for \(index) in \(value).indices {",
                "    let \(nested) = \(container).superEncoder()",
            ] + (try encodeLines(type: element, value: "\(value)[\(index)]", encoder: nested, depth: depth + 1))
                .map { "    " + $0 } + ["}"]
        }
        guard let keyType = type.mapKey, let valueType = type.mapValue else {
            throw CodegenError.malformedType("map missing key or value type")
        }
        let key = "_key\(depth)"
        let item = "_value\(depth)"
        var lines: [String]
        if keyType.kind == .string {
            let seen = "_keys\(depth)"
            let spelling = "_spelling\(depth)"
            lines = [
                "var \(container) = \(encoder).container(keyedBy: _BebopDictionaryKey.self)",
                "var \(seen) = Set<Swift.String>(minimumCapacity: \(value).count)",
                "for (\(key), \(item)) in \(value) {",
                "    let \(spelling) = \(key).string",
                "    guard \(seen).insert(\(spelling)).inserted else {",
                "        throw EncodingError.invalidValue(\(spelling), .init(codingPath: \(container).codingPath, debugDescription: \"Bebop map keys collide as Swift strings\"))",
                "    }",
                "    let \(nested) = \(container).superEncoder(forKey: _BebopDictionaryKey(stringValue: \(spelling)))",
            ]
        } else {
            lines = [
                "var \(container) = \(encoder).unkeyedContainer()",
                "for (\(key), \(item)) in \(value) {",
                "    try \(container).encode(\(key))",
                "    let \(nested) = \(container).superEncoder()",
            ]
        }
        return lines + (try encodeLines(type: valueType, value: item, encoder: nested, depth: depth + 1))
            .map { "    " + $0 } + ["}"]
    }

    static func decodeExpression(type: TypeDescriptor, decoder: String, depth: Int = 0) throws -> String {
        let swiftType = try TypeMapper.swiftType(for: type)
        guard requiresCustomCoding(type) else {
            return "\(swiftType)(from: \(decoder))"
        }
        let container = "_container\(depth)"
        let nested = "_decoder\(depth)"
        var lines: [String]
        if let element = type.arrayElement ?? type.fixedArrayElement {
            let item = try decodeExpression(type: element, decoder: nested, depth: depth + 1)
                .replacingOccurrences(of: "\n", with: "\n    ")
            lines = ["var \(container) = try \(decoder).unkeyedContainer()"]
            if type.kind == .fixedArray {
                lines += [
                    "let result = try \(swiftType) { _ in",
                    "    let \(nested) = try \(container).superDecoder()",
                    "    return try \(item)",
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
                    "    let \(nested) = try \(container).superDecoder()",
                    "    result.append(try \(item))",
                    "}",
                ]
            }
        } else if let key = type.mapKey, let value = type.mapValue {
            let item = try decodeExpression(type: value, decoder: nested, depth: depth + 1)
                .replacingOccurrences(of: "\n", with: "\n    ")
            if key.kind == .string {
                lines = [
                    "let \(container) = try \(decoder).container(keyedBy: _BebopDictionaryKey.self)",
                    "var result: \(swiftType) = [:]",
                    "result.reserveCapacity(\(container).allKeys.count)",
                    "for key in \(container).allKeys {",
                    "    let \(nested) = try \(container).superDecoder(forKey: key)",
                    "    result[BebopStringKey(key.stringValue)] = try \(item)",
                    "}",
                ]
            } else {
                let keyType = try TypeMapper.swiftType(for: key)
                lines = [
                    "var \(container) = try \(decoder).unkeyedContainer()",
                    "var result: \(swiftType) = [:]",
                    "if let count = \(container).count {",
                    "    result.reserveCapacity(count / 2)",
                    "}",
                    "while !\(container).isAtEnd {",
                    "    let key = try \(container).decode(\(keyType).self)",
                    "    let \(nested) = try \(container).superDecoder()",
                    "    result[key] = try \(item)",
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
