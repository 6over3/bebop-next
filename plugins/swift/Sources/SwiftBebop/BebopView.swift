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

    @inlinable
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

/// Validation that a generated view can apply directly to a wire column.
public enum BebopColumnValidation: Sendable {
    /// Elements need only a size check and the specified collection and nesting limits.
    case packed(BebopDecodeLimits)
    /// Each slot contains NUL-terminated UTF-8.
    case strings

    public static let scalar = packed(.init(maxCollectionElements: 0, maxDepth: 0))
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

    @inlinable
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

    @inlinable
    @inline(__always)
    func ensureBytes(_ count: Int) throws {
        guard _fastPath(count >= 0 && offset >= 0 && count <= encoded.count - offset) else {
            throw BebopDecodingError.unexpectedEndOfData
        }
    }

    @inlinable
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
            try content.withUnsafeBytes(validateStringUTF8)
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
        count: Int? = nil, stride: Int?, elementValidation: BebopColumnValidation? = nil,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        let length = try count ?? Int(readUInt32())
        try checkCollectionCount(length, limits: decodeLimits)
        let column = try readColumn(count: length, stride: stride)
        try validateColumn(column, using: elementValidation, decode)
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
        return try readArrayView(count: count, stride: 1, elementValidation: .scalar) { reader in
            try reader.readByte()
        }
    }

    public mutating func readMapView<Key: BebopMapKey, Value: Sendable>(
        key: Key.Type, valueStride: Int?, valueValidation: BebopColumnValidation? = nil,
        value: @escaping @Sendable (inout BebopViewReader) throws -> Value
    ) throws -> BebopMapView<Key, Value> {
        let count = Int(try readUInt32())
        try checkCollectionCount(count, limits: decodeLimits)
        let keys = try readColumn(count: count, stride: Key.wireWidth)
        let values = try readColumn(count: count, stride: valueStride)
        if validates, count > 0, Key.self == BebopStringView.self {
            try validateStringColumn(keys, sorted: true)
        } else if validates, count > 0 {
            try encoded.withUnsafeBytes { bytes in
                var previous: Key?
                for index in 0..<count {
                    let slot = keys.slot(index, in: bytes)
                    let current = try Key.readMapKey(encoded.slice(slot), validate: true)
                    if let previous,
                        Key.compareMapKey(UnsafeRawBufferPointer(rebasing: bytes[slot]), to: previous) <= 0
                    {
                        throw BebopDecodingError.duplicateMapKey
                    }
                    previous = current
                }
            }
        }
        try validateColumn(values, using: valueValidation, value)
        return BebopMapView(
            keyColumn: keys,
            values: BebopArrayView(
                encoded: encoded, column: values, limits: decodeLimits, depth: depth, decode: value
            )
        )
    }

    private func validateColumn<Element>(
        _ column: BoundaryTable, using validation: BebopColumnValidation?,
        _ decode: (inout BebopViewReader) throws -> Element
    ) throws {
        guard validates, column.count > 0 else { return }
        if case let .packed(limits) = validation, column.stride != nil,
            limits.maxCollectionElements <= decodeLimits.maxCollectionElements,
            UInt32(depth) + UInt32(limits.maxDepth) <= UInt32(decodeLimits.maxDepth)
        {
            return
        }
        if case .strings = validation {
            try validateStringColumn(column, sorted: false)
            return
        }
        for index in 0..<column.count {
            _ = try readSlot(column, at: index, decode)
        }
    }

    private func validateStringColumn(_ column: BoundaryTable, sorted: Bool) throws {
        try encoded.withUnsafeBytes { bytes in
            var previous: UnsafeRawBufferPointer?
            for index in 0..<column.count {
                let slot = column.slot(index, in: bytes)
                guard !slot.isEmpty else { throw BebopDecodingError.unexpectedEndOfData }
                let terminator = slot.upperBound - 1
                guard bytes[terminator] == 0 else { throw BebopDecodingError.invalidStringTerminator }
                let current = UnsafeRawBufferPointer(rebasing: bytes[slot.lowerBound..<terminator])
                try validateStringUTF8(current)
                if sorted {
                    if let previous, compareMapBytes(previous, current) >= 0 {
                        throw BebopDecodingError.duplicateMapKey
                    }
                    previous = current
                }
            }
        }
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

private func validateStringUTF8(_ bytes: UnsafeRawBufferPointer) throws {
    let codeUnits = bytes.bindMemory(to: UInt8.self)
    guard (try? UTF8Span(validating: codeUnits.span)) != nil else {
        throw BebopDecodingError.invalidUTF8
    }
}

/// A random-access view over the elements of an encoded array.
public struct BebopArrayView<Element: Sendable>: Sendable, RandomAccessCollection {
    @usableFromInline
    let encoded: BebopView
    @usableFromInline
    let column: BoundaryTable
    @usableFromInline
    let limits: BebopDecodeLimits
    @usableFromInline
    let depth: UInt16
    @usableFromInline
    let decode: @Sendable (inout BebopViewReader) throws -> Element

    public var startIndex: Int { 0 }
    public var endIndex: Int { column.count }
    public var count: Int { column.count }

    public func index(after index: Int) -> Int { index + 1 }
    public func index(before index: Int) -> Int { index - 1 }

    @inlinable
    public subscript(position: Int) -> Element {
        precondition(position >= 0 && position < column.count)
        let range = encoded.withUnsafeBytes { column.slot(position, in: $0) }
        do {
            return try BebopViewReader.decodeSlot(
                encoded.slice(range), limits: limits, depth: depth, validates: false, decode)
        } catch {
            preconditionFailure("invalid validated Bebop array: \(error)")
        }
    }
}

public extension BebopArrayView where Element == UInt8 {
    var bytes: BebopView { encoded.slice(column.payload) }
}

/// A zero-copy view over sorted wire keys and their corresponding values.
public struct BebopMapView<Key: BebopMapKey, Value: Sendable>: Sendable, Sequence {
    public typealias Element = (key: Key, value: Value)
    @usableFromInline
    let keyColumn: BoundaryTable
    @usableFromInline
    let values: BebopArrayView<Value>
    let keyPrefix: Int

    init(keyColumn: BoundaryTable, values: BebopArrayView<Value>) {
        self.keyColumn = keyColumn
        self.values = values
        if Key.self == BebopStringView.self, keyColumn.count > 0 {
            keyPrefix = values.encoded.withUnsafeBytes { bytes in
                let first = keyColumn.slot(0, in: bytes)
                let last = keyColumn.slot(keyColumn.count - 1, in: bytes)
                let limit = Swift.min(first.count, last.count) - 1
                var prefix = 0
                while prefix < limit, bytes[first.lowerBound + prefix] == bytes[last.lowerBound + prefix] {
                    prefix += 1
                }
                return prefix
            }
        } else {
            keyPrefix = 0
        }
    }

    public var count: Int { keyColumn.count }
    public var isEmpty: Bool { count == 0 }
    public var first: Element? {
        if isEmpty { return nil }
        return (key(at: 0), values[0])
    }

    public func makeIterator() -> Iterator {
        Iterator(view: self)
    }

    public struct Iterator: IteratorProtocol {
        let view: BebopMapView
        var position = 0

        public mutating func next() -> Element? {
            guard position < view.count else { return nil }
            let entry = (view.key(at: position), view.values[position])
            position += 1
            return entry
        }
    }

    private func key(at index: Int) -> Key {
        let bytes = values.encoded
        let slot = bytes.withUnsafeBytes { keyColumn.slot(index, in: $0) }
        do {
            return try Key.readMapKey(bytes.slice(slot), validate: false)
        } catch {
            preconditionFailure("invalid validated Bebop map key: \(error)")
        }
    }

    @usableFromInline
    func findIndex(_ compare: (UnsafeRawBufferPointer) -> Int) -> Int? {
        values.encoded.withUnsafeBytes { bytes in
            searchMapKeys(count: count) { middle in
                let slot = keyColumn.slot(middle, in: bytes)
                return compare(UnsafeRawBufferPointer(rebasing: bytes[slot]))
            }
        }
    }

    @inlinable
    public subscript(key: Key) -> Value? {
        let index: Int?
        if keyColumn.stride != nil {
            index = values.encoded.withUnsafeBytes { bytes in
                Key.findFixedMapKey(key, in: UnsafeRawBufferPointer(rebasing: bytes[keyColumn.payload]))
            }
        } else if let string = key as? BebopStringView {
            index = string.rawBytes.withUnsafeBytes(findStringIndex)
        } else {
            index = findIndex { Key.compareMapKey($0, to: key) }
        }
        guard let index else { return nil }
        return values[index]
    }

    @usableFromInline
    func findStringIndex(_ key: UnsafeRawBufferPointer) -> Int? {
        guard key.count >= keyPrefix else { return nil }
        return values.encoded.withUnsafeBytes { bytes in
            let start = keyColumn.payload.lowerBound
            if keyPrefix > 0 {
                let prefix = UnsafeRawBufferPointer(start: bytes.baseAddress! + start, count: keyPrefix)
                guard compareMapBytes(prefix, UnsafeRawBufferPointer(rebasing: key.prefix(keyPrefix))) == 0 else {
                    return nil
                }
            }
            let suffix = UnsafeRawBufferPointer(rebasing: key.dropFirst(keyPrefix))
            return searchMapKeys(count: count) { position in
                let slot = keyColumn.slot(position, in: bytes)
                let candidate = UnsafeRawBufferPointer(
                    start: bytes.baseAddress! + slot.lowerBound + keyPrefix,
                    count: slot.count - keyPrefix - 1
                )
                return compareMapBytes(candidate, suffix)
            }
        }
    }
}

public extension BebopMapView where Key == BebopStringView {
    @inlinable
    subscript(key: String) -> Value? {
        var key = key
        let index = key.withUTF8 { keyBytes in
            findStringIndex(UnsafeRawBufferPointer(keyBytes))
        }
        guard let index else { return nil }
        return values[index]
    }
}
