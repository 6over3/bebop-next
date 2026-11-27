/// Read Bebop wire-format data from a raw byte buffer.
///
/// All multi-byte values are read little-endian. The reader tracks a current
/// offset and advances it after each read. Out-of-bounds reads throw
/// `BebopDecodingError.unexpectedEndOfData`.
///
/// - Important: The buffer must remain valid for the lifetime of the reader.
public struct BebopReader {
    @usableFromInline let base: UnsafeRawPointer
    @usableFromInline let end: Int
    @usableFromInline var limit: Int
    @usableFromInline var limitStack: [Int]
    @usableFromInline var offset: Int
    @usableFromInline let decodeLimits: BebopDecodeLimits
    @usableFromInline let depth: UInt16

    /// Create a reader over the given buffer.
    public init(
        data: UnsafeRawBufferPointer,
        limits: BebopDecodeLimits = .default
    ) {
        self.init(data: data, limits: limits, depth: 0)
    }

    @inlinable
    init(data: UnsafeRawBufferPointer, limits: BebopDecodeLimits, depth: UInt16) {
        base = data.baseAddress ?? UnsafeRawPointer(bitPattern: 1)!
        end = data.count
        limit = data.count
        limitStack = []
        offset = 0
        decodeLimits = limits
        self.depth = depth
    }

    /// The current byte offset in the buffer.
    @inlinable @inline(__always)
    public var position: Int { offset }

    @inlinable @inline(__always)
    public var remaining: Int { max(0, limit - offset) }

    @usableFromInline
    mutating func popExpiredLimitIfNeeded() {
        while offset == limit, let restored = limitStack.popLast() {
            limit = restored
        }
    }

    @inlinable @inline(__always)
    func ensureBytes(_ count: Int) throws {
        guard _fastPath(count >= 0 && offset >= 0 && offset <= limit && count <= limit - offset) else {
            throw BebopDecodingError.unexpectedEndOfData
        }
    }

    @usableFromInline
    mutating func advance(by count: Int) {
        offset += count
        popExpiredLimitIfNeeded()
    }

    // MARK: - Primitives

    @inlinable @inline(__always)
    public mutating func readBool() throws -> Bool {
        try ensureBytes(1)
        let value = base.load(fromByteOffset: offset, as: UInt8.self)
        advance(by: 1)
        return value != 0
    }

    @inlinable @inline(__always)
    public mutating func readByte() throws -> UInt8 {
        try ensureBytes(1)
        let value = base.load(fromByteOffset: offset, as: UInt8.self)
        advance(by: 1)
        return value
    }

    @inlinable @inline(__always)
    public mutating func readUInt8() throws -> UInt8 {
        try readByte()
    }

    @inlinable @inline(__always)
    public mutating func readInt8() throws -> Int8 {
        try ensureBytes(1)
        let value = base.load(fromByteOffset: offset, as: Int8.self)
        advance(by: 1)
        return value
    }

    @inlinable @inline(__always)
    public mutating func readUInt16() throws -> UInt16 {
        try ensureBytes(2)
        let value = base.loadUnaligned(fromByteOffset: offset, as: UInt16.self)
        advance(by: 2)
        return UInt16(littleEndian: value)
    }

    @inlinable @inline(__always)
    public mutating func readInt16() throws -> Int16 {
        try ensureBytes(2)
        let value = base.loadUnaligned(fromByteOffset: offset, as: Int16.self)
        advance(by: 2)
        return Int16(littleEndian: value)
    }

    @inlinable @inline(__always)
    public mutating func readUInt32() throws -> UInt32 {
        try ensureBytes(4)
        let value = base.loadUnaligned(fromByteOffset: offset, as: UInt32.self)
        advance(by: 4)
        return UInt32(littleEndian: value)
    }

    @inlinable @inline(__always)
    public mutating func readInt32() throws -> Int32 {
        try ensureBytes(4)
        let value = base.loadUnaligned(fromByteOffset: offset, as: Int32.self)
        advance(by: 4)
        return Int32(littleEndian: value)
    }

