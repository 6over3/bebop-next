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
        }

        if fieldDecls.contains(where: { CollectionConformance.requiresCustomCoding($0.type) }) {
            var encCodableBody = ["var container = encoder.container(keyedBy: CodingKeys.self)"]
            for f in fieldDecls {
                if CollectionConformance.requiresCustomCoding(f.type) {
                    encCodableBody.append("do {")
                    encCodableBody.append(contentsOf: try CollectionConformance.encodeFieldLines(
                        type: f.type, value: f.swiftName, key: f.swiftName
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
                if CollectionConformance.requiresCustomCoding(f.type) {
                    let expression = try CollectionConformance.decodeFieldExpression(
                        type: f.type, key: f.swiftName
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

        // decode
        var decodeBody = ["// @@bebop_insertion_point(decode_start:\(defName))"]
        for f in fieldDecls {
            let readExpr = try TypeMapper.readExpression(for: f.type, reader: "_reader")
            decodeBody.append("let \(f.swiftName) = \(readExpr)")
        }
        decodeBody.append("// @@bebop_insertion_point(decode_end:\(defName))")
        let args = fieldDecls.map { "\($0.swiftName): \($0.swiftName)" }.joined(separator: ", ")
        decodeBody.append("return \(name)(\(args))")
        let decodeBodyStr = decodeBody.map { indent($0) }.joined(separator: "\n")
        body.append(
            "\(vis)static func decode(from _reader: inout BebopReader) throws -> \(name) {\n\(decodeBodyStr)\n}"
        )

        // encode
        var encodeBody = ["// @@bebop_insertion_point(encode_start:\(defName))"]
        for f in fieldDecls {
            let writeExpr = try TypeMapper.writeExpression(for: f.type, value: f.swiftName)
            encodeBody.append(writeExpr)
        }
        encodeBody.append("// @@bebop_insertion_point(encode_end:\(defName))")
        let encodeBodyStr = encodeBody.map { indent($0) }.joined(separator: "\n")
        body.append("\(vis)func encode(to writer: inout BebopWriter) {\n\(encodeBodyStr)\n}")

        let isFixed = GenerateViewIndex.fixed(def)
        if let indexID = def.viewIndexId {
            let lines: [String]
            if isFixed {
                lines = ["encode(to: &writer)", "return BebopIndexEncoding.none"]
            } else {
                var indexed = [GenerateViewIndex.reserveRecord(fields: fieldDecls.count)]
                for (row, field) in fieldDecls.enumerated() {
                    indexed += try GenerateViewIndex.field(field.type, value: "self.\(field.swiftName)", row: row)
                }
                indexed.append(GenerateViewIndex.finishRecord(fields: fieldDecls.count))
                indexed.append("return record.offset")
                lines = indexed
            }
            body += GenerateViewIndex.declarations(id: indexID, visibility: vis, lines: lines)
        }

        // encodedSize
        let fixedSizes = fieldDecls.compactMap { TypeMapper.fixedSize(for: $0.type) }
        if fixedSizes.count == fieldDecls.count {
            body.append("\(vis)var encodedSize: Int { \(String(fixedSizes.reduce(0, +))) }")
        } else {
            var sizeBody = ["var size = 0"]
            for f in fieldDecls {
                let expr = try TypeMapper.sizeExpression(for: f.type, value: f.swiftName)
                sizeBody.append("size += \(expr)")
            }
            sizeBody.append("return size")
            let sizeBodyStr = sizeBody.map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)var encodedSize: Int {\n\(sizeBodyStr)\n}")
        }

        let viewNames = NamingPolicy.viewFieldNames(fieldDecls.map(\.swiftName))
        let viewFields = zip(fieldDecls, viewNames).map { original, name in
            var field = original
            field.swiftName = name
            return field
        }
        // immutable zero-copy view
        let indexedFields = def.viewIndexId != nil && !isFixed
        var viewBody: [String] = [
            "\(vis)let encoded: BebopView",
            "private let _decodeLimits: BebopDecodeLimits",
        ]
        let validatedParameters = try viewFields.map { field in
            let viewType = try TypeMapper.viewType(for: field.type)
            return "\(field.swiftName): \(viewType)"
        }.joined(separator: ", ")
        if indexedFields {
            let storedProps = try viewFields.map { field in
                "let \(field.swiftName): \(try TypeMapper.viewType(for: field.type))"
            }
            let initAssigns = viewFields.map { "self.\($0.swiftName) = \($0.swiftName)" }
            let fieldsLines = storedProps
                + ["init(\(validatedParameters)) {"]
                + initAssigns.map { indent($0) }
                + ["}"]
            let fieldsBody = fieldsLines.map { indent($0) }.joined(separator: "\n")
            viewBody.append("private final class _BebopViewFields: Sendable {\n\(fieldsBody)\n}")
            viewBody.append(
                """
                private enum _BebopViewStorage: Sendable {
                    case values(_BebopViewFields)
                    case indexed(BebopIndexedStructView)
                }
                private let _bebopStorage: _BebopViewStorage
                """)
            for (row, field) in viewFields.enumerated() where !isScalarField(field.type) {
                let type = try TypeMapper.viewType(for: field.type)
                let read = try TypeMapper.viewReadExpression(for: field.type, reader: "_field")
                viewBody.append(
                    """
                    fileprivate static func _readField\(row)(from _field: inout BebopViewReader) throws -> \(type) {
                    \(indent(read))
                    }
                    """)
            }
        }
        for (row, field) in viewFields.enumerated() {
            let type = try TypeMapper.viewType(for: field.type)
            if indexedFields {
                let indexedAccess: String
                if isScalarField(field.type) {
                    let read = try TypeMapper.viewReadExpression(for: field.type, reader: "$0")
                    indexedAccess = "return _indexed._field(\(row)) { \(read) }"
                } else {
                    indexedAccess = "return _indexed._field(\(row), Self._readField\(row))"
                }
                viewBody.append(
                    """
                    \(field.doc)\(vis)var \(field.swiftName): \(type) {
                        switch _bebopStorage {
                        case .values(let _values):
                            return _values.\(field.swiftName)
                        case .indexed(let _indexed):
                            \(indexedAccess)
                        }
                    }
                    """)
            } else {
                viewBody.append("\(field.doc)\(vis)let \(field.swiftName): \(type)")
            }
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
        if def.viewIndexId != nil {
            viewBody += GenerateViewIndex.viewInitializers(
                record: name, visibility: vis, expectsRoot: !isFixed
            )
        }
        let parameterSuffix = validatedParameters.isEmpty ? "" : ", " + validatedParameters
        var validatedBody = [
            "self.encoded = encoded",
            "self._decodeLimits = limits",
        ]
        let viewArguments = viewFields.map { "\($0.swiftName): \($0.swiftName)" }.joined(separator: ", ")
        if indexedFields {
            validatedBody.append("self._bebopStorage = .values(_BebopViewFields(\(viewArguments)))")
            viewBody.append(
                """
                fileprivate init(indexed: BebopIndexedStructView, limits: BebopDecodeLimits) {
                    self.encoded = indexed.encoded
                    self._decodeLimits = limits
                    self._bebopStorage = .indexed(indexed)
                }
                """)
        } else {
            validatedBody.append(contentsOf: viewFields.map { "self.\($0.swiftName) = \($0.swiftName)" })
        }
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

        var readViewBody: [String] = []
        var skipViewBody: [String] = []
        let scalarSize = structDef.fixedSize ?? 0
        let scalarFields = scalarSize != 0 && viewFields.allSatisfy { isScalarField($0.type) }
        if indexedFields {
            var validation: [String] = []
            for (row, field) in viewFields.enumerated() {
                if let kind = field.type.kind, let size = TypeMapper.scalarSize(kind) {
                    validation.append(
                        "try _reader._skipIndexedScalar(\(row), size: \(size), offsets: offsets)"
                    )
                    continue
                }
                let hasChild = GenerateViewIndex.hasBlock(field.type)
                validation.append(
                    "try _reader._validateIndexedField(\(row), offsets: offsets, hasChildIndex: \(hasChild), View._readField\(row))"
                )
            }
            let checkedFields = validation.map { indent($0) }.joined(separator: "\n")
            body.append(
                """
                private static func _validateIndexedFields(
                    from _reader: inout BebopViewReader, offsets: BebopIndexTable
                ) throws {
                \(checkedFields)
                }
                """)
            var checkedReads: [String] = []
            for (row, field) in viewFields.enumerated() {
                if let kind = field.type.kind, let size = TypeMapper.scalarSize(kind) {
                    let read = try TypeMapper.viewReadExpression(for: field.type, reader: "$0")
                    checkedReads.append(
                        "let \(field.swiftName) = try _reader._readIndexedScalar(\(row), size: \(size), offsets: _bebopFieldOffsets) { \(read) }"
                    )
                } else {
                    let hasChild = GenerateViewIndex.hasBlock(field.type)
                    checkedReads.append(
                        "let \(field.swiftName) = try _reader._readIndexedField(\(row), offsets: _bebopFieldOffsets, hasChildIndex: \(hasChild), View._readField\(row))"
                    )
                }
            }
            let checkedReadBody = checkedReads.map { indent($0) }.joined(separator: "\n")
            let checkedArgSuffix = viewArguments.isEmpty ? "" : ", " + viewArguments
            readViewBody.append("let _bebopRecordStart = _reader.position")
            readViewBody.append(
                """
                if let _bebopFieldOffsets = try _reader._recordIndex(fields: \(viewFields.count)) {
                    if let _bebopIndexed = try _reader._borrowIndexedStruct(_bebopFieldOffsets, fields: \(viewFields.count)) {
                        return View(indexed: _bebopIndexed, limits: _reader.limits)
                    }
                    if !_bebopFieldOffsets._isChecked {
                        try _validateIndexedFields(from: &_reader, offsets: _bebopFieldOffsets)
                        try _reader._finishIndexedRecord(_bebopFieldOffsets, fields: \(viewFields.count))
                        return View(indexed: _reader._makeIndexedStructView(from: _bebopRecordStart, table: _bebopFieldOffsets, fields: \(viewFields.count)), limits: _reader.limits)
                    }
                \(checkedReadBody)
                    try _reader._finishIndexedRecord(_bebopFieldOffsets, fields: \(viewFields.count))
                    return View(validated: _reader.view(from: _bebopRecordStart), limits: _reader.limits\(checkedArgSuffix))
                }
                """)
            skipViewBody.append(
                """
                if let offsets = try _reader._recordIndex(fields: \(viewFields.count)) {
                    try _validateIndexedFields(from: &_reader, offsets: offsets)
                    try _reader._finishIndexedRecord(offsets, fields: \(viewFields.count))
                    return
                }
                """)
            for (row, field) in viewFields.enumerated() {
                if let kind = field.type.kind, let size = TypeMapper.scalarSize(kind) {
                    let read = try TypeMapper.viewReadExpression(for: field.type, reader: "_reader")
                    readViewBody.append("let \(field.swiftName) = \(read)")
                    skipViewBody.append("try _reader.skipBytes(count: \(size))")
                } else {
                    readViewBody.append("let \(field.swiftName) = try View._readField\(row)(from: &_reader)")
                    skipViewBody.append("let _ = try View._readField\(row)(from: &_reader)")
                }
            }
        } else if !scalarFields {
            if def.viewIndexId != nil {
                readViewBody.append("try _reader._expectNoIndex()")
            }
            readViewBody.append("let _bebopRecordStart = _reader.position")
            for field in viewFields {
                let read = try TypeMapper.viewReadExpression(for: field.type, reader: "_reader")
                readViewBody.append("let \(field.swiftName) = \(read)")
            }
        }
        let argumentSuffix = viewArguments.isEmpty ? "" : ", " + viewArguments
        if scalarFields {
            if def.viewIndexId != nil {
                readViewBody.append("try _reader._expectNoIndex()")
            }
            let reads = try viewFields.map { field in
                let read = try TypeMapper.readExpression(for: field.type, reader: "_bebopScalars")
                return "let \(field.swiftName) = \(read)"
            }
            let decode = ["var _bebopScalars = BebopReader(data: _bebopRaw, limits: _reader.limits)"]
                + reads + ["return View(validated: _bebopBytes, limits: _reader.limits\(argumentSuffix))"]
            readViewBody += [
                "let _bebopBytes = try _reader.readBytesView(count: \(scalarSize))",
                "return try _bebopBytes.withUnsafeBytes { _bebopRaw in",
            ] + decode.map { indent($0) } + ["}"]
        } else {
            readViewBody.append(
                "return View(validated: _reader.view(from: _bebopRecordStart), limits: _reader.limits\(argumentSuffix))"
            )
        }
        let readViewBodyString = readViewBody.map { indent($0) }.joined(separator: "\n")
        body.append(
            "\(vis)static func readView(from _reader: inout BebopViewReader) throws -> View {\n\(readViewBodyString)\n}"
        )
        if indexedFields {
            let skip = skipViewBody.map { indent($0) }.joined(separator: "\n")
            body.append(
                "\(vis)static func skipView(from _reader: inout BebopViewReader) throws {\n\(skip)\n}"
            )
        }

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
        let record = def.viewIndexId == nil ? "BebopRecord" : "BebopIndexedRecord"
        return ["\(prefix)\(vis)struct \(name): \(record), BebopFieldVisitable {\n\(bodyStr)\n}"]
    }

    private static func isScalarField(_ type: TypeDescriptor) -> Bool {
        guard let kind = type.kind else { return false }
        return TypeMapper.scalarSize(kind) != nil
    }
}
