import Synchronization

/// An immutable, zero-copy slice of Bebop-encoded bytes.
///
/// A view retains the original array's copy-on-write storage. Creating nested
/// views does not copy their payload bytes.
public struct BebopView: Sendable, RandomAccessCollection {
    public typealias Element = UInt8
    public typealias Index = Int

    @usableFromInline
    let storage: [UInt8]

    @usableFromInline
    let bounds: Range<Int>

    /// Creates a view over an encoded byte array without copying its storage.
    @inlinable
    public init(_ bytes: [UInt8]) {
        storage = bytes
        bounds = bytes.indices
    }

    @usableFromInline
    init(storage: [UInt8], bounds: Range<Int>) {
        self.storage = storage
        self.bounds = bounds
    }

    @inlinable
    public var startIndex: Int { 0 }

    @inlinable
    public var endIndex: Int { bounds.count }

    @inlinable
    public subscript(position: Int) -> UInt8 {
        precondition(position >= 0 && position < bounds.count, "BebopView index out of bounds")
        return storage[bounds.lowerBound + position]
    }

    @inlinable
    public func index(after index: Int) -> Int { index + 1 }

    @inlinable
    public func index(before index: Int) -> Int { index - 1 }

    @inlinable
    public func lexicographicallyPrecedes(_ other: BebopView) -> Bool {
        withUnsafeBytes { left in
            other.withUnsafeBytes { right in
                left.lexicographicallyPrecedes(right)
            }
        }
    }

    /// Provides contiguous access to this slice without allocating.
    @inlinable
    public func withUnsafeBytes<Result>(
        _ body: (UnsafeRawBufferPointer) throws -> Result
    ) rethrows -> Result {
        try storage.withUnsafeBytes { bytes in
            let base = bytes.baseAddress.map { $0 + bounds.lowerBound }
            return try body(UnsafeRawBufferPointer(start: base, count: bounds.count))
        }
    }

    /// Materializes this slice as an independent byte array.
    public var bytes: [UInt8] {
        withUnsafeBytes { source in
            [UInt8](unsafeUninitializedCapacity: source.count) { destination, count in
                if !source.isEmpty {
                    UnsafeMutableRawPointer(destination.baseAddress!).copyMemory(
                        from: source.baseAddress!,
                        byteCount: source.count
                    )
                }
                count = source.count
            }
        }
    }

    @usableFromInline
    func slice(_ range: Range<Int>) -> BebopView {
        precondition(range.lowerBound >= 0 && range.upperBound <= count)
        return BebopView(
            storage: storage,
            bounds: (bounds.lowerBound + range.lowerBound)..<(bounds.lowerBound + range.upperBound)
        )
    }
}

/// Common surface implemented by generated immutable record views.
public protocol BebopRecordView: Sendable {
    associatedtype Decoded: BebopRecord

    /// The complete encoded record backing this view.
    var encoded: BebopView { get }

    /// Materializes the ordinary generated value.
    func decoded() throws -> Decoded
}

public extension BebopRecordView {
    /// Copies the original encoding without decoding and re-encoding the value.
    func encode() -> [UInt8] { encoded.bytes }
}

/// Field storage for a validated struct backed by a view index.
public struct BebopIndexedStructView: Sendable {
    public let encoded: BebopView
    fileprivate let table: BebopIndexTable
    fileprivate let limits: BebopDecodeLimits
    fileprivate let depth: UInt16
    fileprivate let fieldCount: Int

    public func field<Value>(_ row: Int, _ decode: (inout BebopViewReader) throws -> Value) -> Value {
        precondition(row >= 0 && row < fieldCount, "Bebop struct field is out of bounds")
        do {
            let (bytes, child) = try table.entry(in: encoded, row: row)
            return try BebopViewReader.decodeIndexed(
                bytes, cursor: child, limits: limits, depth: depth,
                validateStrings: false, decode
            )
        } catch {
            preconditionFailure("validated Bebop struct invariant failed: \(error)")
        }
    }
}

/// A validated, immutable UTF-8 string that remains backed by encoded bytes.
public struct BebopStringView: Sendable, Hashable, CustomStringConvertible {
    public let rawBytes: BebopView

    @usableFromInline
    init(validated rawBytes: BebopView) {
        self.rawBytes = rawBytes
    }

    /// Borrows the validated contents as a native UTF-8 span without copying
    /// or repeating UTF-8 validation.
    @inlinable
    public borrowing func withUTF8Span<Result>(
        _ body: (borrowing UTF8Span) throws -> Result
    ) rethrows -> Result {
        try rawBytes.withUnsafeBytes { bytes in
            let codeUnits = bytes.bindMemory(to: UInt8.self)
            return try body(UTF8Span(unchecked: codeUnits.span))
        }
    }

    /// Materializes the string value without repeating UTF-8 validation.
    @inlinable
    public var string: String {
        withUTF8Span { String(copying: $0) }
    }

    @inlinable
    public var description: String { string }

    @inlinable
    public static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.withUTF8Span { left in
            rhs.withUTF8Span { right in left.isCanonicallyEquivalent(to: right) }
        }
    }

    @inlinable
    public static func == (lhs: Self, rhs: String) -> Bool {
        lhs.withUTF8Span { $0.isCanonicallyEquivalent(to: rhs.utf8Span) }
    }

    @inlinable
    public static func == (lhs: String, rhs: Self) -> Bool { rhs == lhs }

    @inlinable
    public func hash(into hasher: inout Hasher) {
        string.hash(into: &hasher)
    }
}

/// A cursor used by generated views to validate and slice encoded values.
public struct BebopViewReader: Sendable {
    public let encoded: BebopView

    @usableFromInline
    var offset: Int
    @usableFromInline let decodeLimits: BebopDecodeLimits
    @usableFromInline var depth: UInt16
    var indexCursor: BebopIndexCursor?
    var plainMapLookups: BebopMapLookups?
    var validateStrings = true

    @inlinable
    public init(
        _ encoded: BebopView,
        limits: BebopDecodeLimits = .default
    ) {
        self.init(encoded, limits: limits, depth: 0)
    }

