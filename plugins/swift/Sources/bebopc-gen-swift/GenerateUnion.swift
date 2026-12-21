import BebopPlugin

enum GenerateUnion {
    static func generate(
        _ def: DefinitionDescriptor, nested: [String] = [], options: GeneratorOptions
    ) throws -> [String] {
        guard let defName = def.name else {
            throw CodegenError.malformedDefinition("union missing name")
        }
        guard let defFqn = def.fqn else {
            throw CodegenError.malformedDefinition("union '\(defName)' missing fqn")
        }
        guard let unionDef = def.unionDef else {
            throw CodegenError.malformedDefinition("union '\(defName)' missing body")
        }
        guard let branches = unionDef.branches else {
            throw CodegenError.malformedDefinition("union '\(defName)' missing branches")
        }
        let name = NamingPolicy.typeName(defName)
        let vis = effectiveVisibility(for: def, options: options)
        let prefix = declPrefix(doc: def.documentation, decorators: def.decorators)
        try validateUniqueGeneratedNames(
            try branches.map { try branchCaseName($0, unionName: defName) },
            in: "union '\(defName)'"
        )
        var discriminators: Set<UInt8> = []
        for branch in branches {
            guard let discriminator = branch.discriminator else {
                throw CodegenError.malformedDefinition(
                    "union '\(defName)' branch missing discriminator")
            }
            guard discriminator != 0 else {
                throw CodegenError.malformedDefinition(
                    "union '\(defName)' discriminator must be between 1 and 255"
                )
            }
            guard discriminators.insert(discriminator).inserted else {
                throw CodegenError.malformedDefinition(
                    "union '\(defName)' has duplicate discriminator \(discriminator)"
                )
            }
        }

        var body: [String] = []

        // cases
        body.append("case unknown(discriminator: UInt8, data: [UInt8])")
        for branch in branches {
            let caseName = try branchCaseName(branch, unionName: defName)
            let typeName = try branchTypeName(branch, unionName: defName)
            let bp = declPrefix(doc: branch.documentation, decorators: branch.decorators)
            body.append("\(bp)case \(caseName)(\(typeName))")
        }

        // decode
        var decodeBody: [String] = [
            "// @@bebop_insertion_point(decode_start:\(defName))",
            "let length = try reader.beginLengthPrefixedValue()",
            "let end = reader.position + Int(length)",
            "let disc = try reader.readByte()",
        ]
        var decodeSwitchLines = ["let result: \(name)", "switch disc {"]
        for branch in branches {
            guard let disc = branch.discriminator else {
                throw CodegenError.malformedDefinition("union '\(defName)' branch missing discriminator")
            }
            let caseName = try branchCaseName(branch, unionName: defName)
            let typeName = try branchTypeName(branch, unionName: defName)
            decodeSwitchLines.append("case \(disc):")
            decodeSwitchLines.append(
                "    result = .\(caseName)(try reader.readNested { nested in try \(typeName).decode(from: &nested) })"
            )
        }
        decodeSwitchLines.append("// @@bebop_insertion_point(decode_switch:\(defName))")
        decodeSwitchLines.append("default:")
        decodeSwitchLines.append("    let remaining = end - reader.position")
        decodeSwitchLines.append("    let data = try reader.readBytes(remaining)")
        decodeSwitchLines.append("    result = .unknown(discriminator: disc, data: data)")
        decodeSwitchLines.append("}")
        decodeBody.append(decodeSwitchLines.joined(separator: "\n"))
        decodeBody.append("guard reader.position == end else {")
        decodeBody.append("    throw BebopDecodingError.trailingData")
        decodeBody.append("}")
        decodeBody.append("// @@bebop_insertion_point(decode_end:\(defName))")
        decodeBody.append("return result")
        let decodeBodyStr = decodeBody.map { indent($0) }.joined(separator: "\n")
        body.append(
            "\(vis)static func decode(from reader: inout BebopReader) throws -> \(name) {\n\(decodeBodyStr)\n}"
        )

        // encode
        var encodeBody: [String] = [
            "// @@bebop_insertion_point(encode_start:\(defName))",
            "let pos = writer.beginLengthPrefixedValue()",
        ]
        var encodeSwitchLines = ["switch self {"]
        for branch in branches {
            guard let disc = branch.discriminator else {
                throw CodegenError.malformedDefinition("union '\(defName)' branch missing discriminator")
            }
            let caseName = try branchCaseName(branch, unionName: defName)
            encodeSwitchLines.append("case .\(caseName)(let _v):")
            encodeSwitchLines.append("    writer.writeByte(\(disc))")
            encodeSwitchLines.append("    _v.encode(to: &writer)")
        }
        encodeSwitchLines.append("// @@bebop_insertion_point(encode_switch:\(defName))")
        encodeSwitchLines.append("case .unknown(let disc, let data):")
        encodeSwitchLines.append("    writer.writeByte(disc)")
        encodeSwitchLines.append("    writer.writeBytes(data)")
        encodeSwitchLines.append("}")
        encodeBody.append(encodeSwitchLines.joined(separator: "\n"))
        encodeBody.append("writer.endLengthPrefixedValue(at: pos)")
        encodeBody.append("// @@bebop_insertion_point(encode_end:\(defName))")
        let encodeBodyStr = encodeBody.map { indent($0) }.joined(separator: "\n")
        body.append("\(vis)func encode(to writer: inout BebopWriter) {\n\(encodeBodyStr)\n}")

        if let indexID = def.viewIndexId {
            var indexed = [
                "let prefix = writer.beginLengthPrefixedValue()",
                GenerateViewIndex.reserveRecord(fields: 1),
                "switch self {",
            ]
            for branch in branches {
                guard let disc = branch.discriminator, let fqn = branch.typeRefFqn ?? branch.inlineFqn else {
                    throw CodegenError.malformedDefinition("union '\(defName)' branch missing wire type")
                }
                let caseName = try branchCaseName(branch, unionName: defName)
                let type = TypeDescriptor(kind: .defined, definedFqn: fqn)
                indexed += [
                    "case .\(caseName)(let _value):",
                    "    writer.writeByte(\(disc))",
                ] + (try GenerateViewIndex.field(type, value: "_value", row: 0)).map { indent($0) }
            }
            indexed += [
                "case .unknown(let discriminator, let data):",
                "    writer.writeByte(discriminator)",
                "    let offset = try state.position(writer.position)",
                "    writer.writeBytes(data)",
                "    state.record(record, row: 0, offset: offset, child: BebopIndexEncoding.none, in: &index)",
                "}",
                GenerateViewIndex.finishRecord(fields: 1),
                "writer.endLengthPrefixedValue(at: prefix)",
                "return record.offset",
            ]
            body += GenerateViewIndex.declarations(id: indexID, visibility: vis, lines: indexed)
        }

        // encodedSize
        var sizeSwitchLines = ["switch self {"]
        for branch in branches {
            let caseName = try branchCaseName(branch, unionName: defName)
            sizeSwitchLines.append("case .\(caseName)(let _v):")
            sizeSwitchLines.append("    return 4 + 1 + _v.encodedSize")
        }
        sizeSwitchLines.append("case .unknown(_, let data):")
        sizeSwitchLines.append("    return 4 + 1 + data.count")
        sizeSwitchLines.append("}")
        let sizeBodyStr = indent(sizeSwitchLines.joined(separator: "\n"))
        body.append("\(vis)var encodedSize: Int {\n\(sizeBodyStr)\n}")

        // immutable zero-copy view
        var viewBody: [String] = [
            "\(vis)let encoded: BebopView",
            "private let _decodeLimits: BebopDecodeLimits",
        ]
        var valueCases = ["case unknown(discriminator: UInt8, data: BebopView)"]
        for branch in branches {
            let caseName = try branchCaseName(branch, unionName: defName)
            let typeName = try branchTypeName(branch, unionName: defName)
            let bp = declPrefix(doc: branch.documentation, decorators: branch.decorators)
            valueCases.append("\(bp)case \(caseName)(\(typeName).View)")
        }
        let valueCaseBody = valueCases.map { indent($0) }.joined(separator: "\n")
        viewBody.append("\(vis)enum Content: Sendable {\n\(valueCaseBody)\n}")
        viewBody.append("\(vis)let discriminator: UInt8")
        viewBody.append("\(vis)let value: Content")
        viewBody.append(
            "\(vis)init(_ bytes: [UInt8], limits: BebopDecodeLimits = .default) throws { try self.init(BebopView(bytes), limits: limits) }"
        )
        let initViewBody = [
            "var reader = BebopViewReader(encoded, limits: limits)",
            "self = try \(name).readView(from: &reader)",
            "try reader.finish()",
        ].map { indent($0) }.joined(separator: "\n")
        viewBody.append(
            "\(vis)init(_ encoded: BebopView, limits: BebopDecodeLimits = .default) throws {\n\(initViewBody)\n}"
        )
        if def.viewIndexId != nil {
            viewBody += GenerateViewIndex.viewInitializers(record: name, visibility: vis)
        }
        let validatedInitBody = [
            "self.encoded = encoded",
            "self._decodeLimits = limits",
            "self.discriminator = discriminator",
            "self.value = value",
        ].map { indent($0) }.joined(separator: "\n")
        viewBody.append(
            "fileprivate init(validated encoded: BebopView, limits: BebopDecodeLimits, discriminator: UInt8, value: Content) {\n\(validatedInitBody)\n}"
        )
        let decodedBody = [
            "try encoded.withUnsafeBytes { bytes in",
            "    var reader = BebopReader(data: bytes, limits: _decodeLimits)",
            "    return try \(name).decode(from: &reader)",
            "}",
        ].map { indent($0) }.joined(separator: "\n")
        viewBody.append("\(vis)func decoded() throws -> \(name) {\n\(decodedBody)\n}")
        let viewBodyString = viewBody.map { indent($0) }.joined(separator: "\n\n")
        body.append("\(vis)struct View: BebopRecordView {\n\(viewBodyString)\n}")

        var readViewValueBody = [
            "let discriminator = try body.readByte()",
        ]
        if def.viewIndexId != nil {
            readViewValueBody.append("let _bebopUnionOffsets = try body._recordIndex(fields: 1)")
        }
        readViewValueBody += [
            "let value: View.Content",
            "switch discriminator {",
        ]
        for branch in branches {
            guard let disc = branch.discriminator else {
                throw CodegenError.malformedDefinition("union '\(defName)' branch missing discriminator")
            }
            let caseName = try branchCaseName(branch, unionName: defName)
            let typeName = try branchTypeName(branch, unionName: defName)
            var value = "try body.readNested { nested in try \(typeName).readView(from: &nested) }"
            if def.viewIndexId != nil {
                guard let fqn = branch.typeRefFqn ?? branch.inlineFqn else {
                    throw CodegenError.malformedDefinition("union '\(defName)' branch missing wire type")
                }
                let hasChild = GenerateViewIndex.hasBlock(TypeDescriptor(kind: .defined, definedFqn: fqn))
                value = "try body._readIndexedField(0, offsets: _bebopUnionOffsets, hasChildIndex: \(hasChild)) { field in try field.readNested { nested in try \(typeName).readView(from: &nested) } }"
            }
            readViewValueBody.append("case \(disc): value = .\(caseName)(\(value))")
        }
        if def.viewIndexId != nil {
            readViewValueBody.append(
                "default: value = .unknown(discriminator: discriminator, data: try body._readIndexedUnknownBranch(offsets: _bebopUnionOffsets))"
            )
            readViewValueBody.append("}")
            readViewValueBody.append("if let _bebopUnionOffsets {")
            readViewValueBody.append("    try body._finishIndexedRecord(_bebopUnionOffsets, fields: 1)")
            readViewValueBody.append("}")
        } else {
            readViewValueBody.append(
                "default: value = .unknown(discriminator: discriminator, data: try body.readBytesView(count: body.remaining))"
            )
            readViewValueBody.append("}")
        }
        readViewValueBody.append("return (discriminator, value)")
        let readViewValueBodyString = readViewValueBody.map { indent($0) }.joined(separator: "\n")
        var readViewBody = [
            "let result = try reader.readLengthPrefixedValue { body in\n\(readViewValueBodyString)\n}",
        ]
        readViewBody.append(
            "return View(validated: result.encoded, limits: reader.limits, discriminator: result.value.0, value: result.value.1)"
        )
        let readViewBodyString = readViewBody.map { indent($0) }.joined(separator: "\n")
        body.append(
            "\(vis)static func readView(from reader: inout BebopViewReader) throws -> View {\n\(readViewBodyString)\n}"
        )

        // CodingKeys
        let ckRawType = TypeMapper.unshadow("String")
        body.append("enum CodingKeys: \(ckRawType), CodingKey { case discriminator, value }")

        // init(from decoder:)
        var codableDecodeBody: [String] = [
            "let container = try decoder.container(keyedBy: CodingKeys.self)",
            "let disc = try container.decode(UInt8.self, forKey: .discriminator)",
        ]
        var codableDecodeSwitchLines = ["switch disc {"]
        for branch in branches {
            guard let disc = branch.discriminator else {
                throw CodegenError.malformedDefinition("union '\(defName)' branch missing discriminator")
            }
            let caseName = try branchCaseName(branch, unionName: defName)
            let typeName = try branchTypeName(branch, unionName: defName)
            codableDecodeSwitchLines.append("case \(disc):")
            codableDecodeSwitchLines.append(
                "    self = .\(caseName)(try container.decode(\(typeName).self, forKey: .value))")
        }
        codableDecodeSwitchLines.append("default:")
        codableDecodeSwitchLines.append(
            "    let data = try container.decode([UInt8].self, forKey: .value)")
        codableDecodeSwitchLines.append("    self = .unknown(discriminator: disc, data: data)")
        codableDecodeSwitchLines.append("}")
        codableDecodeBody.append(codableDecodeSwitchLines.joined(separator: "\n"))
        let codableDecodeBodyStr = codableDecodeBody.map { indent($0) }.joined(separator: "\n")
        body.append("\(vis)init(from decoder: Decoder) throws {\n\(codableDecodeBodyStr)\n}")

        // encode(to encoder:)
        var codableEncodeBody = [
            "var container = encoder.container(keyedBy: CodingKeys.self)",
        ]
        var codableEncodeSwitchLines = ["switch self {"]
        for branch in branches {
            guard let disc = branch.discriminator else {
                throw CodegenError.malformedDefinition("union '\(defName)' branch missing discriminator")
            }
            let caseName = try branchCaseName(branch, unionName: defName)
            codableEncodeSwitchLines.append("case .\(caseName)(let _v):")
            codableEncodeSwitchLines.append(
                "    try container.encode(UInt8(\(disc)), forKey: .discriminator)")
            codableEncodeSwitchLines.append("    try container.encode(_v, forKey: .value)")
        }
        codableEncodeSwitchLines.append("case .unknown(let disc, let data):")
        codableEncodeSwitchLines.append("    try container.encode(disc, forKey: .discriminator)")
        codableEncodeSwitchLines.append("    try container.encode(data, forKey: .value)")
        codableEncodeSwitchLines.append("}")
        codableEncodeBody.append(codableEncodeSwitchLines.joined(separator: "\n"))
        let codableEncodeBodyStr = codableEncodeBody.map { indent($0) }.joined(separator: "\n")
        body.append("\(vis)func encode(to encoder: Encoder) throws {\n\(codableEncodeBodyStr)\n}")

        body.append(try ReflectionGenerator.definition(
            def, name: defName, fqn: defFqn, kind: "union",
            detail: try ReflectionGenerator.union(branches), visibility: vis
        ))

        for decl in nested {
            body.append(decl)
        }

        body.append("// @@bebop_insertion_point(union_scope:\(defName))")

        let bodyStr = body.map { indent($0) }.joined(separator: "\n\n")
        let record = def.viewIndexId == nil ? "BebopRecord" : "BebopIndexedRecord"
        return ["\(prefix)\(vis)enum \(name): \(record), BebopReflectable, Codable {\n\(bodyStr)\n}"]
    }

    private static func branchCaseName(_ branch: UnionBranchDescriptor, unionName: String) throws
        -> String
    {
        if let name = branch.name {
            return NamingPolicy.unionCaseName(name)
        }
        if let fqn = branch.inlineFqn {
            guard let last = fqn.split(separator: ".").last else {
                throw CodegenError.malformedDefinition("union '\(unionName)' branch has empty inlineFqn")
            }
            return NamingPolicy.unionCaseName(String(last))
        }
        throw CodegenError.malformedDefinition("union '\(unionName)' branch missing name")
    }

    private static func branchTypeName(_ branch: UnionBranchDescriptor, unionName: String) throws
        -> String
    {
        if let fqn = branch.typeRefFqn {
            return NamingPolicy.fqnToTypeName(fqn)
        }
        if let fqn = branch.inlineFqn {
            guard let last = fqn.split(separator: ".").last else {
                throw CodegenError.malformedDefinition("union '\(unionName)' branch has empty inlineFqn")
            }
            return NamingPolicy.typeName(String(last))
        }
        throw CodegenError.malformedDefinition("union '\(unionName)' branch missing type reference")
    }

}
