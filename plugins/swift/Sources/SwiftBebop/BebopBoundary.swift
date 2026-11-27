@usableFromInline
struct BoundaryTable: Sendable {
    @usableFromInline
    let count: Int
    @usableFromInline
    let ends: Int
    @usableFromInline
    let payload: Range<Int>
    @usableFromInline
    let stride: Int?

    static func read(
        _ bytes: UnsafeRawBufferPointer, count: Int, ends: Int, size: Int,
        validate: Bool
    ) throws -> Self {
        let tableSize = max(0, count - 1) * 4
        guard count != 0 || size == 0,
              tableSize <= bytes.count - ends,
              size <= bytes.count - ends - tableSize else {
            throw BebopDecodingError.unexpectedEndOfData
        }
        if validate {
            var previous = 0
            for offset in Swift.stride(from: ends, to: ends + tableSize, by: 4) {
                let end = Int(loadWireOffset(bytes, at: offset))
                guard end >= previous, end <= size else {
                    throw BebopDecodingError.malformedMessage
                }
                previous = end
            }
        }
        let start = ends + tableSize
        return Self(count: count, ends: ends, payload: start..<(start + size), stride: nil)
    }

    @inlinable
    @inline(__always)
    func slot(_ index: Int, in bytes: UnsafeRawBufferPointer) -> Range<Int> {
        if let stride {
            return fixedSlot(index, stride: stride)
        }
        var start = payload.lowerBound
        var end = payload.upperBound
        if index > 0 {
            start += Int(loadWireOffset(bytes, at: ends + 4 * (index - 1)))
        }
        if index + 1 < count {
            end = payload.lowerBound + Int(loadWireOffset(bytes, at: ends + 4 * index))
        }
        return start..<end
    }
    @inlinable
    func slot(_ index: Int, in encoded: BebopView) -> Range<Int> {
        if let stride {
            return fixedSlot(index, stride: stride)
        }
        return encoded.withUnsafeBytes { slot(index, in: $0) }
    }

    @inlinable
    func fixedSlot(_ index: Int, stride: Int) -> Range<Int> {
        let start = payload.lowerBound + index * stride
        return start..<(start + stride)
    }
}

/// A scalar or string that can be used as a key in a Bebop map view.
public protocol BebopMapKey: Hashable, Sendable {
    /// The encoded size, or nil for variable-width keys.
    static var wireWidth: Int? { get }
    /// Reads one bounded key and optionally validates its contents.
    static func readMapKey(_ bytes: BebopView, validate: Bool) throws -> Self
    /// Compares one validated key slot to a lookup key using wire order.
    static func compareMapKey(_ bytes: UnsafeRawBufferPointer, to key: Self) -> Int
    /// Finds the rank of a key in a validated fixed-width column.
    static func findFixedMapKey(_ key: Self, in bytes: UnsafeRawBufferPointer) -> Int?
}

public extension BebopMapKey {
    static func findFixedMapKey(_ key: Self, in bytes: UnsafeRawBufferPointer) -> Int? {
        guard let width = wireWidth, width > 0 else { return nil }
        return searchMapKeys(count: bytes.count / width) { index in
            let start = index * width
            let slot = UnsafeRawBufferPointer(start: bytes.baseAddress! + start, count: width)
            return compareMapKey(slot, to: key)
        }
    }
}

public extension BebopMapKey where Self: FixedWidthInteger {
    static var wireWidth: Int? { MemoryLayout<Self>.size }

    static func readMapKey(_ bytes: BebopView, validate: Bool) throws -> Self {
        bytes.withUnsafeBytes { Self(littleEndian: $0.loadUnaligned(as: Self.self)) }
    }

    static func compareMapKey(_ bytes: UnsafeRawBufferPointer, to key: Self) -> Int {
        compareOrdered(Self(littleEndian: bytes.loadUnaligned(as: Self.self)), key)
    }