    @usableFromInline
    init(_ encoded: BebopView, limits: BebopDecodeLimits, depth: UInt16) {
        self.encoded = encoded
        offset = 0
        decodeLimits = limits
        self.depth = depth
    }

    public init(
        _ encoded: BebopView, index: BebopViewIndexInput?, schemaID: UInt128,
        mapLookup: BebopMapLookup? = nil,
        limits: BebopDecodeLimits = .default
    ) throws {
        self.init(encoded, limits: limits, depth: 0)
        var lookups: BebopMapLookups?
        if mapLookup == .hash { lookups = BebopMapLookups() }
        if let index {
            indexCursor = try BebopIndexCursor.open(index, payload: encoded, id: schemaID, mapLookups: lookups)
            validateStrings = index.validation == .checked
        } else {
            plainMapLookups = lookups
        }
    }

    public func recordIndex(fields: Int) throws -> BebopIndexTable? {
        try indexCursor?.table(count: fields + 1, kind: .records)
    }

    /// Borrows an already checked record and advances to its end.
    public mutating func borrowIndexedStruct(
        _ table: BebopIndexTable, fields: Int
    ) throws -> BebopIndexedStructView? {
        guard table.cursor.validation == .trusted,
              table.cursor.mapLookups?.preparing != true else {
            return nil
        }
        let start = table.word(0)
        guard table.offset(encoded) + offset == start else {
            throw BebopIndexError.malformedIndex
        }
        let bytes = try table.range(in: encoded, from: start, to: table.word(fields))
        offset += bytes.count
        return BebopIndexedStructView(
            encoded: bytes, table: table, limits: decodeLimits, depth: depth, fieldCount: fields)
    }

    /// Checks the extent of an indexed scalar and advances past it.
    public mutating func skipIndexedScalar(_ row: Int, size: Int, offsets: BebopIndexTable) throws {
        let (start, end) = offsets.bounds(row)
        guard Int(start) == offsets.offset(encoded) + offset,
              Int(end) - Int(start) == size,
              offsets.word(row, member: 1) == BebopIndexEncoding.none
        else {
            throw BebopIndexError.malformedIndex
        }
        try ensureBytes(size)
        offset += size
    }

    public mutating func readIndexedField<Value>(
        _ row: Int, offsets: BebopIndexTable?,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        guard let table = offsets else { return try decode(&self) }
        let (bytes, child) = try table.entry(in: encoded, row: row)
        guard bytes.bounds.lowerBound == encoded.bounds.lowerBound + offset else {
            throw BebopIndexError.malformedIndex
        }
        offset += bytes.count
        return try Self.decodeIndexed(bytes, cursor: child, limits: decodeLimits, depth: depth,
            validateStrings: validateStrings, decode)
    }

    static func decodeIndexed<Value>(
        _ bytes: BebopView, cursor: BebopIndexCursor?, limits: BebopDecodeLimits, depth: UInt16,
        validateStrings: Bool = true,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        var reader = BebopViewReader(bytes, limits: limits, depth: depth)
        reader.indexCursor = cursor
        reader.validateStrings = validateStrings
        let value = try decode(&reader)
        try reader.finish()
        return value
    }

    private mutating func indexCollection(
        count: Int, kind: BebopIndexEncoding.Kind? = nil
    ) throws -> BebopIndexTable? {
        guard let indexCursor else { return nil }
        let table = try indexCursor.table(count: count + 1, kind: kind)
        if kind == nil, table.kind != .offsets, table.kind != .records {
            throw BebopIndexError.malformedIndex
        }
        let start = table.word(0)
        let end = table.word(count)
        guard Int(start) == table.offset(encoded) + offset, end >= start else {
            throw BebopIndexError.malformedIndex
        }
        let length = Int(end - start)
        try ensureBytes(length)
        offset += length
        return table
    }

    @inlinable
    public var position: Int { offset }

    @inlinable
    public var remaining: Int { encoded.count - offset }

    public var limits: BebopDecodeLimits { decodeLimits }

    @inlinable
    public mutating func finish() throws {
        guard offset == encoded.count else { throw BebopDecodingError.trailingData }
    }

    /// Completes opening an indexed record.
    public mutating func finishIndexed() throws {
        try finish()
        indexCursor?.mapLookups?.finish()
        plainMapLookups?.finish()
    }

    @inlinable
    public func view(from start: Int) -> BebopView {
        encoded.slice(start..<offset)
    }

    @usableFromInline
    @inline(__always)
    func ensureBytes(_ count: Int) throws {
        guard _fastPath(count >= 0 && offset >= 0 && count <= encoded.count - offset) else {
            throw BebopDecodingError.unexpectedEndOfData
        }
    }

    @usableFromInline
    @inline(__always)
    mutating func readInteger<Value: FixedWidthInteger>(_: Value.Type) throws -> Value {
        let size = MemoryLayout<Value>.size
        try ensureBytes(size)
        let value = encoded.withUnsafeBytes {
            $0.loadUnaligned(fromByteOffset: offset, as: Value.self)
        }
        offset += size
        return Value(littleEndian: value)
    }

    @inlinable
    public mutating func readBool() throws -> Bool { try readByte() != 0 }