    @inlinable @inline(__always)
    public mutating func readUInt64() throws -> UInt64 {
        try ensureBytes(8)
        let value = base.loadUnaligned(fromByteOffset: offset, as: UInt64.self)
        advance(by: 8)
        return UInt64(littleEndian: value)
    }

    @inlinable @inline(__always)
    public mutating func readInt64() throws -> Int64 {
        try ensureBytes(8)
        let value = base.loadUnaligned(fromByteOffset: offset, as: Int64.self)
        advance(by: 8)
        return Int64(littleEndian: value)
    }

    @inlinable
    public mutating func readUInt128() throws -> UInt128 {
        try ensureBytes(16)
        let low = UInt64(littleEndian: base.loadUnaligned(fromByteOffset: offset, as: UInt64.self))
        let high = UInt64(
            littleEndian: base.loadUnaligned(fromByteOffset: offset &+ 8, as: UInt64.self))
        advance(by: 16)
        return UInt128(high) << 64 | UInt128(low)
    }

    @inlinable
    public mutating func readInt128() throws -> Int128 {
        try Int128(bitPattern: readUInt128())
    }

    #if !os(macOS) || arch(arm64)
    @inlinable @inline(__always)
    public mutating func readFloat16() throws -> Float16 {
        try Float16(bitPattern: readUInt16())
    }
    #endif

    @inlinable @inline(__always)
    public mutating func readFloat32() throws -> Float {
        try Float(bitPattern: readUInt32())
    }

    @inlinable @inline(__always)
    public mutating func readFloat64() throws -> Double {
        try Double(bitPattern: readUInt64())
    }

    @inlinable @inline(__always)
    public mutating func readBFloat16() throws -> BFloat16 {
        try BFloat16(bitPattern: readUInt16())
    }

    // MARK: - String

    @inlinable
    public mutating func readString(bounded: Bool = false) throws -> String {
        let length: Int
        if bounded {
            length = remaining - 1
        } else {
            length = Int(try readUInt32())
        }
        guard length >= 0 else { throw BebopDecodingError.unexpectedEndOfData }
        try ensureBytes(length + 1)
        guard base.load(fromByteOffset: offset + length, as: UInt8.self) == 0 else {
            throw BebopDecodingError.invalidStringTerminator
        }
        let bytes = UnsafeBufferPointer(
            start: length == 0 ? nil : (base + offset).assumingMemoryBound(to: UInt8.self),
            count: length
        )
        let utf8: UTF8Span
        do {
            utf8 = try UTF8Span(validating: bytes.span)
        } catch {
            throw BebopDecodingError.invalidUTF8
        }
        advance(by: length + 1)
        return String(copying: utf8)
    }

    // MARK: - UUID

    @inlinable
    public mutating func readUUID() throws -> BebopUUID {
        try ensureBytes(16)
        let uuid = base.loadUnaligned(fromByteOffset: offset, as: BebopUUID.self)
        advance(by: 16)
        return uuid
    }

    // MARK: - Timestamp & Duration

    @inlinable
    public mutating func readTimestamp() throws -> BebopTimestamp {
        try ensureBytes(16)
        let seconds = Int64(littleEndian: base.loadUnaligned(fromByteOffset: offset, as: Int64.self))
        let nanos = Int32(littleEndian: base.loadUnaligned(fromByteOffset: offset &+ 8, as: Int32.self))
        let offsetMs = Int32(
            littleEndian: base.loadUnaligned(fromByteOffset: offset &+ 12, as: Int32.self))
        advance(by: 16)
        return BebopTimestamp(seconds: seconds, nanoseconds: nanos, offsetMs: offsetMs)
    }

    @inlinable
    public mutating func readDuration() throws -> Duration {
        try ensureBytes(12)
        let seconds = Int64(littleEndian: base.loadUnaligned(fromByteOffset: offset, as: Int64.self))
        let nanos = Int32(littleEndian: base.loadUnaligned(fromByteOffset: offset &+ 8, as: Int32.self))
        advance(by: 12)
        return Duration(
            secondsComponent: seconds,
            attosecondsComponent: Int64(nanos) * 1_000_000_000
        )
    }

    // MARK: - Bulk