    @inlinable
    @inline(__always)
    static func findFixedMapKey(_ key: Self, in bytes: UnsafeRawBufferPointer) -> Int? {
        let width = MemoryLayout<Self>.size
        let count = bytes.count / width
        guard count > 0, let base = bytes.baseAddress else { return nil }
        var index = 0
        var length = count
        while length > 1 {
            let half = length >> 1
            let middle = index &+ half
            let candidate = Self(littleEndian: base.loadUnaligned(fromByteOffset: middle &* width, as: Self.self))
            if candidate <= key { index = middle }
            length &-= half
        }
        let candidate = Self(littleEndian: base.loadUnaligned(fromByteOffset: index &* width, as: Self.self))
        guard candidate == key else { return nil }
        return index
    }
}

extension UInt8: BebopMapKey {}
extension Int8: BebopMapKey {}
extension UInt16: BebopMapKey {}
extension Int16: BebopMapKey {}
extension UInt32: BebopMapKey {}
extension Int32: BebopMapKey {}
extension UInt64: BebopMapKey {}
extension Int64: BebopMapKey {}
extension UInt128: BebopMapKey {}
extension Int128: BebopMapKey {}

extension Bool: BebopMapKey {
    public static var wireWidth: Int? { 1 }

    public static func readMapKey(_ bytes: BebopView, validate: Bool) throws -> Self {
        bytes[0] != 0
    }

    public static func compareMapKey(_ bytes: UnsafeRawBufferPointer, to key: Self) -> Int {
        let candidate = bytes[0] != 0
        if candidate == key { return 0 }
        if candidate { return 1 }
        return -1
    }
}

extension BebopUUID: BebopMapKey {
    public static var wireWidth: Int? { 16 }

    public static func readMapKey(_ bytes: BebopView, validate: Bool) throws -> Self {
        bytes.withUnsafeBytes { $0.loadUnaligned(as: Self.self) }
    }

    public static func compareMapKey(_ bytes: UnsafeRawBufferPointer, to key: Self) -> Int {
        Swift.withUnsafeBytes(of: key.uuid) { compareMapBytes(bytes, $0) }
    }
}

extension BebopStringView: BebopMapKey {
    public static var wireWidth: Int? { nil }

    public static func readMapKey(_ bytes: BebopView, validate: Bool) throws -> Self {
        var reader = BebopViewReader(bytes)
        reader.validates = validate
        return try reader.readStringView(bounded: true)
    }

    public static func compareMapKey(_ bytes: UnsafeRawBufferPointer, to key: Self) -> Int {
        key.rawBytes.withUnsafeBytes { compareMapBytes(UnsafeRawBufferPointer(rebasing: bytes.dropLast()), $0) }
    }
}

@inline(__always)
private func compareOrdered<T: Comparable>(_ lhs: T, _ rhs: T) -> Int {
    if lhs < rhs { return -1 }
    if lhs > rhs { return 1 }
    return 0
}

@inline(__always)
func searchMapKeys(count: Int, _ compare: (Int) -> Int) -> Int? {
    var lower = 0
    var upper = count
    while lower < upper {
        let middle = lower &+ ((upper &- lower) >> 1)
        let order = compare(middle)
        if order < 0 {
            lower = middle &+ 1
        } else if order > 0 {
            upper = middle
        } else {
            return middle
        }
    }
    return nil
}

func compareMapBytes(_ lhs: UnsafeRawBufferPointer, _ rhs: UnsafeRawBufferPointer) -> Int {
    let common = min(lhs.count, rhs.count)
    var index = 0
    while index <= common - 8 {
        let left = UInt64(bigEndian: lhs.loadUnaligned(fromByteOffset: index, as: UInt64.self))
        let right = UInt64(bigEndian: rhs.loadUnaligned(fromByteOffset: index, as: UInt64.self))
        if left != right { return compareOrdered(left, right) }
        index &+= 8
    }
    while index < common {
        let difference = Int(lhs[index]) - Int(rhs[index])
        if difference != 0 { return difference }
        index &+= 1
    }
    return lhs.count - rhs.count
}