    @inlinable
    public mutating func readByte() throws -> UInt8 {
        try ensureBytes(1)
        let value = encoded[offset]
        offset += 1
        return value
    }
    @inlinable public mutating func readUInt8() throws -> UInt8 { try readByte() }
    @inlinable public mutating func readInt8() throws -> Int8 { try readInteger(Int8.self) }
    @inlinable public mutating func readUInt16() throws -> UInt16 { try readInteger(UInt16.self) }
    @inlinable public mutating func readInt16() throws -> Int16 { try readInteger(Int16.self) }
    @inlinable public mutating func readUInt32() throws -> UInt32 { try readInteger(UInt32.self) }
    @inlinable public mutating func readInt32() throws -> Int32 { try readInteger(Int32.self) }
    @inlinable public mutating func readUInt64() throws -> UInt64 { try readInteger(UInt64.self) }
    @inlinable public mutating func readInt64() throws -> Int64 { try readInteger(Int64.self) }
    @inlinable public mutating func readUInt128() throws -> UInt128 { try readInteger(UInt128.self) }
    @inlinable public mutating func readInt128() throws -> Int128 { try readInteger(Int128.self) }
    #if !os(macOS) || arch(arm64)
    @inlinable public mutating func readFloat16() throws -> Float16 {
        try Float16(bitPattern: readUInt16())
    }
    #endif
    @inlinable public mutating func readFloat32() throws -> Float {
        try Float(bitPattern: readUInt32())
    }
    @inlinable public mutating func readFloat64() throws -> Double {
        try Double(bitPattern: readUInt64())
    }
    @inlinable public mutating func readBFloat16() throws -> BFloat16 {
        try BFloat16(bitPattern: readUInt16())
    }
    @inlinable public mutating func readUUID() throws -> BebopUUID {
        let size = MemoryLayout<BebopUUID>.size
        try ensureBytes(size)
        let value = encoded.withUnsafeBytes {
            $0.loadUnaligned(fromByteOffset: offset, as: BebopUUID.self)
        }
        offset += size
        return value
    }
    @inlinable public mutating func readTimestamp() throws -> BebopTimestamp {
        BebopTimestamp(
            seconds: try readInt64(),
            nanoseconds: try readInt32(),
            offsetMs: try readInt32())
    }
    @inlinable public mutating func readDuration() throws -> Duration {
        let seconds = try readInt64()
        let nanoseconds = try readInt32()
        return Duration(
            secondsComponent: seconds,
            attosecondsComponent: Int64(nanoseconds) * 1_000_000_000)
    }

    public mutating func readStringView() throws -> BebopStringView {
        try ensureBytes(4)
        let lengthOffset = offset
        let start = lengthOffset + 4
        offset = start
        let end = try encoded.withUnsafeBytes { bytes in
            let wireLength = bytes.loadUnaligned(fromByteOffset: lengthOffset, as: UInt32.self)
            let length = Int(UInt32(littleEndian: wireLength))
            guard length < bytes.count - start else {
                throw BebopDecodingError.unexpectedEndOfData
            }
            let end = start + length
            guard bytes[end] == 0 else {
                throw BebopDecodingError.invalidStringTerminator
            }
            if validateStrings {
                let codeUnits = UnsafeBufferPointer(rebasing: bytes.bindMemory(to: UInt8.self)[start..<end])
                guard (try? UTF8Span(validating: codeUnits.span)) != nil else {
                    throw BebopDecodingError.invalidUTF8
                }
            }
            return end
        }
        offset = end + 1
        return BebopStringView(validated: encoded.slice(start..<end))
    }

    /// Advances over a fixed-width value.
    @inlinable
    public mutating func skipBytes(count: Int) throws {
        try ensureBytes(count)
        offset += count
    }

    /// Reads a map key while retaining its UTF-8 bytes.
    public mutating func readStringKey() throws -> BebopStringKey {
        BebopStringKey(try readStringView())
    }

    public mutating func readBytesView(count: Int) throws -> BebopView {
        let start = offset
        try skipBytes(count: count)
        return encoded.slice(start..<offset)
    }

    public mutating func readMessageView() throws -> BebopMessageView {
        try readMessageView(depth: depth)
    }

    /// Reads a nested message and advances only after the view is accepted.
    public mutating func readNestedMessageView<Value>(
        _ decode: (consuming BebopMessageView) throws -> Value
    ) throws -> Value {
        guard depth < decodeLimits.maxDepth else {
            throw BebopDecodingError.limitExceeded
        }
        let start = offset
        do {
            return try decode(readMessageView(depth: depth + 1))
        } catch {
            offset = start
            throw error
        }
    }

    private mutating func readMessageView(depth: UInt16) throws -> BebopMessageView {
        let start = offset
        let bodyLength = Int(try readUInt32())
        guard bodyLength > 0, bodyLength <= remaining else {
            throw BebopDecodingError.unexpectedEndOfData
        }
        offset += bodyLength
        return try BebopMessageView(
            encoded.slice(start..<offset),
            limits: decodeLimits,
            depth: depth,
            viewIndex: indexCursor,
            plainMapLookups: plainMapLookups
        )
    }

