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

/// Field storage for a validated or trusted struct backed by a view index.
public struct BebopIndexedStructView: Sendable {
    public let encoded: BebopView
    fileprivate let table: BebopIndexTable
    fileprivate let depth: UInt16
    fileprivate let fieldCount: Int

    public func _field<Value>(_ row: Int, _ decode: (inout BebopViewReader) throws -> Value) -> Value {
        precondition(row >= 0 && row < fieldCount, "Bebop struct field is out of bounds")
        do {
            let (bytes, child) = try table.entry(in: encoded, row: row)
            return try BebopViewReader.decodeIndexed(
                bytes, cursor: child, limits: .unlimited, depth: depth,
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
    enum Context: Sendable {
        case none
        case plain(BebopMapLookups)
        case indexed(BebopIndexCursor)
        case checked(BebopIndexCursor, _BebopIndexChecker)
    }

    public let encoded: BebopView

    @usableFromInline
    var offset: Int
    @usableFromInline let decodeLimits: BebopDecodeLimits
    @usableFromInline var depth: UInt16
    var context: Context = .none
    var validateStrings = true

    var indexCursor: BebopIndexCursor? {
        switch context {
        case .indexed(let cursor), .checked(let cursor, _): cursor
        case .none, .plain: nil
        }
    }

    var indexChecker: _BebopIndexChecker? {
        switch context {
        case .checked(_, let checker): checker
        case .none, .plain, .indexed: nil
        }
    }

    var plainMapLookups: BebopMapLookups? {
        switch context {
        case .plain(let lookups): lookups
        case .none, .indexed, .checked: nil
        }
    }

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
        limits: BebopDecodeLimits = .default,
        expectsRoot: Bool = true
    ) throws {
        self.init(encoded, limits: limits, depth: 0)
        var lookups: BebopMapLookups?
        if mapLookup == .hash { lookups = BebopMapLookups() }
        if let index {
            if let opened = try BebopIndexCursor.open(
                index, payload: encoded, id: schemaID, mapLookups: lookups, expectsRoot: expectsRoot
            ) {
                context = opened.checker.map { .checked(opened.cursor, $0) } ?? .indexed(opened.cursor)
            }
            validateStrings = index.validation == .checked
        } else if let lookups {
            context = .plain(lookups)
        }
    }

    public func _expectNoIndex() throws {
        guard indexCursor == nil else {
            throw BebopIndexError.malformedIndex
        }
    }

    public func _recordIndex(fields: Int) throws -> BebopIndexTable? {
        try indexCursor?.table(count: fields + 1, kind: .records, checker: indexChecker)
    }

    /// Borrows an already trusted record and advances to its end.
    public mutating func _borrowIndexedStruct(
        _ table: BebopIndexTable, fields: Int
    ) throws -> BebopIndexedStructView? {
        guard table.cursor.validation == .trusted,
              table.cursor.mapLookups?.preparing != true else {
            return nil
        }
        let start = table.word(0)
        guard UInt64(table.offset(encoded) + offset) == UInt64(start) else {
            throw BebopIndexError.malformedIndex
        }
        let bytes = try table.range(in: encoded, from: start, to: table.word(fields))
        offset += bytes.count
        return BebopIndexedStructView(
            encoded: bytes, table: table, depth: depth, fieldCount: fields)
    }

    /// Creates a validated indexed struct view covering bytes from `start` to `position`.
    public func _makeIndexedStructView(
        from start: Int, table: BebopIndexTable, fields: Int
    ) -> BebopIndexedStructView {
        BebopIndexedStructView(
            encoded: view(from: start),
            table: table.validated(),
            depth: depth,
            fieldCount: fields
        )
    }

    /// Checks the extent of an indexed scalar and advances past it.
    public mutating func _skipIndexedScalar(_ row: Int, size: Int, offsets: BebopIndexTable) throws {
        let (start, end, child) = offsets.recordBounds(row)
        let expected = offsets.offset(encoded) + offset
        guard UInt64(start) == UInt64(expected),
              end >= start,
              UInt64(end - start) == UInt64(size),
              child == BebopIndexEncoding.none
        else {
            throw BebopIndexError.malformedIndex
        }
        try ensureBytes(size)
        offset += size
    }

    /// Checks the extent of an indexed scalar and decodes it in place.
    public mutating func _readIndexedScalar<Value>(
        _ row: Int, size: Int, offsets: BebopIndexTable,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        let (start, end, child) = offsets.recordBounds(row)
        let expected = offsets.offset(encoded) + offset
        guard UInt64(start) == UInt64(expected),
              end >= start,
              UInt64(end - start) == UInt64(size),
              child == BebopIndexEncoding.none
        else {
            throw BebopIndexError.malformedIndex
        }
        return try decode(&self)
    }

    /// Validates an indexed struct field in place without materializing its value.
    public mutating func _validateIndexedField<Value>(
        _ row: Int, offsets: BebopIndexTable, hasChildIndex: Bool,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws {
        let (bytes, child) = try offsets.entry(in: encoded, row: row)
        guard bytes.bounds.lowerBound == encoded.bounds.lowerBound + offset else {
            throw BebopIndexError.malformedIndex
        }
        let checked = offsets.cursor.validation == .checked
        if checked {
            guard hasChildIndex ? (child != nil) : (child == nil) else {
                throw BebopIndexError.malformedIndex
            }
        }
        offset += bytes.count
        if !checked && !hasChildIndex {
            // `.trusted` + `.hash`: leaf fields cannot contain maps.
            return
        }
        let effectiveLimits = checked ? decodeLimits : .unlimited
        let _: Value = try Self.decodeIndexed(
            bytes, cursor: child, checker: indexChecker, limits: effectiveLimits, depth: depth,
            validateStrings: checked, decode
        )
    }

    public mutating func _readIndexedField<Value>(
        _ row: Int, offsets: BebopIndexTable?, hasChildIndex: Bool = false,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        guard let table = offsets else { return try decode(&self) }
        let (bytes, child) = try table.entry(in: encoded, row: row)
        guard bytes.bounds.lowerBound == encoded.bounds.lowerBound + offset else {
            throw BebopIndexError.malformedIndex
        }
        let checked = table.cursor.validation == .checked
        guard hasChildIndex ? (child != nil) : (child == nil) else {
            throw BebopIndexError.malformedIndex
        }
        offset += bytes.count
        return try Self.decodeIndexed(
            bytes, cursor: child, checker: indexChecker, limits: checked ? decodeLimits : .unlimited,
            depth: depth, validateStrings: checked, decode
        )
    }

    /// Reads and validates an unknown union branch against the union's `Records(2)` block.
    public mutating func _readIndexedUnknownBranch(offsets: BebopIndexTable?) throws -> BebopView {
        guard let table = offsets else {
            return try readBytesView(count: remaining)
        }
        let (bytes, child) = try table.entry(in: encoded, row: 0)
        guard bytes.bounds.lowerBound == encoded.bounds.lowerBound + offset,
              child == nil,
              bytes.count == remaining
        else {
            throw BebopIndexError.malformedIndex
        }
        offset += bytes.count
        return bytes
    }

    /// Validates the sentinel end row of a struct or union `Records` block.
    public func _finishIndexedRecord(_ table: BebopIndexTable, fields: Int) throws {
        let row = table.recordRow(fields)
        let expectedEnd = table.offset(encoded) + offset
        guard UInt64(row.offset) == UInt64(expectedEnd),
              row.childDelta == BebopIndexEncoding.none
        else {
            throw BebopIndexError.malformedIndex
        }
    }

    @usableFromInline
    static func decodeIndexed<Value>(
        _ bytes: BebopView, cursor: BebopIndexCursor?, checker: _BebopIndexChecker? = nil,
        limits: BebopDecodeLimits, depth: UInt16,
        validateStrings: Bool = true,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        var reader = BebopViewReader(bytes, limits: limits, depth: depth)
        if let cursor {
            reader.context = checker.map { .checked(cursor, $0) } ?? .indexed(cursor)
        }
        reader.validateStrings = validateStrings
        let value = try decode(&reader)
        try reader.finish()
        return value
    }

    private mutating func indexCollection(
        count: Int, kind: BebopIndexEncoding.Kind
    ) throws -> BebopIndexTable? {
        guard let indexCursor else { return nil }
        let table = try indexCursor.table(count: count + 1, kind: kind, checker: indexChecker)
        let start = table.word(0)
        let end = table.word(count)
        guard UInt64(start) == UInt64(table.offset(encoded) + offset),
              end >= start,
              let length = Int(exactly: end - start)
        else {
            throw BebopIndexError.malformedIndex
        }
        if table.cursor.validation == .checked {
            switch kind {
            case .records:
                guard table.word(count, member: 1) == BebopIndexEncoding.none else {
                    throw BebopIndexError.malformedIndex
                }
            case .mapEntries:
                guard table.word(count, member: 1) == BebopIndexEncoding.none,
                      table.word(count, member: 2) == BebopIndexEncoding.none
                else {
                    throw BebopIndexError.malformedIndex
                }
            case .offsets, .integerFences:
                break
            }
        }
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

    /// Completes opening an indexed record or hash-indexed view.
    public mutating func finishIndexed() throws {
        try finish()
        switch context {
        case .none:
            break
        case .plain(let lookups):
            lookups.finish()
        case .indexed(let cursor):
            cursor.mapLookups?.finish()
        case .checked(let cursor, let checker):
            try checker.finish()
            cursor.mapLookups?.finish()
        }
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
            let wireLength = UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: lengthOffset, as: UInt32.self))
            guard let length = Int(exactly: wireLength), length < bytes.count - start else {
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

    /// Reads a message view while propagating any active `.checked` index checker.
    public mutating func _readMessageView<Value>(
        nested: Bool,
        _ decode: (consuming BebopMessageView, _BebopIndexChecker?) throws -> Value
    ) throws -> Value {
        if !nested {
            return try decode(readMessageView(depth: depth), indexChecker)
        }
        guard depth < decodeLimits.maxDepth else {
            throw BebopDecodingError.limitExceeded
        }
        let start = offset
        do {
            return try decode(readMessageView(depth: depth + 1), indexChecker)
        } catch {
            offset = start
            throw error
        }
    }

    private mutating func readMessageView(depth: UInt16) throws -> BebopMessageView {
        let start = offset
        let rawBodyLength = try readUInt32()
        guard rawBodyLength > 0,
              let bodyLength = Int(exactly: rawBodyLength),
              bodyLength <= remaining
        else {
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
        let rawBodyLength = try readUInt32()
        guard rawBodyLength > 0,
              let bodyLength = Int(exactly: rawBodyLength),
              bodyLength <= remaining
        else {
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
        body.context = context
        body.validateStrings = validateStrings
        let value = try decode(&body)
        try body.finish()
        return (encodedValue, value)
    }

    /// Opens an array. A supplied validator checks and advances past one element.
    public mutating func readArrayView<Element: Sendable>(
        leafElements: Bool = true,
        validating validate: (@Sendable (inout BebopViewReader) throws -> Void)? = nil,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        let start = offset
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        guard let count = Int(exactly: wireCount) else {
            throw BebopDecodingError.invalidLength
        }
        return try readArrayElements(
            from: start, count: count, prefixSize: 4, leafElements: leafElements,
            validating: validate, decode
        )
    }

    private mutating func readArrayElements<Element: Sendable>(
        from start: Int, count: Int, prefixSize: Int, leafElements: Bool,
        validating validate: (@Sendable (inout BebopViewReader) throws -> Void)?,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        let expectedKind: BebopIndexEncoding.Kind = leafElements ? .offsets : .records
        let table = try indexCollection(count: count, kind: expectedKind)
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
            try view.validateIndex(checker: indexChecker, using: validate)
        } else {
            try view.validateIndex(checker: indexChecker, using: decode)
        }
        return view
    }

    public mutating func readContiguousArrayView<Element: Sendable>(
        elementSize: Int,
        nestedDepth: Int = 0,
        maxElementCount: UInt32 = 0,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        precondition(elementSize >= 0, "elementSize must be nonnegative")
        guard indexCursor == nil else {
            throw BebopIndexError.malformedIndex
        }
        let start = offset
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        guard let count = Int(exactly: wireCount) else {
            throw BebopDecodingError.invalidLength
        }
        if count > 0 {
            guard nestedDepth >= 0,
                  UInt64(depth) + UInt64(nestedDepth) <= UInt64(decodeLimits.maxDepth),
                  maxElementCount <= decodeLimits.maxCollectionElements
            else {
                throw BebopDecodingError.limitExceeded
            }
        }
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
        leafElements: Bool = true,
        validating validate: (@Sendable (inout BebopViewReader) throws -> Void)? = nil,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        guard count >= 0, UInt64(count) <= UInt64(decodeLimits.maxCollectionElements) else {
            throw BebopDecodingError.limitExceeded
        }
        return try readArrayElements(
            from: offset, count: count, prefixSize: 0, leafElements: leafElements,
            validating: validate, decode
        )
    }

    public mutating func readContiguousFixedArrayView<Element: Sendable>(
        count: Int,
        elementSize: Int,
        nestedDepth: Int = 0,
        maxElementCount: UInt32 = 0,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        guard indexCursor == nil else {
            throw BebopIndexError.malformedIndex
        }
        guard count >= 0, UInt64(count) <= UInt64(decodeLimits.maxCollectionElements) else {
            throw BebopDecodingError.limitExceeded
        }
        if count > 0 {
            guard nestedDepth >= 0,
                  UInt64(depth) + UInt64(nestedDepth) <= UInt64(decodeLimits.maxDepth),
                  maxElementCount <= decodeLimits.maxCollectionElements
            else {
                throw BebopDecodingError.limitExceeded
            }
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
        fromRawKey: ((UInt32) -> Key)? = nil,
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
        guard let count = Int(exactly: wireCount) else {
            throw BebopDecodingError.invalidLength
        }
        let table: BebopIndexTable?
        if let fences, let indexCursor {
            guard let fenceCount = Int(exactly: (UInt64(count) + 7) / 8) else {
                throw BebopIndexError.malformedIndex
            }
            table = try indexCursor.table(count: fenceCount, kind: .integerFences, checker: indexChecker)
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
        try view.validateIndex(fromRawKey: fromRawKey, checker: indexChecker)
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
        checker: _BebopIndexChecker?,
        using validate: (inout BebopViewReader) throws -> Value
    ) throws {
        guard let viewIndex else { return }
        if viewIndex.cursor.validation == .checked {
            let needsChild = viewIndex.kind == .records
            for row in 0..<count {
                let (bytes, child) = try viewIndex.entry(in: encoded, row: row)
                if needsChild {
                    guard child != nil else { throw BebopIndexError.malformedIndex }
                }
                let _: Value = try BebopViewReader.decodeIndexed(
                    bytes, cursor: child, checker: checker, limits: limits, depth: depth,
                    validateStrings: true, validate
                )
            }
            self.viewIndex = viewIndex.validated()
        } else if viewIndex.cursor.mapLookups?.preparing == true, viewIndex.kind == .records {
            for row in 0..<count {
                let (bytes, child) = try viewIndex.entry(in: encoded, row: row)
                guard let child else { throw BebopIndexError.malformedIndex }
                let _: Value = try BebopViewReader.decodeIndexed(
                    bytes, cursor: child, limits: .unlimited, depth: depth,
                    validateStrings: false, validate
                )
            }
        }
    }

    private func indexedElement<Value>(
        _ row: Int, table: BebopIndexTable, _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        let (bytes, child) = try table.entry(in: encoded, row: row)
        let trusted = table.cursor.validation == .trusted
        return try BebopViewReader.decodeIndexed(
            bytes, cursor: child, limits: trusted ? .unlimited : limits, depth: depth,
            validateStrings: !trusted, decode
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
        if let plainMapLookups {
            reader.context = .plain(plainMapLookups)
        }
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
        let trusted = viewIndex?.cursor.validation == .trusted
        let effectiveLimits = trusted ? .unlimited : limits
        if let viewIndex, viewIndex.kind == .records {
            var reader = BebopViewReader(encoded, limits: effectiveLimits, depth: depth)
            reader.validateStrings = false
            return Iterator(
                reader: reader,
                remaining: count,
                decode: decode,
                indexedTable: viewIndex
            )
        }
        var reader = BebopViewReader(
            encoded.slice(prefixSize..<encoded.count), limits: effectiveLimits, depth: depth
        )
        if let plainMapLookups {
            reader.context = .plain(plainMapLookups)
        }
        reader.validateStrings = false
        return Iterator(reader: reader, remaining: count, decode: decode, indexedTable: nil)
    }

    public struct Iterator: IteratorProtocol {
        private var reader: BebopViewReader
        private var remaining: Int
        private let decode: @Sendable (inout BebopViewReader) throws -> Element
        private let indexedTable: BebopIndexTable?
        private var row: Int

        fileprivate init(
            reader: BebopViewReader,
            remaining: Int,
            decode: @escaping @Sendable (inout BebopViewReader) throws -> Element,
            indexedTable: BebopIndexTable?
        ) {
            self.reader = reader
            self.remaining = remaining
            self.decode = decode
            self.indexedTable = indexedTable
            self.row = 0
        }

        public mutating func next() -> Element? {
            guard remaining > 0 else { return nil }
            remaining -= 1
            do {
                if indexedTable != nil {
                    let currentRow = row
                    row = currentRow + 1
                    let (bytes, child) = try indexedTable!.entry(in: reader.encoded, row: currentRow)
                    return try BebopViewReader.decodeIndexed(
                        bytes, cursor: child, limits: reader.decodeLimits, depth: reader.depth,
                        validateStrings: false, decode
                    )
                }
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
                reader.validateStrings = false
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
            if let plainMapLookups {
                reader.context = .plain(plainMapLookups)
            }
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

    @inlinable
    public init(_ string: String) {
        storage = .string(string)
    }

    @inlinable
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
    func withUTF8<Result>(_ body: (UnsafeRawBufferPointer) throws -> Result) rethrows -> Result {
        switch storage {
        case .encoded(let view):
            return try view.rawBytes.withUnsafeBytes(body)
        case .string(let value):
            if let result = try value.utf8.withContiguousStorageIfAvailable({
                try body(UnsafeRawBufferPointer($0))
            }) {
                return result
            }
            var copy = value
            return try copy.withUTF8 { try body(UnsafeRawBufferPointer($0)) }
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

private class PreparedMapBox: @unchecked Sendable {}

private final class PreparedMap<Key: Hashable & Sendable>: PreparedMapBox, @unchecked Sendable {
    let lookup: [Key: Int]
    let end: Int?

    init(lookup: [Key: Int], end: Int?) {
        self.lookup = lookup
        self.end = end
    }
}

@usableFromInline
final class BebopMapLookups: Sendable {
    private final class Published: Sendable {
        let tables: [Int: PreparedMapBox]

        init(_ tables: [Int: PreparedMapBox]) {
            self.tables = tables
        }
    }

    private let building = Mutex<[Int: PreparedMapBox]?>([:])
    private let published = AtomicLazyReference<Published>()

    var preparing: Bool { published.load() == nil }

    fileprivate func table<Key: Hashable & Sendable>(at offset: Int, of type: Key.Type) -> PreparedMap<Key>? {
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

private enum _BebopStringMatch {
    case row(Int)
    case slice(Range<Int>)
    case miss
}

/// An immutable, lazily materialized view over wire-order map entries.
///
/// A view opened with `.hash` builds a lookup table and checks for duplicate keys.
public struct BebopMapView<Key: Hashable & Sendable, Value: Sendable>: Sendable, Sequence {
    public typealias Element = (key: Key, value: Value)

    public let count: Int
    @usableFromInline
    let encoded: BebopView
    @usableFromInline
    let limits: BebopDecodeLimits
    @usableFromInline
    let depth: UInt16
    private let readKey: @Sendable (inout BebopViewReader) throws -> Key
    @usableFromInline
    let readValue: @Sendable (inout BebopViewReader) throws -> Value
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
    mutating func validateIndex(
        fromRawKey: ((UInt32) -> Key)? = nil,
        checker: _BebopIndexChecker? = nil
    ) throws {
        guard let viewIndex else { return }
        let registry = viewIndex.cursor.mapLookups
        let checked = viewIndex.cursor.validation == .checked
        let preparing = registry?.preparing == true
        if !checked && !preparing {
            lookup = registry?.table(at: viewIndex.offset(encoded), of: Key.self)?.lookup
            return
        }
        if let fences, fences.scalar != nil, (!preparing || fromRawKey != nil) {
            let start = Int(viewIndex.cursor.block) + 9
            var keys: [Key: Int] = [:]
            if preparing && count != 0 {
                keys.reserveCapacity(count)
            }
            try viewIndex.cursor.bytes.withUnsafeBytes { metadata in
                try encoded.withUnsafeBytes { payload in
                    var previous: UInt32 = 0
                    for row in 0..<count {
                        let raw = UInt32(littleEndian: payload.loadUnaligned(
                            fromByteOffset: 4 + row * fences.stride, as: UInt32.self
                        ))
                        if checked {
                            let order = raw ^ fences.sign
                            if row != 0, order <= previous { throw BebopIndexError.malformedIndex }
                            if row % 8 == 0 {
                                let fence = UInt32(littleEndian: metadata.loadUnaligned(
                                    fromByteOffset: start + row / 8 * 4, as: UInt32.self
                                ))
                                guard fence == order else {
                                    throw BebopIndexError.malformedIndex
                                }
                            }
                            previous = order
                        }
                        if preparing, let fromRawKey {
                            if keys.updateValue(row, forKey: fromRawKey(raw)) != nil {
                                throw BebopIndexError.malformedIndex
                            }
                        }
                    }
                }
            }
            if !keys.isEmpty {
                lookup = keys
                registry?.store(keys, at: viewIndex.offset(encoded))
            }
            if checked {
                self.viewIndex = viewIndex.validated()
            }
            return
        }
        guard let orderedBy else { throw BebopIndexError.malformedIndex }
        var keys: [Key: Int] = [:]
        if preparing && count != 0 {
            keys.reserveCapacity(count)
        }
        let effectiveLimits = checked ? limits : .unlimited
        var previous: Key?
        for row in 0..<count {
            let key: Key
            var lookupPosition = row
            if let fences {
                key = try indexedKey(row, table: viewIndex)
                if checked && fences.scalar == nil {
                    let _: Value = try indexedValue(row, table: viewIndex)
                }
            } else if viewIndex.kind == .mapEntries {
                let (keyBytes, valueBytes, child) = try viewIndex.mapEntry(in: encoded, row: row)
                guard let child else { throw BebopIndexError.malformedIndex }
                key = try BebopViewReader.decodeIndexed(
                    keyBytes, cursor: nil, limits: effectiveLimits, depth: depth,
                    validateStrings: checked, readKey
                )
                if let skipValue {
                    try BebopViewReader.decodeIndexed(
                        valueBytes, cursor: child, checker: checker, limits: effectiveLimits, depth: depth,
                        validateStrings: checked, skipValue
                    )
                } else {
                    let _: Value = try BebopViewReader.decodeIndexed(
                        valueBytes, cursor: child, checker: checker, limits: effectiveLimits, depth: depth,
                        validateStrings: checked, readValue
                    )
                }
            } else {
                var reader = try indexedEntry(row, table: viewIndex)
                key = try readKey(&reader)
                lookupPosition = (reader.encoded.bounds.lowerBound - encoded.bounds.lowerBound) + reader.position
                if checked {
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
                if keys.updateValue(lookupPosition, forKey: key) != nil {
                    throw BebopIndexError.malformedIndex
                }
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
        let trusted = table.cursor.validation == .trusted
        let effectiveLimits = trusted ? .unlimited : limits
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
            bytes, cursor: nil, limits: effectiveLimits, depth: depth,
            validateStrings: !trusted, readKey
        )
    }

    @usableFromInline
    func indexedValue(_ row: Int, table: BebopIndexTable) throws -> Value {
        let trusted = table.cursor.validation == .trusted
        let effectiveLimits = trusted ? .unlimited : limits
        if let fences {
            let start = 4 + row * fences.stride
            if let scalar = fences.scalar {
                return encoded.withUnsafeBytes { scalar($0, start + 4) }
            }
            return try BebopViewReader.decodeIndexed(
                encoded.slice((start + 4)..<(start + fences.stride)),
                cursor: nil, limits: effectiveLimits, depth: depth,
                validateStrings: !trusted, readValue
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
            bytes, cursor: child, limits: effectiveLimits, depth: depth,
            validateStrings: !trusted, readValue
        )
    }

    private func indexedEntry(_ row: Int, table: BebopIndexTable) throws -> BebopViewReader {
        let trusted = table.cursor.validation == .trusted
        let bytes = try table.range(in: encoded, row: row)
        var reader = BebopViewReader(bytes, limits: trusted ? .unlimited : limits, depth: depth)
        reader.validateStrings = !trusted
        return reader
    }

    @usableFromInline
    func findIndexed(_ key: Key, table: BebopIndexTable) -> Value? {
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
    @inline(__always)
    func findFencedRow(
        _ target: UInt32, in bytes: UnsafeRawBufferPointer, group: Int, stride: Int, sign: UInt32
    ) -> Int? {
        var row = group * 8
        let end = Swift.min(row + 8, count)
        var step = 4
        while step != 0 {
            if row + step < end {
                let value = bytes.loadUnaligned(fromByteOffset: 4 + (row + step) * stride, as: UInt32.self)
                if (UInt32(littleEndian: value) ^ sign) <= target {
                    row += step
                }
            }
            step >>= 1
        }
        let found = bytes.loadUnaligned(fromByteOffset: 4 + row * stride, as: UInt32.self)
        return (UInt32(littleEndian: found) ^ sign) == target ? row : nil
    }

    @inlinable
    @inline(__always)
    func findFenced(
        _ key: Key, table: borrowing BebopIndexTable, fences: borrowing BebopIndexFences<Key, Value>
    ) -> Value? {
        guard count != 0 else { return nil }
        let stride = fences.stride
        let sign = fences.sign
        let target = fences.rawKey(key) ^ sign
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
        if let scalar = fences.scalar {
            return encoded.withUnsafeBytes { bytes in
                guard let row = findFencedRow(target, in: bytes, group: group, stride: stride, sign: sign) else {
                    return nil
                }
                return scalar(bytes, 8 + row * stride)
            }
        }
        return findFencedNonScalar(target, group: group, stride: stride, sign: sign, table: table)
    }

    @usableFromInline
    func findFencedNonScalar(
        _ target: UInt32, group: Int, stride: Int, sign: UInt32, table: borrowing BebopIndexTable
    ) -> Value? {
        let match = encoded.withUnsafeBytes { bytes in
            findFencedRow(target, in: bytes, group: group, stride: stride, sign: sign)
        }
        return value(at: match, in: table)
    }

    public var isEmpty: Bool { count == 0 }

    @usableFromInline
    func value(at position: Int?, in table: borrowing BebopIndexTable) -> Value? {
        guard let position else { return nil }
        if table.kind == .offsets {
            let trusted = table.cursor.validation == .trusted
            var reader = BebopViewReader(encoded, limits: trusted ? .unlimited : limits, depth: depth)
            reader.offset = position
            reader.validateStrings = false
            do {
                return try readValue(&reader)
            } catch {
                preconditionFailure("validated Bebop map invariant failed: \(error)")
            }
        }
        do {
            return try indexedValue(position, table: table)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    @usableFromInline
    func plainValue(at offset: Int?) -> Value? {
        guard let offset else { return nil }
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.offset = offset
        if let plainMapLookups {
            reader.context = .plain(plainMapLookups)
        }
        reader.validateStrings = false
        do {
            return try readValue(&reader)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    @usableFromInline
    func scanPlain(matching matches: (Key) -> Bool) -> Value? {
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.offset = 4
        if let plainMapLookups {
            reader.context = .plain(plainMapLookups)
        }
        reader.validateStrings = false
        do {
            if let skipValue {
                for _ in 0..<count {
                    let key = try readKey(&reader)
                    if matches(key) {
                        return try readValue(&reader)
                    }
                    try skipValue(&reader)
                }
            } else if let fences {
                let valueSize = fences.stride - 4
                for _ in 0..<count {
                    let key = try readKey(&reader)
                    if matches(key) {
                        return try readValue(&reader)
                    }
                    reader.offset += valueSize
                }
            } else {
                for _ in 0..<count {
                    let key = try readKey(&reader)
                    let value = try readValue(&reader)
                    if matches(key) {
                        return value
                    }
                }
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
        let trusted = viewIndex?.cursor.validation == .trusted
        let effectiveLimits = trusted ? .unlimited : limits
        if let viewIndex, viewIndex.kind == .mapEntries {
            var reader = BebopViewReader(encoded, limits: effectiveLimits, depth: depth)
            reader.validateStrings = false
            return Iterator(
                reader: reader,
                remaining: count,
                readKey: readKey,
                readValue: readValue,
                indexedTable: viewIndex
            )
        }
        var reader = BebopViewReader(
            encoded.slice(4..<encoded.count), limits: effectiveLimits, depth: depth
        )
        if let plainMapLookups {
            reader.context = .plain(plainMapLookups)
        }
        reader.validateStrings = false
        return Iterator(
            reader: reader,
            remaining: count,
            readKey: readKey,
            readValue: readValue,
            indexedTable: nil
        )
    }

    public struct Iterator: IteratorProtocol {
        private var reader: BebopViewReader
        private var remaining: Int
        private let readKey: @Sendable (inout BebopViewReader) throws -> Key
        private let readValue: @Sendable (inout BebopViewReader) throws -> Value
        private let indexedTable: BebopIndexTable?
        private var row: Int

        fileprivate init(
            reader: BebopViewReader,
            remaining: Int,
            readKey: @escaping @Sendable (inout BebopViewReader) throws -> Key,
            readValue: @escaping @Sendable (inout BebopViewReader) throws -> Value,
            indexedTable: BebopIndexTable?
        ) {
            self.reader = reader
            self.remaining = remaining
            self.readKey = readKey
            self.readValue = readValue
            self.indexedTable = indexedTable
            self.row = 0
        }

        public mutating func next() -> Element? {
            guard remaining > 0 else { return nil }
            remaining -= 1
            do {
                if indexedTable != nil {
                    let currentRow = row
                    row = currentRow + 1
                    let (keyBytes, valueBytes, child) = try indexedTable!.mapEntry(in: reader.encoded, row: currentRow)
                    let key = try BebopViewReader.decodeIndexed(
                        keyBytes, cursor: nil, limits: reader.decodeLimits, depth: reader.depth,
                        validateStrings: false, readKey
                    )
                    let value = try BebopViewReader.decodeIndexed(
                        valueBytes, cursor: child, limits: reader.decodeLimits, depth: reader.depth,
                        validateStrings: false, readValue
                    )
                    return (key, value)
                }
                return try (readKey(&reader), readValue(&reader))
            } catch {
                preconditionFailure("validated Bebop map invariant failed: \(error)")
            }
        }
    }
}

public extension BebopMapView {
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

    @inlinable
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
    @inlinable
    subscript(key: BebopStringKey) -> Value? {
        if let lookup {
            if let viewIndex {
                return value(at: lookup[key], in: viewIndex)
            }
            return plainValue(at: lookup[key])
        }
        return key.withUTF8 { bytes in
            if let viewIndex {
                return findString(bytes, table: viewIndex)
            }
            return scanPlain { $0.matchesUTF8(bytes) }
        }
    }

    /// Looks up the exact UTF-8 spelling of the key.
    @inlinable
    subscript(key: String) -> Value? {
        if let lookup {
            if let viewIndex {
                return value(at: lookup[BebopStringKey(key)], in: viewIndex)
            }
            return plainValue(at: lookup[BebopStringKey(key)])
        }
        if let result = key.utf8.withContiguousStorageIfAvailable({ utf8 -> Value? in
            let bytes = UnsafeRawBufferPointer(utf8)
            if let viewIndex {
                return findString(bytes, table: viewIndex)
            }
            return scanPlain { $0.matchesUTF8(bytes) }
        }) {
            return result
        }
        var copy = key
        return copy.withUTF8 { utf8 in
            let bytes = UnsafeRawBufferPointer(utf8)
            if let viewIndex {
                return findString(bytes, table: viewIndex)
            }
            return scanPlain { $0.matchesUTF8(bytes) }
        }
    }

    @usableFromInline
    internal func findString(_ key: UnsafeRawBufferPointer, table: borrowing BebopIndexTable) -> Value? {
        var prefix: UInt64?
        if key.count >= MemoryLayout<UInt64>.size {
            prefix = UInt64(bigEndian: key.loadUnaligned(as: UInt64.self))
        }
        let match: _BebopStringMatch = table.cursor.bytes.withUnsafeBytes { index in
            encoded.withUnsafeBytes { payload in
                let width = table.kind.width
                let base = table.offset(encoded)
                let block = Int(table.cursor.block) + 9
                var low = 0
                var high = count
                while low < high {
                    let row = low + (high - low) / 2
                    let rawOffset = UInt32(littleEndian: index.loadUnaligned(
                        fromByteOffset: block + row * width, as: UInt32.self
                    ))
                    let start: Int
                    let length: Int
                    #if _pointerBitWidth(_64)
                    start = Int(rawOffset) - base
                    guard start >= 4, start <= payload.count - 5 else { return .miss }
                    length = Int(UInt32(littleEndian: payload.loadUnaligned(
                        fromByteOffset: start, as: UInt32.self
                    )))
                    guard length <= payload.count - start - 5 else { return .miss }
                    #else
                    guard UInt64(rawOffset) >= UInt64(base),
                          let checkedStart = Int(exactly: UInt64(rawOffset) - UInt64(base)),
                          checkedStart >= 4, checkedStart <= payload.count - 5
                    else { return .miss }
                    let rawLength = UInt32(littleEndian: payload.loadUnaligned(
                        fromByteOffset: checkedStart, as: UInt32.self
                    ))
                    guard let checkedLength = Int(exactly: rawLength),
                          checkedLength <= payload.count - checkedStart - 5
                    else { return .miss }
                    start = checkedStart
                    length = checkedLength
                    #endif
                    let common = Swift.min(length, key.count)
                    var byte = 0
                    var order = 0
                    if let prefix, common >= MemoryLayout<UInt64>.size {
                        let first = UInt64(bigEndian: payload.loadUnaligned(
                            fromByteOffset: start + 4, as: UInt64.self
                        ))
                        if first != prefix {
                            order = first < prefix ? -1 : 1
                        } else {
                            byte = MemoryLayout<UInt64>.size
                            while byte + MemoryLayout<UInt64>.size <= common {
                                let a = UInt64(bigEndian: payload.loadUnaligned(
                                    fromByteOffset: start + 4 + byte, as: UInt64.self
                                ))
                                let b = UInt64(bigEndian: key.loadUnaligned(
                                    fromByteOffset: byte, as: UInt64.self
                                ))
                                if a != b {
                                    order = a < b ? -1 : 1
                                    break
                                }
                                byte += MemoryLayout<UInt64>.size
                            }
                        }
                    }
                    while order == 0, byte < common {
                        order = Int(payload[start + 4 + byte]) - Int(key[byte])
                        byte += 1
                    }
                    if order == 0 { order = length - key.count }
                    if order == 0 {
                        if table.kind == .offsets {
                            let rawNext = UInt32(littleEndian: index.loadUnaligned(
                                fromByteOffset: block + (row + 1) * width, as: UInt32.self
                            ))
                            let valueStart = start + 4 + length + 1
                            let valueEnd: Int
                            #if _pointerBitWidth(_64)
                            valueEnd = Int(rawNext) - base
                            #else
                            guard UInt64(rawNext) >= UInt64(base),
                                  let checkedEnd = Int(exactly: UInt64(rawNext) - UInt64(base))
                            else { return .miss }
                            valueEnd = checkedEnd
                            #endif
                            guard valueStart <= valueEnd, valueEnd <= payload.count else {
                                return .miss
                            }
                            return .slice(valueStart..<valueEnd)
                        }
                        return .row(row)
                    }
                    if order < 0 { low = row + 1 } else { high = row }
                }
                return .miss
            }
        }
        switch match {
        case .miss:
            return nil
        case .slice(let range):
            do {
                let trusted = table.cursor.validation == .trusted
                return try BebopViewReader.decodeIndexed(
                    encoded.slice(range), cursor: nil,
                    limits: trusted ? .unlimited : limits, depth: depth,
                    validateStrings: false, readValue
                )
            } catch {
                preconditionFailure("validated Bebop map invariant failed: \(error)")
            }
        case .row(let row):
            do {
                return try indexedValue(row, table: table)
            } catch {
                preconditionFailure("validated Bebop map invariant failed: \(error)")
            }
        }
    }
}