@inlinable
@inline(__always)
func loadWireOffset(_ bytes: UnsafeRawBufferPointer, at offset: Int) -> UInt32 {
    UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: offset, as: UInt32.self))
}

/// A reservation for an encoded boundary table.
public struct BebopBoundaryWriter {
    let sizePosition: Int
    let payload: Int
    let count: Int
}

extension BebopWriter {
    public mutating func beginBoundaries(count: Int) -> BebopBoundaryWriter {
        let start = beginLengthPrefixedValue()
        return reserveBoundaries(count: count, sizePosition: start)
    }

    mutating func reserveBoundaries(count: Int, sizePosition: Int) -> BebopBoundaryWriter {
        precondition(count >= 0 && UInt64(count) <= UInt64(UInt32.max))
        let size = 4 * max(0, count - 1)
        ensureCapacity(for: size)
        _count += size
        return BebopBoundaryWriter(sizePosition: sizePosition, payload: _count, count: count)
    }

    public mutating func markBoundary(_ completed: Int, in table: BebopBoundaryWriter) {
        guard completed > 0, completed < table.count else { return }
        let ends = table.payload - 4 * (table.count - 1)
        let size = UInt32(_count - table.payload)
        storage.storeBytes(
            of: size.littleEndian, toByteOffset: ends + 4 * (completed - 1), as: UInt32.self
        )
    }

    public mutating func endBoundaries(_ table: BebopBoundaryWriter) {
        let size = UInt32(_count - table.payload)
        storage.storeBytes(of: size.littleEndian, toByteOffset: table.sizePosition, as: UInt32.self)
    }
}

@inlinable
func checkedColumnSize(count: Int, stride: Int) throws -> Int {
    let (size, overflow) = count.multipliedReportingOverflow(by: stride)
    guard stride >= 0, !overflow else { throw BebopDecodingError.invalidLength }
    return size
}

func checkCollectionCount(_ count: Int, limits: BebopDecodeLimits) throws {
    guard count >= 0, UInt64(count) <= UInt64(limits.maxCollectionElements) else {
        throw BebopDecodingError.limitExceeded
    }
}

func structFieldRange(
    _ segment: Range<Int>, offset: Int?, trailing: Int, width: Int?
) throws -> Range<Int> {
    guard trailing <= segment.count else { throw BebopDecodingError.invalidLength }
    let available = segment.count - trailing
    let start = offset ?? (available - (width ?? 0))
    let length = width ?? (available - start)
    guard start >= 0, length >= 0, start <= available, length <= available - start else {
        throw BebopDecodingError.invalidLength
    }
    return (segment.lowerBound + start)..<(segment.lowerBound + start + length)
}

/// The field ranges of a variable-size encoded struct.
public struct BebopStructLayout {
    let table: BoundaryTable
}

extension BebopReader {
    mutating func readColumn(count: Int, stride: Int?) throws -> BoundaryTable {
        if let stride {
            let size = try checkedColumnSize(count: count, stride: stride)
            let start = offset
            try skip(size)
            return BoundaryTable(count: count, ends: 0, payload: start..<offset, stride: stride)
        }
        if count == 0 {
            return BoundaryTable(count: 0, ends: 0, payload: offset..<offset, stride: 0)
        }
        let size = Int(try readUInt32())
        let bytes = UnsafeRawBufferPointer(start: base, count: limit)
        let table = try BoundaryTable.read(bytes, count: count, ends: offset, size: size, validate: true)
        advance(by: table.payload.upperBound - offset)
        return table
    }

    func readSlot<T>(
        _ range: Range<Int>, _ decode: (inout BebopReader) throws -> T
    ) throws -> T {
        let data = UnsafeRawBufferPointer(start: base + range.lowerBound, count: range.count)
        var reader = BebopReader(data: data, limits: decodeLimits, depth: depth)
        let value = try decode(&reader)
        guard reader.remaining == 0 else { throw BebopDecodingError.trailingData }
        return value
    }