    public mutating func readLengthPrefixedValue<Value>(
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> (encoded: BebopView, value: Value) {
        let start = offset
        let bodyLength = Int(try readUInt32())
        guard bodyLength > 0, bodyLength <= remaining else {
            throw BebopDecodingError.unexpectedEndOfData
        }
        let bodyStart = offset
        offset += bodyLength
        let encodedValue = encoded.slice(start..<offset)
        var body = BebopViewReader(
            encoded.slice(bodyStart..<offset),
            limits: decodeLimits,
            depth: depth
        )
        body.indexCursor = indexCursor
        body.plainMapLookups = plainMapLookups
        body.validateStrings = validateStrings
        let value = try decode(&body)
        try body.finish()
        return (encodedValue, value)
    }

    /// Opens an array. A supplied validator checks and advances past one element.
    public mutating func readArrayView<Element: Sendable>(
        validating validate: (@Sendable (inout BebopViewReader) throws -> Void)? = nil,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        let start = offset
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        let count = Int(wireCount)
        return try readArrayElements(
            from: start, count: count, prefixSize: 4, validating: validate, decode)
    }

    private mutating func readArrayElements<Element: Sendable>(
        from start: Int, count: Int, prefixSize: Int,
        validating validate: (@Sendable (inout BebopViewReader) throws -> Void)?,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        let table = try indexCollection(count: count)
        if table == nil {
            if let validate {
                for _ in 0..<count {
                    try validate(&self)
                }
            } else {
                for _ in 0..<count {
                    let _: Element = try decode(&self)
                }
            }
        }
        var view = BebopArrayView(
            validated: encoded.slice(start..<offset),
            count: count,
            prefixSize: prefixSize,
            limits: decodeLimits,
            depth: depth,
            decode: decode,
            validate: validate,
            viewIndex: table,
            plainMapLookups: plainMapLookups
        )
        if let validate {
            try view.validateIndex(using: validate)
        } else {
            try view.validateIndex(using: decode)
        }
        return view
    }

    public mutating func readContiguousArrayView<Element: Sendable>(
        elementSize: Int,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        precondition(elementSize >= 0, "elementSize must be nonnegative")
        let start = offset
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        let count = Int(wireCount)
        let (byteCount, overflow) = count.multipliedReportingOverflow(by: elementSize)
        guard !overflow else { throw BebopDecodingError.invalidLength }
        try ensureBytes(byteCount)
        offset += byteCount
        return BebopArrayView(
            validated: encoded.slice(start..<offset),
            count: count,
            elementSize: elementSize,
            limits: decodeLimits,
            depth: depth,
            decode: decode
        )
    }

    /// Opens a fixed-length array. A supplied validator checks and advances past one element.
    public mutating func readFixedArrayView<Element: Sendable>(
        count: Int,
        validating validate: (@Sendable (inout BebopViewReader) throws -> Void)? = nil,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        guard count >= 0, UInt64(count) <= UInt64(decodeLimits.maxCollectionElements) else {
            throw BebopDecodingError.limitExceeded
        }
        return try readArrayElements(
            from: offset, count: count, prefixSize: 0, validating: validate, decode)
    }

    public mutating func readContiguousFixedArrayView<Element: Sendable>(
        count: Int,
        elementSize: Int,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        guard count >= 0, UInt64(count) <= UInt64(decodeLimits.maxCollectionElements) else {
            throw BebopDecodingError.limitExceeded
        }
        precondition(elementSize >= 0, "elementSize must be nonnegative")
        let start = offset
        let (byteCount, overflow) = count.multipliedReportingOverflow(by: elementSize)
        guard !overflow else { throw BebopDecodingError.invalidLength }
        try ensureBytes(byteCount)
        offset += byteCount
        return BebopArrayView(
            validated: encoded.slice(start..<offset),
            count: count,
            prefixSize: 0,
            elementSize: elementSize,
            limits: decodeLimits,
            depth: depth,
            decode: decode
        )
    }

    public mutating func readMapView<Key: Hashable & Sendable, Value: Sendable>(
        orderedBy: (@Sendable (Key, Key) -> Bool)? = nil,
        fences: BebopIndexFences<Key, Value>? = nil,
        leafValues: Bool = false,
        validatingValue validateValue: (@Sendable (inout BebopViewReader) throws -> Void)? = nil,
        key: @escaping @Sendable (inout BebopViewReader) throws -> Key,
        value: @escaping @Sendable (inout BebopViewReader) throws -> Value
    ) throws -> BebopMapView<Key, Value> {
        let start = offset
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        let count = Int(wireCount)
        let table: BebopIndexTable?
        if let fences, let indexCursor {
            table = try indexCursor.table(count: (count + 7) / 8, kind: .integerFences)
            let (size, overflow) = count.multipliedReportingOverflow(by: fences.stride)
            guard !overflow else { throw BebopIndexError.malformedIndex }
            try ensureBytes(size)
            offset += size
        } else {
            table = try indexCollection(count: count, kind: leafValues ? .offsets : .mapEntries)
        }
        var plainLookup: [Key: Int]?
        if table == nil {
            let payloadStart = encoded.bounds.lowerBound
            let position = payloadStart + start
            if let registry = plainMapLookups, registry.preparing, count != 0 {
                guard count <= remaining else { throw BebopDecodingError.unexpectedEndOfData }
                var keys = [Key: Int](minimumCapacity: count)
                for _ in 0..<count {
                    let entryKey = try key(&self)
                    if keys.updateValue(offset - start, forKey: entryKey) != nil {
                        throw BebopDecodingError.duplicateMapKey
                    }
                    if let validateValue {
                        try validateValue(&self)
                    } else {
                        let _: Value = try value(&self)
                    }
                }
                plainLookup = keys
                registry.store(keys, at: position, end: payloadStart + offset)
            } else if let cached = plainMapLookups?.table(at: position, of: Key.self),
                      let end = cached.end {
                plainLookup = cached.lookup
                offset = end - payloadStart
            } else {
                for _ in 0..<count {
                    let _: Key = try key(&self)
                    if let validateValue {
                        try validateValue(&self)
                    } else {
                        let _: Value = try value(&self)
                    }
                }
            }
        }
        var view = BebopMapView(
            validated: encoded.slice(start..<offset),
            count: count,
            limits: decodeLimits,
            depth: depth,
            key: key,
            value: value,
            skipValue: validateValue,
            viewIndex: table,
            orderedBy: orderedBy,
            fences: fences,
            plainMapLookups: plainMapLookups
        )
        view.lookup = plainLookup
        try view.validateIndex()
        return view
    }

    /// Runs a nested view decoder while enforcing the configured depth limit.
    public mutating func readNested<Value>(
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        guard depth < decodeLimits.maxDepth else {
            throw BebopDecodingError.limitExceeded
        }
        var nested = self
        nested.depth += 1
        let value = try decode(&nested)
        offset = nested.offset
        return value
    }
}

/// An immutable, lazily materialized view over an encoded array.
public struct BebopArrayView<Element: Sendable>: Sendable, Sequence {
    public let count: Int
    private let encoded: BebopView
    private let prefixSize: Int
    private let elementSize: Int?
    private let limits: BebopDecodeLimits
    private let depth: UInt16
    private let decode: @Sendable (inout BebopViewReader) throws -> Element
    private let validate: (@Sendable (inout BebopViewReader) throws -> Void)?
    private var offsets: [Int]?
    private var viewIndex: BebopIndexTable?
    private let plainMapLookups: BebopMapLookups?

