import BebopPlugin

enum GenerateMessage {
    static func generate(
        _ def: DefinitionDescriptor, nested: [String] = [], options: GeneratorOptions
    ) throws -> [String] {
        guard let defName = def.name else {
            throw CodegenError.malformedDefinition("message missing name")
        }
        guard let defFqn = def.fqn else {
            throw CodegenError.malformedDefinition("message '\(defName)' missing fqn")
        }
        guard let messageDef = def.messageDef else {
            throw CodegenError.malformedDefinition("message '\(defName)' missing body")
        }
        let fields = messageDef.fields ?? []
        let name = NamingPolicy.typeName(defName)
        let vis = effectiveVisibility(for: def, options: options)
        let prefix = declPrefix(doc: def.documentation, decorators: def.decorators)

        let fieldDecls = try fields.map {
            field -> (
                name: String, swiftName: String, type: TypeDescriptor, swiftType: String, index: UInt32,
                prefix: String, deprecated: Bool
            ) in
            guard let fName = field.name else {
                throw CodegenError.malformedDefinition("message '\(defName)' field missing name")
            }
            guard let fType = field.type else {
                throw CodegenError.malformedDefinition("message '\(defName)' field '\(fName)' missing type")
            }
            guard let fIndex = field.index else {
                throw CodegenError.malformedDefinition(
                    "message '\(defName)' field '\(fName)' missing index")
            }
            return try (
                name: fName,
                swiftName: NamingPolicy.fieldName(fName),
                type: fType,
                swiftType: TypeMapper.swiftType(for: fType),
                index: fIndex,
                prefix: declPrefix(doc: field.documentation, decorators: field.decorators),
                deprecated: field.isDeprecated
            )
        }.sorted { $0.index < $1.index }
        try validateUniqueGeneratedNames(
            fieldDecls.map(\.swiftName),
            in: "message '\(defName)'"
        )
        var fieldIndexes: Set<UInt32> = []
        for field in fieldDecls {
            guard field.index > 0, field.index <= UInt8.max else {
                throw CodegenError.malformedDefinition(
                    "message '\(defName)' field '\(field.name)' index must be between 1 and 255"
                )
            }
            guard fieldIndexes.insert(field.index).inserted else {
                throw CodegenError.malformedDefinition(
                    "message '\(defName)' has duplicate field index \(field.index)"
                )
            }
        }

        let wireFields = fieldDecls.filter { !$0.deprecated }
        var body: [String] = []

        let initParams = fieldDecls.map { "\($0.swiftName): \($0.swiftType)? = nil" }.joined(
            separator: ", ")
        let copyArguments = fieldDecls.map { "\($0.swiftName): \($0.swiftName)" }.joined(
            separator: ", ")
        if fieldDecls.isEmpty {
            body.append("\(vis)init() {}")
        } else {
            let storageFields = fieldDecls.map { "var \($0.swiftName): \($0.swiftType)?" }
            let storageAssignments = fieldDecls.map { "self.\($0.swiftName) = \($0.swiftName)" }
            let storageLines = storageFields
                + ["init(\(initParams)) {"]
                + storageAssignments.map { "    " + $0 }
                + ["}", "func copy() -> _BebopStorage { _BebopStorage(\(copyArguments)) }"]
            let storageBody = storageLines.map { indent($0) }.joined(separator: "\n")
            body.append("private final class _BebopStorage: @unchecked Sendable {\n\(storageBody)\n}")
            body.append("private var _bebopStorage: _BebopStorage")

            for f in fieldDecls {
                body.append(
                    """
                    \(f.prefix)\(vis)var \(f.swiftName): \(f.swiftType)? {
                        get { _bebopStorage.\(f.swiftName) }
                        set {
                            if !isKnownUniquelyReferenced(&_bebopStorage) { _bebopStorage = _bebopStorage.copy() }
                            _bebopStorage.\(f.swiftName) = newValue
                        }
                    }
                    """)
            }

            body.append("\(vis)init(\(initParams)) { _bebopStorage = _BebopStorage(\(copyArguments)) }")
        }

        // ==
        var eqBody: [String] = []
        for field in fieldDecls {
            let lhsField = "lhs._bebopStorage.\(field.swiftName)"
            let rhsField = "rhs._bebopStorage.\(field.swiftName)"
            if CollectionConformance.containsFixedArray(field.type) {
                eqBody.append("switch (\(lhsField), \(rhsField)) {")
                eqBody.append("case (.none, .none): break")
                eqBody.append("case let (.some(left), .some(right)):")
                eqBody.append(
                    contentsOf: try CollectionConformance.equalityLines(
                        type: field.type,
                        lhs: "left",
                        rhs: "right"
                    ).map { "    " + $0 }
                )
                eqBody.append("default: return false")
                eqBody.append("}")
            } else {
                eqBody.append(
                    "if \(lhsField) != \(rhsField) { return false }"
                )
            }
        }
        eqBody.append("return true")
        let eqBodyStr = eqBody.map { indent($0) }.joined(separator: "\n")
        let boolType = TypeMapper.unshadow("Bool")
        body.append("\(vis)static func == (lhs: \(name), rhs: \(name)) -> \(boolType) {\n\(eqBodyStr)\n}")

        // hash
        var hashBody: [String] = []
        for f in fieldDecls {
            let storageField = "_bebopStorage.\(f.swiftName)"
            if CollectionConformance.containsFixedArray(f.type) {
                hashBody.append("if let value = \(storageField) {")
                hashBody.append("    hasher.combine(true)")
                hashBody.append(
                    contentsOf: try CollectionConformance.hashLines(type: f.type, value: "value")
                        .map { "    " + $0 }
                )
                hashBody.append("} else {")
                hashBody.append("    hasher.combine(false)")
                hashBody.append("}")
            } else {
                hashBody.append("hasher.combine(\(storageField))")
            }
        }
        let hashBodyStr = hashBody.map { indent($0) }.joined(separator: "\n")
        body.append("\(vis)func hash(into hasher: inout Hasher) {\n\(hashBodyStr)\n}")

        // decode
        var decodeBody: [String] = [
            "// @@bebop_insertion_point(decode_start:\(defName))",
        ]
        for f in wireFields {
            decodeBody.append("var \(f.swiftName): \(f.swiftType)? = nil")
        }
        for f in wireFields {
            let readExpr = try TypeMapper.readExpression(for: f.type, reader: "fieldReader")
            decodeBody.append("try withField(\(f.index)) { fieldReader in")
            decodeBody.append(indent("\(f.swiftName) = \(readExpr)"))
            decodeBody.append("}")
        }
        decodeBody.append("// @@bebop_insertion_point(decode_end:\(defName))")
        let args = fieldDecls.map { field in
            if field.deprecated {
                return "\(field.swiftName): nil"
            }
            return "\(field.swiftName): \(field.swiftName)"
        }.joined(separator: ", ")
        decodeBody.append("return \(name)(\(args))")
        let messageDecodeBody = decodeBody.map { indent($0) }.joined(separator: "\n")
        let decodeBodyStr = indent(
            "return try reader.readMessage { withField in\n\(messageDecodeBody)\n}"
        )
        body.append(
            "\(vis)static func decode(from reader: inout BebopReader) throws -> \(name) {\n\(decodeBodyStr)\n}"
        )

        // encode
        var encodeBody: [String] = [
            "// @@bebop_insertion_point(encode_start:\(defName))",
            "let payloadStart = writer.beginMessage()",
        ]
        if !wireFields.isEmpty {
            encodeBody.append("var tags = InlineArray<\(wireFields.count), UInt8> { _ in 0 }")
            encodeBody.append("var offsets = InlineArray<\(wireFields.count), UInt32> { _ in 0 }")
            encodeBody.append("var fieldCount = 0")
        }
        for f in wireFields {
            let writeExpr = try TypeMapper.writeExpression(for: f.type, value: "_v")
            encodeBody.append(
                "if let _v = _bebopStorage.\(f.swiftName) {\n    tags[fieldCount] = \(String(f.index))\n    offsets[fieldCount] = UInt32(writer.position - payloadStart)\n    fieldCount += 1\n\(indent(writeExpr))\n}"
            )
        }
        if wireFields.isEmpty {
            encodeBody.append("writer.endMessage(payloadStart: payloadStart)")
        } else {
            encodeBody.append(
                "writer.endMessage(payloadStart: payloadStart, tags: tags, offsets: offsets, count: fieldCount)"
            )
        }
        encodeBody.append("// @@bebop_insertion_point(encode_end:\(defName))")
        let encodeBodyStr = encodeBody.map { indent($0) }.joined(separator: "\n")
        body.append("\(vis)func encode(to writer: inout BebopWriter) {\n\(encodeBodyStr)\n}")

        if let indexID = def.viewIndexId {
            var indexed = [
                "let payloadStart = writer.beginMessage()",
                GenerateViewIndex.reserveRecord(fields: fieldDecls.count),
            ]
            if !wireFields.isEmpty {
                indexed += [
                    "var tags = InlineArray<\(wireFields.count), UInt8> { _ in 0 }",
                    "var offsets = InlineArray<\(wireFields.count), UInt32> { _ in 0 }",
                    "var fieldCount = 0",
                ]
            }
            for (row, field) in fieldDecls.enumerated() where !field.deprecated {
                let statements = [
                    "tags[fieldCount] = \(field.index)",
                    "guard let _bebopOffset = UInt32(exactly: writer.position - payloadStart) else { throw BebopIndexError.sizeOverflow }",
                    "offsets[fieldCount] = _bebopOffset",
                    "fieldCount += 1",
                ] + (try GenerateViewIndex.field(field.type, value: "_value", row: row))
                indexed.append("if let _value = _bebopStorage.\(field.swiftName) {\n"
                    + statements.map { indent($0) }.joined(separator: "\n") + "\n}")
            }
            indexed.append(GenerateViewIndex.finishRecord(fields: fieldDecls.count))
            if wireFields.isEmpty {
                indexed.append("writer.endMessage(payloadStart: payloadStart)")
            } else {
                indexed.append("writer.endMessage(payloadStart: payloadStart, tags: tags, offsets: offsets, count: fieldCount)")
            }
            indexed.append("return record.offset")
            body += GenerateViewIndex.declarations(id: indexID, visibility: vis, lines: indexed)
        }

        // encodedSize
        if wireFields.isEmpty {
            body.append("\(vis)var encodedSize: Int { 5 }")
        } else {
            var sizeBody = [
                "var tags = InlineArray<\(wireFields.count), UInt8> { _ in 0 }",
                "var fieldCount = 0",
                "var payloadSize = 0",
            ]
            for f in wireFields {
                let sizeExpr = try TypeMapper.sizeExpression(for: f.type, value: "_v")
                let needsValue = sizeExpr.contains("_v")
                if needsValue {
                    sizeBody.append(
                        "if let _v = _bebopStorage.\(f.swiftName) { tags[fieldCount] = \(f.index); fieldCount += 1; payloadSize += \(sizeExpr) }"
                    )
                } else {
                    sizeBody.append(
                        "if _bebopStorage.\(f.swiftName) != nil { tags[fieldCount] = \(f.index); fieldCount += 1; payloadSize += \(sizeExpr) }"
                    )
                }
            }
            sizeBody.append(
                "return BebopMessageLayout.encodedSize(payloadSize: payloadSize, tags: tags, count: fieldCount)"
            )
            let sizeBodyStr = sizeBody.map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)var encodedSize: Int {\n\(sizeBodyStr)\n}")
        }