    @inlinable
    public mutating func readBytes(_ count: Int) throws -> [UInt8] {
        try ensureBytes(count)
        let result = [UInt8](unsafeUninitializedCapacity: count) { buf, initialized in
            if count > 0 {
                UnsafeMutableRawPointer(buf.baseAddress!)
                    .copyMemory(from: base + offset, byteCount: count)
            }
            initialized = count
        }
        advance(by: count)
        return result
    }

    /// Copies bytes into a caller-provided contiguous buffer.
    @inlinable
    public mutating func readBytes(into destination: UnsafeMutableRawBufferPointer) throws {
        try ensureBytes(destination.count)
        if !destination.isEmpty {
            destination.baseAddress!.copyMemory(from: base + offset, byteCount: destination.count)
        }
        advance(by: destination.count)
    }

    /// Bulk-read `count` contiguous scalars via memcpy.
    ///
    /// Only valid for types whose in-memory layout matches the Bebop
    /// little-endian wire format (fixed-width integers and IEEE floats).
    @inlinable
    public mutating func readArray<T: BebopScalar>(_ count: Int, of _: T.Type) throws -> [T] {
        let (byteCount, overflow) = count.multipliedReportingOverflow(by: MemoryLayout<T>.stride)
        guard !overflow else { throw BebopDecodingError.invalidLength }
        try ensureBytes(byteCount)
        let src = base + offset
        let result = [T](unsafeUninitializedCapacity: count) { buf, initialized in
            if count > 0 {
                UnsafeMutableRawPointer(buf.baseAddress!)
                    .copyMemory(from: src, byteCount: byteCount)
            }
            initialized = count
        }
        advance(by: byteCount)
        return result
    }

    // MARK: - InlineArray

    /// Bulk-read a fixed-size `InlineArray` of `BebopScalar` elements via memcpy.
    @inlinable
    public mutating func readInlineArray< let N: Int, T: BebopScalar > (
        of type: T.Type
    ) throws -> InlineArray<N, T> {
        let (byteCount, overflow) = N.multipliedReportingOverflow(by: MemoryLayout<T>.stride)
        guard !overflow else { throw BebopDecodingError.invalidLength }
        try ensureBytes(byteCount)
        let result = (base + offset).loadUnaligned(as: InlineArray<N, T>.self)
        advance(by: byteCount)
        return result
    }

    public mutating func readFixedInlineArray<let N: Int, T>(
        stride: Int?, _ decode: (inout BebopReader) throws -> T
    ) throws -> InlineArray<N, T> {
        try checkCollectionCount(N, limits: decodeLimits)
        let column = try readColumn(count: N, stride: stride)
        return try InlineArray<N, T> { index in
            try readSlot(column, at: index, decode)
        }
    }

    public mutating func readByteArray(bounded: Bool) throws -> [UInt8] {
        let count: Int
        if bounded {
            count = remaining
        } else {
            count = Int(try readUInt32())
        }
        try checkCollectionCount(count, limits: decodeLimits)
        return try readBytes(count)
    }

    @inlinable
    public mutating func readDynamicArray<T>(
        stride: Int?, _ decode: (inout BebopReader) throws -> T
    ) throws -> [T] {
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        let count = Int(wireCount)
        guard let stride else {
            return try readVariableArray(count: count, decode)
        }
        let size = try checkedColumnSize(count: count, stride: stride)
        try ensureBytes(size)
        let start = base + offset
        advance(by: size)
        var result: [T] = []
        result.reserveCapacity(count)
        for index in 0..<count {
            let bytes = UnsafeRawBufferPointer(start: start + index * stride, count: stride)
            var element = BebopReader(data: bytes, limits: decodeLimits, depth: depth)
            let value = try decode(&element)
            guard element.position == stride else { throw BebopDecodingError.trailingData }
            result.append(value)
        }
        return result
    }

    @usableFromInline
    mutating func readVariableArray<T>(
        count: Int, _ decode: (inout BebopReader) throws -> T
    ) throws -> [T] {
        let column = try readColumn(count: count, stride: nil)
        var result: [T] = []
        result.reserveCapacity(count)
        for index in 0..<count {
            result.append(try readSlot(column, at: index, decode))
        }
        return result
    }