    @usableFromInline
    init(
        validated encoded: BebopView,
        count: Int,
        prefixSize: Int = 4,
        elementSize: Int? = nil,
        limits: BebopDecodeLimits,
        depth: UInt16,
        decode: @escaping @Sendable (inout BebopViewReader) throws -> Element,
        validate: (@Sendable (inout BebopViewReader) throws -> Void)? = nil,
        viewIndex: BebopIndexTable? = nil, plainMapLookups: BebopMapLookups? = nil
    ) {
        self.encoded = encoded
        self.count = count
        self.prefixSize = prefixSize
        self.elementSize = elementSize
        self.limits = limits
        self.depth = depth
        self.decode = decode
        self.validate = validate
        self.offsets = nil
        self.viewIndex = viewIndex
        self.plainMapLookups = plainMapLookups
    }

    mutating func validateIndex<Value>(
        using validate: (inout BebopViewReader) throws -> Value
    ) throws {
        guard let viewIndex else { return }
        if viewIndex.cursor.validation == .checked {
            for row in 0..<count {
                let _: Value = try indexedElement(row, table: viewIndex, validate)
            }
            self.viewIndex = viewIndex.validated()
        } else if viewIndex.cursor.mapLookups?.preparing == true, viewIndex.kind == .records {
            for row in 0..<count where viewIndex.word(row, member: 1) != BebopIndexEncoding.none {
                let _: Value = try indexedElement(row, table: viewIndex, validate)
            }
        }
    }

    private func indexedElement<Value>(
        _ row: Int, table: BebopIndexTable, _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        let (bytes, child) = try table.entry(in: encoded, row: row)
        return try BebopViewReader.decodeIndexed(
            bytes, cursor: child, limits: limits, depth: depth,
            validateStrings: table.cursor.validation == .checked, decode
        )
    }

    public var isEmpty: Bool { count == 0 }

    /// Fills and retains offset storage. Reserve `count + 1` entries to avoid growth.
    public func index(into storage: inout [Int]) throws -> Self {
        if elementSize != nil || viewIndex != nil {
            return self
        }
        storage.removeAll(keepingCapacity: true)
        storage.reserveCapacity(count + 1)
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.offset = prefixSize
        reader.plainMapLookups = plainMapLookups
        reader.validateStrings = false
        for _ in 0..<count {
            storage.append(reader.position)
            if let validate {
                try validate(&reader)
            } else {
                let _: Element = try decode(&reader)
            }
        }
        storage.append(reader.position)
        try reader.finish()
        var view = self
        view.offsets = storage
        return view
    }

    public var first: Element? {
        var iterator = makeIterator()
        return iterator.next()
    }

    public func makeIterator() -> Iterator {
        var reader = BebopViewReader(encoded.slice(prefixSize..<encoded.count), limits: limits, depth: depth)
        reader.plainMapLookups = plainMapLookups
        reader.validateStrings = elementSize != nil
        return Iterator(
            reader: reader,
            remaining: count,
            decode: decode,
            indexed: viewIndex == nil ? nil : self)
    }

    public struct Iterator: IteratorProtocol {
        private var reader: BebopViewReader
        private var remaining: Int
        private let decode: @Sendable (inout BebopViewReader) throws -> Element
        private let indexed: BebopArrayView?

        fileprivate init(
            reader: BebopViewReader,
            remaining: Int,
            decode: @escaping @Sendable (inout BebopViewReader) throws -> Element,
            indexed: BebopArrayView?
        ) {
            self.reader = reader
            self.remaining = remaining
            self.decode = decode
            self.indexed = indexed
        }

        public mutating func next() -> Element? {
            guard remaining > 0 else { return nil }
            remaining -= 1
            if let indexed {
                return indexed[indexed.count - remaining - 1]
            }
            do {
                return try decode(&reader)
            } catch {
                preconditionFailure("validated Bebop array invariant failed: \(error)")
            }
        }
    }
}

extension BebopArrayView: Collection {
    public typealias Index = Int

    public var startIndex: Int { 0 }
    public var endIndex: Int { count }

    public func index(after index: Int) -> Int { index + 1 }

    /// Variable-length access is linear unless offset storage has been indexed.
    public subscript(position: Int) -> Element {
        precondition(position >= 0 && position < count, "BebopArrayView index out of bounds")
        do {
            if let elementSize {
                let start = prefixSize + position * elementSize
                let bytes = encoded.slice(start..<(start + elementSize))
                var reader = BebopViewReader(bytes, limits: limits, depth: depth)
                return try decode(&reader)
            }
            if let viewIndex {
                return try indexedElement(position, table: viewIndex, decode)
            }

            var reader: BebopViewReader
            if let offsets {
                let range = offsets[position]..<offsets[position + 1]
                reader = BebopViewReader(encoded.slice(range), limits: limits, depth: depth)
            } else {
                reader = BebopViewReader(encoded, limits: limits, depth: depth)
                reader.offset = prefixSize
            }
            reader.plainMapLookups = plainMapLookups
            reader.validateStrings = false
            if offsets == nil {
                if let validate {
                    for _ in 0..<position {
                        try validate(&reader)
                    }
                } else {
                    for _ in 0..<position {
                        let _: Element = try decode(&reader)
                    }
                }
            }
            return try decode(&reader)
        } catch {
            preconditionFailure("validated Bebop array invariant failed: \(error)")
        }
    }
}

extension BebopArrayView: BidirectionalCollection where Element: BebopScalar {
    public func index(before index: Int) -> Int { index - 1 }
}

extension BebopArrayView: RandomAccessCollection where Element: BebopScalar {}

public extension BebopArrayView where Element == UInt8 {
    var bytes: BebopView { encoded.slice(prefixSize..<encoded.count) }
}

/// A Bebop map key with equality and ordering based on its UTF-8 bytes.
public struct BebopStringKey: Sendable, Hashable, Comparable, Codable,
    ExpressibleByStringLiteral, CustomStringConvertible
{
    @usableFromInline
    enum Storage: Sendable {
        case encoded(BebopStringView)
        case string(String)
    }

    @usableFromInline
    let storage: Storage

    public init(_ string: String) {
        storage = .string(string)
    }

    public init(stringLiteral value: String) {
        self.init(value)
    }

    init(_ view: BebopStringView) {
        storage = .encoded(view)
    }

    /// The string's original spelling as a Swift string.
    @inlinable
    public var string: String {
        switch storage {
        case .encoded(let view): view.string
        case .string(let value): value
        }
    }

    /// The number of UTF-8 bytes in this key.
    @inlinable
    public var utf8Count: Int {
        switch storage {
        case .encoded(let view): view.rawBytes.count
        case .string(let value): value.utf8.count
        }
    }

    public var description: String { string }

    @inlinable
    @inline(__always)
    func withUTF8<Result>(_ body: (UnsafeRawBufferPointer) -> Result) -> Result {
        switch storage {
        case .encoded(let view):
            return view.rawBytes.withUnsafeBytes(body)
        case .string(var string):
            return string.withUTF8 { body(UnsafeRawBufferPointer($0)) }
        }
    }

    @inlinable
    public static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.withUTF8 { left in rhs.matchesUTF8(left) }
    }

