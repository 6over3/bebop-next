import BebopPlugin

enum GenerateStruct {
    static func generate(
        _ def: DefinitionDescriptor, nested: [String] = [], options: GeneratorOptions
    ) throws -> [String] {
        guard let defName = def.name else {
            throw CodegenError.malformedDefinition("struct missing name")
        }
        guard let defFqn = def.fqn else {
            throw CodegenError.malformedDefinition("struct '\(defName)' missing fqn")
        }
        guard let structDef = def.structDef else {
            throw CodegenError.malformedDefinition("struct '\(defName)' missing body")
        }
        let fields = structDef.fields ?? []
        let name = NamingPolicy.typeName(defName)
        let vis = effectiveVisibility(for: def, options: options)
        let prefix = declPrefix(doc: def.documentation, decorators: def.decorators)
        let binding = structDef.isMutable == true ? "var" : "let"

        let fieldDecls = try fields.map {
            field -> (
                name: String, swiftName: String, type: TypeDescriptor, swiftType: String, doc: String
            ) in
            guard let fName = field.name else {
                throw CodegenError.malformedDefinition("struct '\(defName)' field missing name")
            }
            guard let fType = field.type else {
                throw CodegenError.malformedDefinition("struct '\(defName)' field '\(fName)' missing type")
            }
            return try (
                name: fName,
                swiftName: NamingPolicy.fieldName(fName),
                type: fType,
                swiftType: TypeMapper.swiftType(for: fType),
                doc: docComment(field.documentation)
            )
        }
        try validateUniqueGeneratedNames(
            fieldDecls.map(\.swiftName),
            in: "struct '\(defName)'"
        )

        var body: [String] = []

        for f in fieldDecls {
            body.append("\(f.doc)\(vis)\(binding) \(f.swiftName): \(f.swiftType)")
        }

        if !fieldDecls.isEmpty {
            let ckFields = fieldDecls.map { (swiftName: $0.swiftName, originalName: $0.name) }
            body.append(codingKeysDecl(ckFields))
        }

        // public init
        if fieldDecls.isEmpty {
            body.append("\(vis)init() {}")
        } else {
            let initParams = fieldDecls.map {
                $0.type.kind == .map
                    ? "\($0.swiftName): \($0.swiftType) = [:]"
                    : "\($0.swiftName): \($0.swiftType)"
            }.joined(separator: ", ")
            let initAssigns = fieldDecls.map { "self.\($0.swiftName) = \($0.swiftName)" }
                .map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)init(\(initParams)) {\n\(initAssigns)\n}")
        }

        let hasFixedArray = fieldDecls.contains { CollectionConformance.containsFixedArray($0.type) }

        if hasFixedArray {
            if fieldDecls.contains(where: {
                CollectionConformance.containsFixedArray($0.type) && CollectionConformance.containsStringMap($0.type)
            }) {
                body.append(CollectionConformance.dictionaryKey)
            }
            var equalityBody: [String] = []
            for field in fieldDecls {
                if CollectionConformance.containsFixedArray(field.type) {
                    equalityBody.append(
                        contentsOf: try CollectionConformance.equalityLines(
                            type: field.type,
                            lhs: "lhs.\(field.swiftName)",
                            rhs: "rhs.\(field.swiftName)"
                        )
                    )
                } else {
                    equalityBody.append(
                        "if lhs.\(field.swiftName) != rhs.\(field.swiftName) { return false }"
                    )
                }
            }
            equalityBody.append("return true")
            let boolType = TypeMapper.unshadow("Bool")
            let equalityBodyString = equalityBody.map { indent($0) }.joined(separator: "\n")
            body.append(
                "\(vis)static func == (lhs: \(name), rhs: \(name)) -> \(boolType) {\n\(equalityBodyString)\n}"
            )

            var hashBody: [String] = []
            for f in fieldDecls {
                if CollectionConformance.containsFixedArray(f.type) {
                    hashBody.append(
                        contentsOf: try CollectionConformance.hashLines(
                            type: f.type,
                            value: f.swiftName
                        )
                    )
                } else {
                    hashBody.append("hasher.combine(\(f.swiftName))")
                }
            }
            let hashBodyStr = hashBody.map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)func hash(into hasher: inout Hasher) {\n\(hashBodyStr)\n}")

