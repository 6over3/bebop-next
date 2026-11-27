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
    @usableFromInline let depth: UInt16
    @usableFromInline var validates = true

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

    @inlinable
    public var position: Int { offset }

    @inlinable
    public var remaining: Int { encoded.count - offset }

    public var limits: BebopDecodeLimits { decodeLimits }

    public var validatesWire: Bool { validates }

    @inlinable
    public mutating func finish() throws {
        guard UInt64(offset) <= UInt64(UInt32.max) else { throw BebopDecodingError.limitExceeded }
        guard offset == encoded.count else { throw BebopDecodingError.trailingData }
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

    public mutating func readStringView(bounded: Bool = false) throws -> BebopStringView {
        let length: Int
        if bounded {
            length = remaining - 1
        } else {
            length = Int(try readUInt32())
        }
        guard length >= 0, length < remaining else { throw BebopDecodingError.unexpectedEndOfData }
        let content = encoded.slice(offset..<(offset + length))
        guard encoded[offset + length] == 0 else {
            throw BebopDecodingError.invalidStringTerminator
        }
        if validates {
            let valid = content.withUnsafeBytes { bytes in
                let codeUnits = bytes.bindMemory(to: UInt8.self)
                return (try? UTF8Span(validating: codeUnits.span)) != nil
            }
            guard valid else { throw BebopDecodingError.invalidUTF8 }
        }
        offset += length + 1
        return BebopStringView(validated: content)
    }

    public mutating func readBytesView(count: Int) throws -> BebopView {
        guard count >= 0, count <= remaining else { throw BebopDecodingError.unexpectedEndOfData }
        let result = encoded.slice(offset..<(offset + count))
        offset += count
        return result
    }

    public mutating func readMessageView() throws -> BebopMessageView {
        let start = offset
        let index = try encoded.withUnsafeBytes {
            let bytes = UnsafeRawBufferPointer(rebasing: $0[start...])
            return try parseMessageIndex(bytes, validate: validates)
        }
        offset += index.fields.payload.upperBound
        return BebopMessageView(
            encoded: encoded.slice(start..<offset), index: index,
            limits: decodeLimits, depth: depth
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
        body.validates = validates
        let value = try decode(&body)
        try body.finish()
        return (encodedValue, value)
    }

    public mutating func readArrayView<Element: Sendable>(
        count: Int? = nil, stride: Int?, trivial: Bool = false,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        let length = try count ?? Int(readUInt32())
        try checkCollectionCount(length, limits: decodeLimits)
        let column = try readColumn(count: length, stride: stride)
        if validates, !trivial {
            for index in 0..<length {
                _ = try readSlot(column, at: index, decode)
            }
        }
        return BebopArrayView(
            encoded: encoded, column: column, limits: decodeLimits, depth: depth, decode: decode
        )
    }

    public mutating func readByteArrayView(bounded: Bool) throws -> BebopArrayView<UInt8> {
        let count: Int
        if bounded {
            count = remaining
        } else {
            count = Int(try readUInt32())
        }
        return try readArrayView(count: count, stride: 1, trivial: true) { reader in
            try reader.readByte()
        }
    }

    public mutating func readMapView<Key: Hashable & Sendable, Value: Sendable>(
        keyStride: Int?, valueStride: Int?, less: @escaping @Sendable (Key, Key) -> Bool,
        key: @escaping @Sendable (inout BebopViewReader) throws -> Key,
        value: @escaping @Sendable (inout BebopViewReader) throws -> Value
    ) throws -> BebopMapView<Key, Value> {
        let count = Int(try readUInt32())
        try checkCollectionCount(count, limits: decodeLimits)
        let keys = try readColumn(count: count, stride: keyStride)
        let values = try readColumn(count: count, stride: valueStride)
        if validates {
            var previous: Key?
            for index in 0..<count {
                let current = try readSlot(keys, at: index, key)
                if let previous, !less(previous, current) {
                    throw BebopDecodingError.duplicateMapKey
                }
                previous = current
                _ = try readSlot(values, at: index, value)
            }
        }
        return BebopMapView(
            keys: BebopArrayView(
                encoded: encoded, column: keys, limits: decodeLimits, depth: depth, decode: key
            ),
            values: BebopArrayView(
                encoded: encoded, column: values, limits: decodeLimits, depth: depth, decode: value
            ),
            less: less
        )
    }

    /// Runs a nested view decoder while enforcing the configured depth limit.
    public mutating func readNested<Value>(
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        guard depth < decodeLimits.maxDepth else {
            throw BebopDecodingError.limitExceeded
        }
        var nested = BebopViewReader(encoded, limits: decodeLimits, depth: depth + 1)
        nested.offset = offset
        nested.validates = validates
        let value = try decode(&nested)
        offset = nested.offset
        return value
    }
}

/// A random-access view over the elements of an encoded array.
public struct BebopArrayView<Element: Sendable>: Sendable, RandomAccessCollection {
    let encoded: BebopView
    let column: BoundaryTable
    let limits: BebopDecodeLimits
    let depth: UInt16
    let decode: @Sendable (inout BebopViewReader) throws -> Element

    public var startIndex: Int { 0 }
    public var endIndex: Int { column.count }
    public var count: Int { column.count }

    public func index(after index: Int) -> Int { index + 1 }
    public func index(before index: Int) -> Int { index - 1 }

    public subscript(position: Int) -> Element {
        precondition(position >= 0 && position < count)
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.validates = false
        do {
            return try reader.readSlot(column, at: position, decode)
        } catch {
            preconditionFailure("invalid validated Bebop array: \(error)")
        }
    }
}

public extension BebopArrayView where Element == UInt8 {
    var bytes: BebopView { encoded.slice(column.payload) }
}

/// A zero-copy view over sorted wire keys and their corresponding values.
public struct BebopMapView<Key: Hashable & Sendable, Value: Sendable>: Sendable, Sequence {
    public typealias Element = (key: Key, value: Value)
    let keys: BebopArrayView<Key>
    let values: BebopArrayView<Value>
    let less: @Sendable (Key, Key) -> Bool

    public var count: Int { keys.count }
    public var isEmpty: Bool { keys.isEmpty }
    public var first: Element? {
        if isEmpty { return nil }
        return (keys[0], values[0])
    }

    public func makeIterator() -> Iterator {
        Iterator(keys: keys, values: values)
    }

    public struct Iterator: IteratorProtocol {
        let keys: BebopArrayView<Key>
        let values: BebopArrayView<Value>
        var position = 0

        public mutating func next() -> Element? {
            guard position < keys.count else { return nil }
            let entry = (keys[position], values[position])
            position += 1
            return entry
        }
    }

    func find(_ compare: (Key) -> Int) -> Value? {
        var lower = 0
        var upper = count
        while lower < upper {
            let middle = lower + (upper - lower) / 2
            let order = compare(keys[middle])
            if order < 0 {
                lower = middle + 1
            } else if order > 0 {
                upper = middle
            } else {
                return values[middle]
            }
        }
        return nil
    }

    public subscript(key: Key) -> Value? {
        find { candidate in
            if less(candidate, key) { return -1 }
            if less(key, candidate) { return 1 }
            return 0
        }
    }
}

public extension BebopMapView where Key == BebopStringView {
    subscript(key: String) -> Value? {
        find { candidate in
            let bytes = candidate.rawBytes
            if bytes.lexicographicallyPrecedes(key.utf8) { return -1 }
            if key.utf8.lexicographicallyPrecedes(bytes) { return 1 }
            return 0
        }
    }
}