    @inlinable
    @inline(__always)
    func matchesUTF8(_ bytes: UnsafeRawBufferPointer) -> Bool {
        withUTF8 { $0.count == bytes.count && BebopIndexEncoding.utf8Order($0, bytes) == 0 }
    }

    @inlinable
    public static func < (lhs: Self, rhs: Self) -> Bool {
        if case .string(let left) = lhs.storage, case .string(let right) = rhs.storage {
            return BebopIndexEncoding._utf8Less(left, right)
        }
        return lhs.withUTF8 { left in rhs.withUTF8 { BebopIndexEncoding.utf8Order(left, $0) < 0 } }
    }

    @inlinable
    public func hash(into hasher: inout Hasher) {
        withUTF8 { hasher.combine(bytes: $0) }
    }

    public init(from decoder: any Decoder) throws {
        self.init(try decoder.singleValueContainer().decode(String.self))
    }

    public func encode(to encoder: any Encoder) throws {
        var container = encoder.singleValueContainer()
        try container.encode(string)
    }
}

private struct PreparedMap<Key: Hashable & Sendable>: Sendable {
    let lookup: [Key: Int]
    let end: Int?
}

@usableFromInline
final class BebopMapLookups: Sendable {
    private final class Published: Sendable {
        let tables: [Int: any Sendable]

        init(_ tables: [Int: any Sendable]) {
            self.tables = tables
        }
    }

    private let building = Mutex<[Int: any Sendable]?>([:])
    private let published = AtomicLazyReference<Published>()

    var preparing: Bool { published.load() == nil }

    fileprivate func table<Key>(at offset: Int, of type: Key.Type) -> PreparedMap<Key>? {
        published.load()?.tables[offset] as? PreparedMap<Key>
    }

    fileprivate func store<Key: Hashable & Sendable>(_ lookup: [Key: Int], at offset: Int, end: Int? = nil) {
        building.withLock { tables in
            precondition(tables != nil)
            tables?[offset] = PreparedMap(lookup: lookup, end: end)
        }
    }

    func finish() {
        building.withLock { tables in
            if let snapshot = tables {
                _ = published.storeIfNil(Published(snapshot))
                tables = nil
            }
        }
    }
}

/// An immutable, lazily materialized view over wire-order map entries.
///
/// A view opened with `.hash` builds a lookup table and checks for duplicate keys.
public struct BebopMapView<Key: Hashable & Sendable, Value: Sendable>: Sendable, Sequence {
    public typealias Element = (key: Key, value: Value)

    public let count: Int
    @usableFromInline
    let encoded: BebopView
    private let limits: BebopDecodeLimits
    private let depth: UInt16
    private let readKey: @Sendable (inout BebopViewReader) throws -> Key
    private let readValue: @Sendable (inout BebopViewReader) throws -> Value
    private let skipValue: (@Sendable (inout BebopViewReader) throws -> Void)?
    private let plainMapLookups: BebopMapLookups?
    @usableFromInline
    var lookup: [Key: Int]?
    @usableFromInline
    var viewIndex: BebopIndexTable?
    private let orderedBy: (@Sendable (Key, Key) -> Bool)?
    @usableFromInline
    let fences: BebopIndexFences<Key, Value>?

    @usableFromInline
    init(
        validated encoded: BebopView,
        count: Int,
        limits: BebopDecodeLimits,
        depth: UInt16,
        key: @escaping @Sendable (inout BebopViewReader) throws -> Key,
        value: @escaping @Sendable (inout BebopViewReader) throws -> Value,
        skipValue: (@Sendable (inout BebopViewReader) throws -> Void)? = nil,
        viewIndex: BebopIndexTable? = nil,
        orderedBy: (@Sendable (Key, Key) -> Bool)? = nil,
        fences: BebopIndexFences<Key, Value>? = nil,
        plainMapLookups: BebopMapLookups? = nil
    ) {
        self.encoded = encoded
        self.count = count
        self.limits = limits
        self.depth = depth
        self.readKey = key
        self.readValue = value
        self.skipValue = skipValue
        self.lookup = nil
        self.viewIndex = viewIndex
        self.plainMapLookups = plainMapLookups
        self.orderedBy = orderedBy
        self.fences = fences
    }