            var encCodableBody = ["var container = encoder.container(keyedBy: CodingKeys.self)"]
            for f in fieldDecls {
                if f.type.kind == .fixedArray {
                    encCodableBody.append(
                        "var \(f.swiftName)Container = container.nestedUnkeyedContainer(forKey: .\(f.swiftName))"
                    )
                    encCodableBody.append(
                        contentsOf: try fixedArrayEncodeLines(
                            type: f.type, container: "\(f.swiftName)Container", value: f.swiftName
                        )
                    )
                } else if CollectionConformance.containsFixedArray(f.type) {
                    encCodableBody.append("do {")
                    encCodableBody.append(contentsOf: try CollectionConformance.encodeLines(
                        type: f.type, value: f.swiftName,
                        encoder: "container.superEncoder(forKey: .\(f.swiftName))"
                    ).map { indent($0) })
                    encCodableBody.append("}")
                } else {
                    encCodableBody.append("try container.encode(\(f.swiftName), forKey: .\(f.swiftName))")
                }
            }
            let encCodableStr = encCodableBody.map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)func encode(to encoder: Encoder) throws {\n\(encCodableStr)\n}")

            var decCodableBody = [
                "let container = try decoder.container(keyedBy: CodingKeys.self)",
            ]
            for f in fieldDecls {
                if f.type.kind == .fixedArray {
                    decCodableBody.append(
                        "var \(f.swiftName)Container = try container.nestedUnkeyedContainer(forKey: .\(f.swiftName))"
                    )
                    let decodeExpr = try fixedArrayDecodeExpr(
                        type: f.type, container: "\(f.swiftName)Container"
                    )
                    decCodableBody.append("let \(f.swiftName) = try \(decodeExpr)")
                } else if CollectionConformance.containsFixedArray(f.type) {
                    let expression = try CollectionConformance.decodeExpression(
                        type: f.type, decoder: "container.superDecoder(forKey: .\(f.swiftName))"
                    )
                    decCodableBody.append("let \(f.swiftName) = try \(expression)")
                } else {
                    decCodableBody.append(
                        "let \(f.swiftName) = try container.decode(\(f.swiftType).self, forKey: .\(f.swiftName))"
                    )
                }
            }
            let initArgs = fieldDecls.map { "\($0.swiftName): \($0.swiftName)" }
                .joined(separator: ", ")
            decCodableBody.append("self.init(\(initArgs))")
            let decCodableStr = decCodableBody.map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)init(from decoder: Decoder) throws {\n\(decCodableStr)\n}")
        }

        let widths = fieldDecls.map { TypeMapper.fixedSize(for: $0.type) }
        let segments = widths.filter { $0 == nil }.count
        var slot: [String] = []
        if segments != 0 {
            var segment = 0
            var offset = 0
            for (index, width) in widths.enumerated() {
                let fromEnd = segment == segments
                var trailing = 0
                if fromEnd || (width == nil && segment + 1 == segments) {
                    trailing = widths[(index + 1)...].compactMap { $0 }.reduce(0, +)
                }
                let segmentIndex = min(segment, segments - 1)
                let fieldOffset = fromEnd ? "nil" : String(offset)
                let fieldWidth = width.map { String($0) } ?? "nil"
                slot.append("segment: \(segmentIndex), offset: \(fieldOffset), trailing: \(trailing), width: \(fieldWidth)")
                if let width {
                    offset += width
                } else {
                    segment += 1
                    offset = 0
                }
            }
        }

        var decodeBody = ["// @@bebop_insertion_point(decode_start:\(defName))"]
        if segments != 0 {
            decodeBody.append("let _layout = try reader.readStructLayout(segments: \(segments))")
        }
        for (index, field) in fieldDecls.enumerated() {
            if segments == 0 {
                let read = try TypeMapper.readExpression(for: field.type)
                decodeBody.append("let \(field.swiftName) = \(read)")
            } else {
                let read = try TypeMapper.readExpression(for: field.type, reader: "_field", bounded: true)
                decodeBody.append("let \(field.swiftName) = try reader.readStructField(_layout, \(slot[index])) { _field in\n\(indent(read))\n}")
            }
        }
        decodeBody.append("// @@bebop_insertion_point(decode_end:\(defName))")
        let args = fieldDecls.map { "\($0.swiftName): \($0.swiftName)" }.joined(separator: ", ")
        decodeBody.append("return \(name)(\(args))")
        let decodeBodyStr = decodeBody.map { indent($0) }.joined(separator: "\n")
        body.append(
            "\(vis)static func decode(from reader: inout BebopReader) throws -> \(name) {\n\(decodeBodyStr)\n}"
        )

        var encodeBody = ["// @@bebop_insertion_point(encode_start:\(defName))"]
        if segments != 0 {
            encodeBody.append("let _boundaries = writer.beginBoundaries(count: \(segments))")
        }
        var completed = 0
        for (index, field) in fieldDecls.enumerated() {
            encodeBody.append(try TypeMapper.writeExpression(
                for: field.type, value: field.swiftName, bounded: segments != 0
            ))
            if widths[index] == nil {
                completed += 1
                if completed < segments {
                    encodeBody.append("writer.markBoundary(\(completed), in: _boundaries)")
                }
            }
        }
        if segments != 0 {
            encodeBody.append("writer.endBoundaries(_boundaries)")
        }
        encodeBody.append("// @@bebop_insertion_point(encode_end:\(defName))")
        let encodeBodyStr = encodeBody.map { indent($0) }.joined(separator: "\n")
        body.append("\(vis)func encode(to writer: inout BebopWriter) {\n\(encodeBodyStr)\n}")

        if segments == 0 {
            body.append("\(vis)var encodedSize: Int { \(widths.compactMap { $0 }.reduce(0, +)) }")
        } else {
            var sizeBody = ["var size = \(4 * segments)"]
            for field in fieldDecls {
                let expression = try TypeMapper.sizeExpression(for: field.type, value: field.swiftName, bounded: true)
                sizeBody.append("size += \(expression)")
            }
            sizeBody.append("return size")
            let sizeBodyStr = sizeBody.map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)var encodedSize: Int {\n\(sizeBodyStr)\n}")
        }

        // immutable zero-copy view
        var viewBody: [String] = [
            "\(vis)let encoded: BebopView",
            "private let _decodeLimits: BebopDecodeLimits",
        ]
        for field in fieldDecls {
            let viewType = try TypeMapper.viewType(for: field.type)
            viewBody.append("\(field.doc)\(vis)let \(field.swiftName): \(viewType)")
        }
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
        let validatedParameters = try fieldDecls.map { field in
            let viewType = try TypeMapper.viewType(for: field.type)
            return "\(field.swiftName): \(viewType)"
        }.joined(separator: ", ")
        let parameterSuffix = validatedParameters.isEmpty ? "" : ", " + validatedParameters
        var validatedBody = [
            "self.encoded = encoded",
            "self._decodeLimits = limits",
        ]
        validatedBody.append(contentsOf: fieldDecls.map { "self.\($0.swiftName) = \($0.swiftName)" })
        let validatedBodyString = validatedBody.map { indent($0) }.joined(separator: "\n")
        viewBody.append(
            "fileprivate init(validated encoded: BebopView, limits: BebopDecodeLimits\(parameterSuffix)) {\n\(validatedBodyString)\n}"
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

        var readViewBody = ["let _bebopRecordStart = reader.position"]
        if segments != 0 {
            readViewBody.append("let _layout = try reader.readStructLayout(segments: \(segments))")
        }
        for (index, field) in fieldDecls.enumerated() {
            if segments == 0 {
                let read = try TypeMapper.viewReadExpression(for: field.type)
                readViewBody.append("let \(field.swiftName) = \(read)")
            } else {
                let read = try TypeMapper.viewReadExpression(for: field.type, reader: "_field", bounded: true)
                readViewBody.append("let \(field.swiftName) = try reader.readStructField(_layout, \(slot[index])) { _field in\n\(indent(read))\n}")
            }
        }
        let viewArguments = fieldDecls.map { "\($0.swiftName): \($0.swiftName)" }.joined(separator: ", ")
        let argumentSuffix = viewArguments.isEmpty ? "" : ", " + viewArguments
        readViewBody.append(
            "return View(validated: reader.view(from: _bebopRecordStart), limits: reader.limits\(argumentSuffix))"
        )
        let readViewBodyString = readViewBody.map { indent($0) }.joined(separator: "\n")
        body.append(
            "\(vis)static func readView(from reader: inout BebopViewReader) throws -> View {\n\(readViewBodyString)\n}"
        )

        body.append(try ReflectionGenerator.definition(
            def, name: defName, fqn: defFqn, kind: "struct",
            detail: try ReflectionGenerator.record(fields, message: false, mutable: structDef.isMutable == true), visibility: vis
        ))
        body.append(contentsOf: try ReflectionGenerator.visitors(
            fields, message: false, visibility: vis
        ))

        for decl in nested {
            body.append(decl)
        }

        body.append("// @@bebop_insertion_point(struct_scope:\(defName))")

        let bodyStr = body.map { indent($0) }.joined(separator: "\n\n")
        return ["\(prefix)\(vis)struct \(name): BebopRecord, BebopFieldVisitable {\n\(bodyStr)\n}"]
    }

}