    public mutating func readDynamicMap<K: Hashable, V>(
        keyStride: Int?, valueStride: Int?, less: (K, K) -> Bool,
        key: (inout BebopReader) throws -> K,
        value: (inout BebopReader) throws -> V
    ) throws -> [K: V] {
        let count = Int(try readUInt32())
        try checkCollectionCount(count, limits: decodeLimits)
        let keys = try readColumn(count: count, stride: keyStride)
        let values = try readColumn(count: count, stride: valueStride)
        var result = [K: V](minimumCapacity: count)
        var previous: K?
        for index in 0..<count {
            let decodedKey = try readSlot(keys, at: index, key)
            if let previous, !less(previous, decodedKey) {
                throw BebopDecodingError.duplicateMapKey
            }
            guard result.index(forKey: decodedKey) == nil else {
                throw BebopDecodingError.duplicateMapKey
            }
            result[decodedKey] = try readSlot(values, at: index, value)
            previous = decodedKey
        }
        return result
    }

    // MARK: - Collection helpers (length prefix)

    @inlinable
    public mutating func readLengthPrefixedArray<T: BebopScalar>(of type: T.Type) throws -> [T] {
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        let count = Int(wireCount)
        return try readArray(count, of: type)
    }

    @inlinable @inline(__always)
    public mutating func readArrayLength() throws -> UInt32 {
        try readUInt32()
    }

    @inlinable @inline(__always)
    public mutating func readMapLength() throws -> UInt32 {
        try readUInt32()
    }

    // MARK: - Message helpers

    /// Reads an indexed message and exposes its fields only for the duration of `body`.
    ///
    /// The field accessor is non-escaping, so no pointer into the reader's borrowed
    /// input can outlive the call.
    public mutating func readMessage<Result>(
        _ body: (
            _ withField: (
                _ tag: UInt8,
                _ decode: (inout BebopReader) throws -> Void
            ) throws -> Void
        ) throws -> Result
    ) throws -> Result {
        let bytes = UnsafeRawBufferPointer(start: base + offset, count: remaining)
        let index = try parseMessageIndex(bytes)
        advance(by: index.fields.payload.upperBound)
        return try body { tag, decode in
            guard let rank = messageFieldRank(tag: tag, index: index, bytes: bytes) else {
                return
            }
            let range = messageFieldRange(rank: rank, index: index, bytes: bytes)
            let field = UnsafeRawBufferPointer(
                start: bytes.baseAddress! + range.lowerBound,
                count: range.count
            )
            var reader = BebopReader(data: field, limits: decodeLimits, depth: depth)
            try decode(&reader)
            guard reader.position == field.count else {
                throw BebopDecodingError.trailingData
            }
        }
    }

    /// Decodes a nested generated record while enforcing the configured depth limit.
    @inlinable
    public mutating func readNested<Value>(
        _ decode: (inout BebopReader) throws -> Value
    ) throws -> Value {
        guard depth < decodeLimits.maxDepth else {
            throw BebopDecodingError.limitExceeded
        }
        var nested = BebopReader(
            data: UnsafeRawBufferPointer(start: base, count: end),
            limits: decodeLimits,
            depth: depth + 1
        )
        nested.offset = offset
        nested.limit = limit
        nested.limitStack = limitStack
        let value = try decode(&nested)
        offset = nested.offset
        limit = nested.limit
        limitStack = nested.limitStack
        return value
    }

    /// Begins a non-indexed, length-prefixed value and constrains reads to its body.
    @inlinable @inline(__always)
    public mutating func beginLengthPrefixedValue() throws -> UInt32 {
        let length = try readUInt32()
        let byteCount = Int(length)
        guard byteCount > 0 else {
            throw BebopDecodingError.unexpectedEndOfData
        }
        try ensureBytes(byteCount)
        limitStack.append(limit)
        limit = offset + byteCount
        return length
    }

    /// Advance the read cursor by `count` bytes, skipping over unknown data.
    @inlinable @inline(__always)
    public mutating func skip(_ count: Int) throws {
        try ensureBytes(count)
        advance(by: count)
    }
}