    @_specialize(kind: partial, where Key == BebopStringKey)
    mutating func validateIndex() throws {
        guard let viewIndex else { return }
        let registry = viewIndex.cursor.mapLookups
        let checked = viewIndex.cursor.validation == .checked
        let preparing = registry?.preparing == true
        if !checked && !preparing {
            lookup = registry?.table(at: viewIndex.offset(encoded), of: Key.self)?.lookup
            return
        }
        if !preparing, let fences, fences.scalar != nil {
            let start = Int(viewIndex.cursor.block) + 9
            try viewIndex.cursor.bytes.withUnsafeBytes { metadata in
                try encoded.withUnsafeBytes { payload in
                    var previous: UInt32 = 0
                    for row in 0..<count {
                        let value = payload.loadUnaligned(fromByteOffset: 4 + row * fences.stride, as: UInt32.self)
                        let order = UInt32(littleEndian: value) ^ fences.sign
                        if row != 0, order <= previous { throw BebopIndexError.malformedIndex }
                        if row % 8 == 0 {
                            let fence = metadata.loadUnaligned(fromByteOffset: start + row / 8 * 4, as: UInt32.self)
                            guard UInt32(littleEndian: fence) == order else {
                                throw BebopIndexError.malformedIndex
                            }
                        }
                        previous = order
                    }
                }
            }
            self.viewIndex = viewIndex.validated()
            return
        }
        guard let orderedBy else { throw BebopIndexError.malformedIndex }
        var keys: [Key: Int] = [:]
        if preparing {
            keys.reserveCapacity(count)
        }
        var previous: Key?
        for row in 0..<count {
            let key: Key
            if let fences {
                key = try indexedKey(row, table: viewIndex)
                if checked && fences.scalar == nil {
                    let _: Value = try indexedValue(row, table: viewIndex)
                }
            } else {
                var reader = try indexedEntry(row, table: viewIndex)
                key = try readKey(&reader)
                if viewIndex.kind == .mapEntries {
                    let start = viewIndex.word(row, member: 1)
                    guard Int(start) == viewIndex.offset(reader.encoded) + reader.position else {
                        throw BebopIndexError.malformedIndex
                    }
                    reader.indexCursor = try viewIndex.child(row)
                }
                if checked || reader.indexCursor != nil {
                    if let skipValue {
                        try skipValue(&reader)
                    } else {
                        let _: Value = try readValue(&reader)
                    }
                    try reader.finish()
                }
            }
            if checked {
                if let previous, !orderedBy(previous, key) {
                    throw BebopIndexError.malformedIndex
                }
                if let fences, row % 8 == 0,
                   viewIndex.word(row / 8) != (fences.rawKey(key) ^ fences.sign) {
                    throw BebopIndexError.malformedIndex
                }
                previous = key
            }
            if preparing {
                keys[key] = row
            }
        }
        if !keys.isEmpty {
            lookup = keys
            registry?.store(keys, at: viewIndex.offset(encoded))
        }
        if checked {
            self.viewIndex = viewIndex.validated()
        }
    }

    private func indexedKey(_ row: Int, table: BebopIndexTable) throws -> Key {
        let bytes: BebopView
        if let fences {
            let start = 4 + row * fences.stride
            bytes = encoded.slice(start..<(start + 4))
        } else if table.kind == .offsets {
            var reader = try indexedEntry(row, table: table)
            return try readKey(&reader)
        } else {
            bytes = try table.range(in: encoded, from: table.word(row), to: table.word(row, member: 1))
        }
        return try BebopViewReader.decodeIndexed(
            bytes, cursor: nil, limits: limits, depth: depth,
            validateStrings: table.cursor.validation == .checked, readKey
        )
    }

    @usableFromInline
    func indexedValue(_ row: Int, table: BebopIndexTable) throws -> Value {
        if let fences {
            let start = 4 + row * fences.stride
            if let scalar = fences.scalar {
                return encoded.withUnsafeBytes { scalar($0, start + 4) }
            }
            return try BebopViewReader.decodeIndexed(
                encoded.slice((start + 4)..<(start + fences.stride)),
                cursor: nil, limits: limits, depth: depth, readValue
            )
        }
        if table.kind == .offsets {
            var reader = try indexedEntry(row, table: table)
            let _: Key = try readKey(&reader)
            let value = try readValue(&reader)
            try reader.finish()
            return value
        }
        let (bytes, child) = try table.entry(in: encoded, row: row, fromMember: 1)
        return try BebopViewReader.decodeIndexed(
            bytes, cursor: child, limits: limits, depth: depth,
            validateStrings: table.cursor.validation == .checked, readValue
        )
    }

    private func indexedEntry(_ row: Int, table: BebopIndexTable) throws -> BebopViewReader {
        let bytes = try table.range(in: encoded, row: row)
        var reader = BebopViewReader(bytes, limits: limits, depth: depth)
        reader.validateStrings = table.cursor.validation == .checked
        return reader
    }

