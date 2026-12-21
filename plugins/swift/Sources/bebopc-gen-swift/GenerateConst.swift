import BebopPlugin

enum GenerateConst {
    static func generate(_ def: DefinitionDescriptor, options: GeneratorOptions) throws -> [String] {
        guard let defName = def.name else {
            throw CodegenError.malformedDefinition("const missing name")
        }
        guard let constDef = def.constDef else {
            throw CodegenError.malformedDefinition("const '\(defName)' missing body")
        }
        guard let constType = constDef.type else {
            throw CodegenError.malformedDefinition("const '\(defName)' missing type")
        }
        guard let constValue = constDef.value else {
            throw CodegenError.malformedDefinition("const '\(defName)' missing value")
        }
        let name = NamingPolicy.fieldName(defName)
        let swiftType = try TypeMapper.swiftType(for: constType)
        let literal = try literalExpression(constValue, constName: defName)
        let vis = effectiveVisibility(for: def, options: options)
        let prefix = declPrefix(doc: def.documentation, decorators: def.decorators)

        return ["\(prefix)\(vis)let \(name): \(swiftType) = \(literal)"]
    }

    static func literalExpression(_ value: LiteralValue, constName: String) throws -> String {
        guard let kind = value.kind else {
            throw CodegenError.malformedDefinition("const '\(constName)' literal missing kind")
        }
        switch kind {
        case .bool:
            guard let v = value.boolValue else {
                throw CodegenError.malformedDefinition("const '\(constName)' bool literal missing value")
            }
            if v {
                return "true"
            }
            return "false"
        case .int:
            if let integer = value.integerValue {
                if integer.negative {
                    return "-\(integer.magnitude)"
                }
                return "\(integer.magnitude)"
            }
            guard let v = value.intValue else {
                throw CodegenError.malformedDefinition("const '\(constName)' int literal missing value")
            }
            return "\(v)"
        case .float:
            guard let v = value.floatValue else {
                throw CodegenError.malformedDefinition("const '\(constName)' float literal missing value")
            }
            if v.isNaN {
                return ".nan"
            }
            if v == .infinity {
                return ".infinity"
            }
            if v == -.infinity {
                return "-.infinity"
            }
            return "\(v)"
        case .string:
            guard let s = value.stringValue else {
                throw CodegenError.malformedDefinition("const '\(constName)' string literal missing value")
            }
            return quoted(s)
        case .uuid:
            guard let v = value.uuidValue else {
                throw CodegenError.malformedDefinition("const '\(constName)' uuid literal missing value")
            }
            let bytes = Swift.withUnsafeBytes(of: v.uuid) { bytes in
                bytes.map { String($0) }.joined(separator: ", ")
            }
            return "BebopUUID(uuid: (\(bytes)))"
        case .bytes:
            guard let bytes = value.bytesValue else {
                throw CodegenError.malformedDefinition("const '\(constName)' bytes literal missing value")
            }
            return "[\(bytes.map { String($0) }.joined(separator: ", "))]"
        case .timestamp:
            guard let timestamp = value.timestampValue else {
                throw CodegenError.malformedDefinition("const '\(constName)' timestamp literal missing value")
            }
            return "BebopTimestamp(seconds: \(timestamp.seconds), nanoseconds: \(timestamp.nanoseconds), offsetMs: \(timestamp.offsetMs))"
        case .duration:
            guard let duration = value.durationValue else {
                throw CodegenError.malformedDefinition("const '\(constName)' duration literal missing value")
            }
            let components = duration.components
            return "Duration(secondsComponent: \(components.seconds), attosecondsComponent: \(components.attoseconds))"
        default:
            throw CodegenError.malformedDefinition(
                "const '\(constName)' unsupported literal kind \(kind.rawValue)")
        }
    }
}