        // coding keys
        if !fieldDecls.isEmpty {
            let ckFields = fieldDecls.map { (swiftName: $0.swiftName, originalName: $0.name) }
            body.append(codingKeysDecl(ckFields))
        }

        if !fieldDecls.isEmpty {
            var encCodableBody = ["var container = encoder.container(keyedBy: CodingKeys.self)"]
            for f in fieldDecls {
                if CollectionConformance.requiresCustomCoding(f.type) {
                    encCodableBody.append("if let _value = _bebopStorage.\(f.swiftName) {")
                    encCodableBody.append(contentsOf: try CollectionConformance.encodeFieldLines(
                        type: f.type, value: "_value", key: f.swiftName
                    ).map { indent($0) })
                    encCodableBody.append("}")
                } else {
                    encCodableBody.append(
                        "try container.encodeIfPresent(_bebopStorage.\(f.swiftName), forKey: .\(f.swiftName))"
                    )
                }
            }
            let encCodableStr = encCodableBody.map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)func encode(to encoder: Encoder) throws {\n\(encCodableStr)\n}")

            var decCodableBody = [
                "let container = try decoder.container(keyedBy: CodingKeys.self)",
                "self.init()",
            ]
            for f in fieldDecls {
                if CollectionConformance.requiresCustomCoding(f.type) {
                    decCodableBody.append("if container.contains(.\(f.swiftName)), try !container.decodeNil(forKey: .\(f.swiftName)) {")
                    let expression = try CollectionConformance.decodeFieldExpression(
                        type: f.type, key: f.swiftName
                    ).replacingOccurrences(of: "\n", with: "\n    ")
                    decCodableBody.append("    _bebopStorage.\(f.swiftName) = try \(expression)")
                    decCodableBody.append("}")
                } else {
                    decCodableBody.append(
                        "_bebopStorage.\(f.swiftName) = try container.decodeIfPresent(\(f.swiftType).self, forKey: .\(f.swiftName))"
                    )
                }
            }
            let decCodableStr = decCodableBody.map { indent($0) }.joined(separator: "\n")
            body.append("\(vis)init(from decoder: Decoder) throws {\n\(decCodableStr)\n}")
        }

        let viewNames = NamingPolicy.viewFieldNames(fieldDecls.map(\.swiftName))
        let viewFields = zip(fieldDecls, viewNames).map { original, name in
            var field = original
            field.swiftName = name
            return field
        }
        var viewBody: [String] = ["private let message: BebopMessageView"]
        for (slot, f) in viewFields.enumerated() where !f.deprecated {
            let viewType = try TypeMapper.viewType(for: f.type)
            let readExpr = try TypeMapper.viewReadExpression(for: f.type, reader: "fieldReader")
            viewBody.append(
                """
                fileprivate static func _readField\(slot)(from fieldReader: inout BebopViewReader) throws -> \(viewType) {
                \(indent(readExpr))
                }
                """)
        }
        for (slot, f) in viewFields.enumerated() {
            let viewType = try TypeMapper.viewType(for: f.type)
            if f.deprecated {
                viewBody.append("\(f.prefix)\(vis)var \(f.swiftName): \(viewType)? { nil }")
                continue
            }
            let call: String
            if def.viewIndexId != nil {
                let hasChild = GenerateViewIndex.hasBlock(f.type)
                call = "try message._decodeIndexedField(\(f.index), slot: \(slot), fields: \(viewFields.count), hasChildIndex: \(hasChild), Self._readField\(slot))"
            } else {
                call = "try message.decodeField(\(f.index), Self._readField\(slot))"
            }
            viewBody.append(
                """
                \(f.prefix)\(vis)var \(f.swiftName): \(viewType)? {
                    get throws {
                        \(call)
                    }
                }
                """)
        }
        viewBody.append("\(vis)var encoded: BebopView { message.encoded }")
        viewBody.append("\(vis)func field(_ tag: UInt8) -> BebopView? { message.field(tag) }")
        viewBody.append(
            "\(vis)init(_ bytes: [UInt8], limits: BebopDecodeLimits = .default) throws { try self.init(BebopView(bytes), limits: limits) }"
        )
        viewBody.append(
            "\(vis)init(_ encoded: BebopView, limits: BebopDecodeLimits = .default) throws { try self.init(indexed: BebopMessageView(encoded, limits: limits)) }"
        )
        if def.viewIndexId != nil {
            let open = [
                "let (_bebopMessage, _bebopChecker) = try BebopMessageView._open(",
                "    encoded, index: index, schemaID: \(name).viewIndexID, mapLookup: mapLookup, limits: limits",
                ")",
                "var message = _bebopMessage",
                "if message._needsViewIndexValidation {",
                "    try \(name)._validateView(message, checker: _bebopChecker)",
                "    try _bebopChecker?.finish()",
                "    message = message._withValidatedViewIndex()",
                "}",
                "if mapLookup == .hash {",
                "    message._finishMapLookups()",
                "}",
                "self = View(indexed: message)",
            ]
            viewBody += GenerateViewIndex.viewInitializers(record: name, visibility: vis, open: open)
        }
        let indexedInitBody = ["self.message = message"]
        let indexedInitBodyString = indexedInitBody.map { indent($0) }.joined(separator: "\n")
        viewBody.append(
            "fileprivate init(indexed message: consuming BebopMessageView) {\n\(indexedInitBodyString)\n}"
        )
        let decodedBody = [
            "try message.encoded.withUnsafeBytes { bytes in",
            "    var reader = BebopReader(data: bytes, limits: message.limits)",
            "    return try \(name).decode(from: &reader)",
            "}",
        ].map { indent($0) }.joined(separator: "\n")
        viewBody.append("\(vis)func decoded() throws -> \(name) {\n\(decodedBody)\n}")
        let viewBodyString = viewBody.map { indent($0) }.joined(separator: "\n\n")
        body.append("\(vis)struct View: BebopRecordView {\n\(viewBodyString)\n}")

        if def.viewIndexId != nil {
            var validationLines = [
                "let _bebopTable = try message._beginValidation(fields: \(viewFields.count), checker: checker)",
            ]
            for (slot, field) in viewFields.enumerated() {
                if field.deprecated {
                    validationLines.append(
                        "try message._validateAbsentField(slot: \(slot), table: _bebopTable)"
                    )
                } else {
                    let hasChild = GenerateViewIndex.hasBlock(field.type)
                    validationLines.append(
                        "try message._validateField(\(field.index), slot: \(slot), table: _bebopTable, checker: checker, hasChildIndex: \(hasChild), View._readField\(slot))"
                    )
                }
            }
            validationLines.append(
                "try message._validateEndRow(fields: \(viewFields.count), table: _bebopTable)"
            )
            let validationBody = validationLines.map { indent($0) }.joined(separator: "\n")
            body.append(
                """
                \(vis)static func readView(from reader: inout BebopViewReader, nested: Swift.Bool = false) throws -> View {
                    try reader._readMessageView(nested: nested, _readView)
                }
                """)
            body.append(
                """
                private static func _validateView(
                    _ message: borrowing BebopMessageView, checker: _BebopIndexChecker?
                ) throws {
                \(validationBody)
                }
                """)
            body.append(
                """
                private static func _readView(
                    _ message: consuming BebopMessageView, _ checker: _BebopIndexChecker?
                ) throws -> View {
                    if message._needsViewIndexValidation {
                        try _validateView(message, checker: checker)
                        return View(indexed: message._withValidatedViewIndex())
                    }
                    return View(indexed: message)
                }
                """)
        } else {
            body.append(
                """
                \(vis)static func readView(from reader: inout BebopViewReader, nested: Swift.Bool = false) throws -> View {
                    if nested {
                        return try reader.readNestedMessageView { View(indexed: $0) }
                    }
                    return try View(indexed: reader.readMessageView())
                }
                """)
        }

        body.append(try ReflectionGenerator.definition(
            def, name: defName, fqn: defFqn, kind: "message",
            detail: try ReflectionGenerator.record(fields.sorted { ($0.index ?? 0) < ($1.index ?? 0) }, message: true), visibility: vis
        ))
        body.append(contentsOf: try ReflectionGenerator.visitors(
            fields.sorted { ($0.index ?? 0) < ($1.index ?? 0) }, message: true, visibility: vis
        ))

        for decl in nested {
            body.append(decl)
        }

        body.append("// @@bebop_insertion_point(message_scope:\(defName))")

        let bodyStr = body.map { indent($0) }.joined(separator: "\n\n")
        return [
            "\(prefix)\(vis)struct \(name): \(def.viewIndexId == nil ? "BebopRecord" : "BebopIndexedRecord"), BebopFieldVisitable {\n\(bodyStr)\n}",
        ]
    }
}