    private func findIndexed(_ key: Key, table: BebopIndexTable) -> Value? {
        guard let orderedBy else { return first { $0.key == key }?.value }
        do {
            var low = 0
            var high = count
            while low < high {
                let middle = low + (high - low) / 2
                let candidate = try indexedKey(middle, table: table)
                if orderedBy(candidate, key) {
                    low = middle + 1
                } else if orderedBy(key, candidate) {
                    high = middle
                } else {
                    return try indexedValue(middle, table: table)
                }
            }
            return nil
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    @inlinable
    func findFenced(
        _ key: Key, table: borrowing BebopIndexTable, fences: borrowing BebopIndexFences<Key, Value>
    ) -> Value? {
        guard count != 0 else { return nil }
        let target = fences.rawKey(key) ^ fences.sign
        let group = table.cursor.bytes.withUnsafeBytes { bytes in
            let start = Int(table.cursor.block) + 9
            var index = 0
            var groups = (count + 7) / 8
            while groups > 1 {
                let half = groups / 2
                let raw = bytes.loadUnaligned(fromByteOffset: start + (index + half) * 4, as: UInt32.self)
                if UInt32(littleEndian: raw) <= target { index += half }
                groups -= half
            }
            return index
        }
        let match: Int? = encoded.withUnsafeBytes { bytes in
            func load(_ row: Int) -> UInt32 {
                let value = bytes.loadUnaligned(fromByteOffset: 4 + row * fences.stride, as: UInt32.self)
                return UInt32(littleEndian: value) ^ fences.sign
            }
            var row = group * 8
            let end = Swift.min(row + 8, count)
            var step = 4
            while step != 0 {
                if row + step < end, load(row + step) <= target {
                    row += step
                }
                step >>= 1
            }
            return load(row) == target ? row : nil
        }
        guard let match else { return nil }
        if let scalar = fences.scalar {
            return encoded.withUnsafeBytes { scalar($0, 8 + match * fences.stride) }
        }
        do {
            return try indexedValue(match, table: table)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    public var isEmpty: Bool { count == 0 }

    @usableFromInline
    func value(at row: Int?, in table: BebopIndexTable) -> Value? {
        guard let row else { return nil }
        do {
            return try indexedValue(row, table: table)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    @usableFromInline
    func plainValue(at offset: Int?) -> Value? {
        guard let offset else { return nil }
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.offset = offset
        reader.plainMapLookups = plainMapLookups
        reader.validateStrings = false
        do {
            return try readValue(&reader)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    private func scanPlain(matching matches: (Key) -> Bool) -> Value? {
        guard let skipValue else {
            return first { matches($0.key) }?.value
        }
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.offset = 4
        reader.validateStrings = false
        do {
            for _ in 0..<count {
                let key = try readKey(&reader)
                if matches(key) {
                    return try readValue(&reader)
                }
                try skipValue(&reader)
            }
            return nil
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    public var first: Element? {
        var iterator = makeIterator()
        return iterator.next()
    }

    public func makeIterator() -> Iterator {
        var reader = BebopViewReader(encoded.slice(4..<encoded.count), limits: limits, depth: depth)
        reader.plainMapLookups = plainMapLookups
        reader.validateStrings = false
        return Iterator(
            reader: reader,
            remaining: count,
            readKey: readKey,
            readValue: readValue,
            indexed: viewIndex == nil ? nil : self)
    }

    public struct Iterator: IteratorProtocol {
        private var reader: BebopViewReader
        private var remaining: Int
        private let readKey: @Sendable (inout BebopViewReader) throws -> Key
        private let readValue: @Sendable (inout BebopViewReader) throws -> Value
        private let indexed: BebopMapView?

        fileprivate init(
            reader: BebopViewReader,
            remaining: Int,
            readKey: @escaping @Sendable (inout BebopViewReader) throws -> Key,
            readValue: @escaping @Sendable (inout BebopViewReader) throws -> Value,
            indexed: BebopMapView?
        ) {
            self.reader = reader
            self.remaining = remaining
            self.readKey = readKey
            self.readValue = readValue
            self.indexed = indexed
        }

        public mutating func next() -> Element? {
            guard remaining > 0 else { return nil }
            remaining -= 1
            do {
                if let indexed, let table = indexed.viewIndex {
                    let row = indexed.count - remaining - 1
                    return try (indexed.indexedKey(row, table: table), indexed.indexedValue(row, table: table))
                }
                return try (readKey(&reader), readValue(&reader))
            } catch {
                preconditionFailure("validated Bebop map invariant failed: \(error)")
            }
        }
    }
}

public extension BebopMapView where Key: Equatable {
    /// Finds a key in linear time, or expected constant time after indexing.
    @inlinable
    subscript(key: Key) -> Value? {
        if let fences {
            if let positions = lookup {
                guard let position = positions[key] else { return nil }
                if let scalar = fences.scalar {
                    var offset = position
                    if viewIndex != nil { offset = 8 + position * fences.stride }
                    return encoded.withUnsafeBytes { scalar($0, offset) }
                }
                if let viewIndex {
                    return value(at: position, in: viewIndex)
                }
                return plainValue(at: position)
            }
            if let viewIndex {
                return findFenced(key, table: viewIndex, fences: fences)
            }
        }
        return findUnfenced(key)
    }

    @usableFromInline
    internal func findUnfenced(_ key: Key) -> Value? {
        if let viewIndex {
            if let lookup {
                return value(at: lookup[key], in: viewIndex)
            }
            return findIndexed(key, table: viewIndex)
        }
        if let lookup {
            return plainValue(at: lookup[key])
        }
        return scanPlain { $0 == key }
    }
}

public extension BebopMapView where Key == BebopStringKey {
    /// Looks up the exact UTF-8 spelling of the key.
    subscript(key: String) -> Value? {
        if lookup != nil {
            return findUnfenced(BebopStringKey(key))
        }
        var key = key
        return key.withUTF8 { utf8 in
            let bytes = UnsafeRawBufferPointer(utf8)
            if let viewIndex {
                return findString(bytes, table: viewIndex)
            }
            return scanPlain { $0.matchesUTF8(bytes) }
        }
    }

    private func findString(_ key: UnsafeRawBufferPointer, table: BebopIndexTable) -> Value? {
        var prefix: UInt64?
        if key.count >= MemoryLayout<UInt64>.size {
            prefix = UInt64(bigEndian: key.loadUnaligned(as: UInt64.self))
        }
        let match: Int? = table.cursor.bytes.withUnsafeBytes { index in
            encoded.withUnsafeBytes { payload in
                let width = table.kind.width
                let base = table.offset(encoded)
                let block = Int(table.cursor.block) + 9
                var low = 0
                var high = count
                while low < high {
                    let row = low + (high - low) / 2
                    let offset = index.loadUnaligned(fromByteOffset: block + row * width, as: UInt32.self)
                    let start = Int(UInt32(littleEndian: offset)) - base
                    guard start >= 4, start <= payload.count - 5 else { return nil }
                    let rawLength = payload.loadUnaligned(fromByteOffset: start, as: UInt32.self)
                    let length = Int(UInt32(littleEndian: rawLength))
                    guard length <= payload.count - start - 5 else { return nil }
                    let common = Swift.min(length, key.count)
                    var byte = 0
                    var order = 0
                    if let prefix, common >= MemoryLayout<UInt64>.size {
                        let first = UInt64(bigEndian: payload.loadUnaligned(fromByteOffset: start + 4, as: UInt64.self))
                        if first < prefix {
                            order = -1
                        } else if first > prefix {
                            order = 1
                        }
                        byte = MemoryLayout<UInt64>.size
                    }
                    while order == 0, byte < common {
                        order = Int(payload[start + 4 + byte]) - Int(key[byte])
                        byte += 1
                    }
                    if order == 0 { order = length - key.count }
                    if order == 0 { return row }
                    if order < 0 { low = row + 1 } else { high = row }
                }
                return nil
            }
        }
        guard let match else { return nil }
        do {
            return try indexedValue(match, table: table)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }
}
