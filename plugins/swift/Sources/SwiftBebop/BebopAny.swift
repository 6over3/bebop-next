/// A type-erased Bebop record that carries its type URL alongside raw bytes.
///
/// Use `pack(_:)` to wrap a concrete record and `unpack(as:)` to recover it.
/// The type URL format is `"type.bebop.sh/<fqn>"` by default.
public struct BebopAny: BebopRecord, BebopFieldVisitable {
    /// Default prefix prepended to fully-qualified names in type URLs.
    public static let typeURLPrefix = "type.bebop.sh/"

    /// The fully-qualified type URL identifying the packed record type.
    public let typeURL: String

    /// The raw Bebop-encoded bytes of the packed record.
    public let value: [UInt8]

    public init(typeURL: String, value: [UInt8]) {
        self.typeURL = typeURL
        self.value = value
    }

    public static func decode(from reader: inout BebopReader) throws -> BebopAny {
        let layout = try reader.readStructLayout(segments: 2)
        let typeURL = try reader.readStructField(layout, segment: 0, offset: 0, trailing: 0, width: nil) {
            try $0.readString(bounded: true)
        }
        let value = try reader.readStructField(layout, segment: 1, offset: 0, trailing: 0, width: nil) {
            try $0.readByteArray(bounded: true)
        }
        return BebopAny(typeURL: typeURL, value: value)
    }

    public func encode(to writer: inout BebopWriter) {
        let boundaries = writer.beginBoundaries(count: 2)
        writer.writeString(typeURL, bounded: true)
        writer.markBoundary(1, in: boundaries)
        writer.writeBytes(value)
        writer.endBoundaries(boundaries)
    }

    public var encodedSize: Int {
        9 + typeURL.utf8.count + value.count
    }

    public struct View: BebopRecordView {
        public let encoded: BebopView
        public let typeURL: BebopStringView
        public let value: BebopView
        private let limits: BebopDecodeLimits

        public init(
            _ bytes: [UInt8],
            limits: BebopDecodeLimits = .default
        ) throws {
            try self.init(BebopView(bytes), limits: limits)
        }

        public init(
            _ encoded: BebopView,
            limits: BebopDecodeLimits = .default
        ) throws {
            var reader = BebopViewReader(encoded, limits: limits)
            self = try BebopAny.readView(from: &reader)
            try reader.finish()
        }

        fileprivate init(
            validated encoded: BebopView,
            typeURL: BebopStringView,
            value: BebopView,
            limits: BebopDecodeLimits
        ) {
            self.encoded = encoded
            self.typeURL = typeURL
            self.value = value
            self.limits = limits
        }

        public func decoded() throws -> BebopAny {
            try encoded.withUnsafeBytes { bytes in
                var reader = BebopReader(data: bytes, limits: limits)
                return try BebopAny.decode(from: &reader)
            }
        }
    }

    public static func readView(from reader: inout BebopViewReader) throws -> View {
        let start = reader.position
        let layout = try reader.readStructLayout(segments: 2)
        let typeURL = try reader.readStructField(layout, segment: 0, offset: 0, trailing: 0, width: nil) {
            try $0.readStringView(bounded: true)
        }
        let value = try reader.readStructField(layout, segment: 1, offset: 0, trailing: 0, width: nil) {
            try $0.readByteArrayView(bounded: true).bytes
        }
        return View(
            validated: reader.view(from: start),
            typeURL: typeURL,
            value: value,
            limits: reader.limits)
    }

    // MARK: - Pack / Unpack / Is

    /// Wrap a concrete record into a `BebopAny`.
    ///
    /// - Parameters:
    ///   - record: The record to serialize and wrap.
    ///   - prefix: URL prefix prepended to the record's FQN.
    public static func pack<T: BebopRecord & BebopReflectable>(
        _ record: T, prefix: String = typeURLPrefix
    ) -> BebopAny {
        BebopAny(
            typeURL: prefix + T.bebopReflection.fqn,
            value: record.encode()
        )
    }

    /// Decode the packed bytes as a concrete record type.
    ///
    /// - Parameter type: The expected record type.
    /// - Throws: `BebopDecodingError.typeMismatch` if the type URL doesn't match.
    public func unpack<T: BebopRecord & BebopReflectable>(
        as type: T.Type
    ) throws -> T {
        guard self.is(type) else {
            throw BebopDecodingError.typeMismatch(
                expected: T.bebopReflection.fqn,
                actual: typeName ?? typeURL
            )
        }
        return try T.decode(from: value)
    }

    /// Check whether this `BebopAny` wraps the given record type.
    public func `is`<T: BebopReflectable>(_: T.Type) -> Bool {
        typeName == T.bebopReflection.fqn
    }

    /// The bare type name extracted from the type URL (after the last `/`).
    public var typeName: String? {
        guard let idx = typeURL.lastIndex(of: "/") else { return nil }
        return String(typeURL[typeURL.index(after: idx)...])
    }

    // MARK: - Reflection

    public func visitFields<Visitor: BebopFieldVisitor>(_ visitor: inout Visitor) {
        let fields = Self.bebopReflection.fields
        visitor.visit(typeURL, field: fields[0])
        visitor.visit(value, field: fields[1])
    }

    public func visitPresentFields<Visitor: BebopFieldVisitor>(_ visitor: inout Visitor) {
        visitFields(&visitor)
    }

    public static let bebopReflection = BebopTypeReflection(
        name: "BebopAny",
        fqn: "bebop.Any",
        kind: .struct,
        detail: .struct(
            StructReflection(fields: [
                BebopFieldReflection(name: "type_url", index: 0, typeName: "string", type: .string),
                BebopFieldReflection(name: "value", index: 0, typeName: "byte[]", type: .array(element: .byte)),
            ]))
    )
}