    func readSlot<T>(
        _ table: BoundaryTable, at index: Int, _ decode: (inout BebopReader) throws -> T
    ) throws -> T {
        let bytes = UnsafeRawBufferPointer(start: base, count: end)
        return try readSlot(table.slot(index, in: bytes), decode)
    }

    public mutating func readStructLayout(segments: Int) throws -> BebopStructLayout {
        BebopStructLayout(table: try readColumn(count: segments, stride: nil))
    }

    public func readStructField<T>(
        _ layout: BebopStructLayout, segment: Int, offset: Int?, trailing: Int, width: Int?,
        _ decode: (inout BebopReader) throws -> T
    ) throws -> T {
        let bytes = UnsafeRawBufferPointer(start: base, count: end)
        let range = try structFieldRange(
            layout.table.slot(segment, in: bytes), offset: offset, trailing: trailing, width: width
        )
        return try readSlot(range, decode)
    }
}

extension BebopViewReader {
    mutating func readColumn(count: Int, stride: Int?) throws -> BoundaryTable {
        if let stride {
            let size = try checkedColumnSize(count: count, stride: stride)
            let start = offset
            try ensureBytes(size)
            offset += size
            return BoundaryTable(count: count, ends: 0, payload: start..<offset, stride: stride)
        }
        if count == 0 {
            return BoundaryTable(count: 0, ends: 0, payload: offset..<offset, stride: 0)
        }
        let size = Int(try readUInt32())
        let table = try encoded.withUnsafeBytes {
            try BoundaryTable.read($0, count: count, ends: offset, size: size, validate: validates)
        }
        offset = table.payload.upperBound
        return table
    }

    @inlinable
    static func decodeSlot<T>(
        _ encoded: BebopView, limits: BebopDecodeLimits, depth: UInt16, validates: Bool,
        _ decode: (inout BebopViewReader) throws -> T
    ) throws -> T {
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.validates = validates
        let value = try decode(&reader)
        try reader.finish()
        return value
    }

    @inlinable
    func readSlot<T>(
        _ range: Range<Int>, _ decode: (inout BebopViewReader) throws -> T
    ) throws -> T {
        try Self.decodeSlot(encoded.slice(range), limits: decodeLimits, depth: depth, validates: validates, decode)
    }

    @inlinable
    func readSlot<T>(
        _ table: BoundaryTable, at index: Int, _ decode: (inout BebopViewReader) throws -> T
    ) throws -> T {
        let range = encoded.withUnsafeBytes { table.slot(index, in: $0) }
        return try readSlot(range, decode)
    }

    public mutating func readStructLayout(segments: Int) throws -> BebopStructLayout {
        BebopStructLayout(table: try readColumn(count: segments, stride: nil))
    }

    public func readStructField<T>(
        _ layout: BebopStructLayout, segment: Int, offset: Int?, trailing: Int, width: Int?,
        _ decode: (inout BebopViewReader) throws -> T
    ) throws -> T {
        let slot = encoded.withUnsafeBytes { layout.table.slot(segment, in: $0) }
        let range = try structFieldRange(slot, offset: offset, trailing: trailing, width: width)
        return try readSlot(range, decode)
    }
}

public enum BebopMapOrder {
    public static func less<Key: FixedWidthInteger>(_ lhs: Key, _ rhs: Key) -> Bool {
        lhs < rhs
    }

    public static func less(_ lhs: Bool, _ rhs: Bool) -> Bool {
        !lhs && rhs
    }

    public static func less(_ lhs: BebopUUID, _ rhs: BebopUUID) -> Bool {
        Swift.withUnsafeBytes(of: lhs.uuid) { left in
            Swift.withUnsafeBytes(of: rhs.uuid) { right in
                left.lexicographicallyPrecedes(right)
            }
        }
    }

    public static func less(_ lhs: String, _ rhs: String) -> Bool {
        lhs.utf8.lexicographicallyPrecedes(rhs.utf8)
    }

    public static func less(_ lhs: BebopStringView, _ rhs: BebopStringView) -> Bool {
        lhs.rawBytes.lexicographicallyPrecedes(rhs.rawBytes)
    }
}
