#if canImport(Darwin)
    import Darwin
#elseif canImport(ucrt)
    import ucrt
#elseif canImport(Bionic)
    import Bionic
#elseif os(WASI)
    import WASILibc
#elseif canImport(Musl)
    import Musl
#elseif canImport(Glibc)
    import Glibc
#elseif canImport(Android)
    import Android
#endif

/// Write Bebop wire-format data into a growable byte buffer.
///
/// All multi-byte values are written little-endian. The writer owns its
/// backing allocation and frees it on `deinit` (non-copyable).
///
///     var writer = BebopWriter()
///     writer.writeUInt32(42)
///     writer.writeString("hello")
///     let bytes = writer.toBytes()
public struct BebopWriter: ~Copyable, @unchecked Sendable {
    @usableFromInline var storage: UnsafeMutableRawPointer
    @usableFromInline var _count: Int
    @usableFromInline var capacity: Int

    /// Create a writer with the given initial buffer capacity in bytes.
    public init(capacity: Int = 256) {
        let cap = max(capacity, 64)
        guard let ptr = malloc(cap) else {
            preconditionFailure("BebopWriter: failed to allocate \(cap) bytes")
        }
        storage = ptr
        _count = 0
        self.capacity = cap
    }

    deinit {
        free(storage)
    }

    /// The number of bytes written so far.
    public var count: Int { _count }

    @usableFromInline
    mutating func grow(to minCapacity: Int) {
        precondition(minCapacity >= 0, "BebopWriter capacity overflow")
        var newCapacity = capacity
        while newCapacity < minCapacity {
            if newCapacity > Int.max / 2 {
                newCapacity = minCapacity
                break
            }
            newCapacity *= 2
        }
        guard let newStorage = realloc(storage, newCapacity) else {
            preconditionFailure("BebopWriter: failed to reallocate \(newCapacity) bytes")
        }
        storage = newStorage
        capacity = newCapacity
    }

    @inlinable @inline(__always)
    mutating func ensureCapacity(for additional: Int) {
        let maximumSize = Int(clamping: UInt32.max)
        precondition(additional >= 0 && additional <= maximumSize &- _count,
                     "BebopWriter size overflow")
        let required = _count &+ additional
        if _slowPath(required > capacity) {
            grow(to: required)
        }
    }

    /// Copy the written data into a new `[UInt8]`.
    public func toBytes() -> [UInt8] {
        let len = _count
        let ptr = storage
        return [UInt8](unsafeUninitializedCapacity: len) { buffer, initializedCount in
            if len > 0 {
                UnsafeMutableRawPointer(buffer.baseAddress!)
                    .copyMemory(from: ptr, byteCount: len)
            }
            initializedCount = len
        }
    }

    /// Access the written bytes as a raw buffer pointer for zero-copy reads.
    public func withUnsafeBytes<T>(_ body: (UnsafeRawBufferPointer) throws -> T) rethrows -> T {
        try body(UnsafeRawBufferPointer(start: storage, count: _count))
    }

    // MARK: - Primitives

    @inlinable @inline(__always)
    public mutating func writeBool(_ value: Bool) {
        ensureCapacity(for: 1)
        storage.storeBytes(of: value ? 1 : 0 as UInt8, toByteOffset: _count, as: UInt8.self)
        _count &+= 1
    }

    @inlinable @inline(__always)
    public mutating func writeByte(_ value: UInt8) {
        ensureCapacity(for: 1)
        storage.storeBytes(of: value, toByteOffset: _count, as: UInt8.self)
        _count &+= 1
    }

    @inlinable @inline(__always)
    public mutating func writeUInt8(_ value: UInt8) {
        writeByte(value)
    }

    @inlinable @inline(__always)
    public mutating func writeInt8(_ value: Int8) {
        ensureCapacity(for: 1)
        storage.storeBytes(of: value, toByteOffset: _count, as: Int8.self)
        _count &+= 1
    }

    @inlinable @inline(__always)
    public mutating func writeUInt16(_ value: UInt16) {
        ensureCapacity(for: 2)
        storage.storeBytes(of: value.littleEndian, toByteOffset: _count, as: UInt16.self)
        _count &+= 2
    }

    @inlinable @inline(__always)
    public mutating func writeInt16(_ value: Int16) {
        ensureCapacity(for: 2)
        storage.storeBytes(of: value.littleEndian, toByteOffset: _count, as: Int16.self)
        _count &+= 2
    }

    @inlinable @inline(__always)
    public mutating func writeUInt32(_ value: UInt32) {
        ensureCapacity(for: 4)
        storage.storeBytes(of: value.littleEndian, toByteOffset: _count, as: UInt32.self)
        _count &+= 4
    }

    @inlinable @inline(__always)
    public mutating func writeInt32(_ value: Int32) {
        ensureCapacity(for: 4)
        storage.storeBytes(of: value.littleEndian, toByteOffset: _count, as: Int32.self)
        _count &+= 4
    }

    @inlinable @inline(__always)
    public mutating func writeUInt64(_ value: UInt64) {
        ensureCapacity(for: 8)
        storage.storeBytes(of: value.littleEndian, toByteOffset: _count, as: UInt64.self)
        _count &+= 8
    }

    @inlinable @inline(__always)
    public mutating func writeInt64(_ value: Int64) {
        ensureCapacity(for: 8)
        storage.storeBytes(of: value.littleEndian, toByteOffset: _count, as: Int64.self)
        _count &+= 8
    }

    @inlinable
    public mutating func writeUInt128(_ value: UInt128) {
        ensureCapacity(for: 16)
        let low = UInt64(truncatingIfNeeded: value)
        let high = UInt64(truncatingIfNeeded: value &>> 64)
        storage.storeBytes(of: low.littleEndian, toByteOffset: _count, as: UInt64.self)
        storage.storeBytes(of: high.littleEndian, toByteOffset: _count &+ 8, as: UInt64.self)
        _count &+= 16
    }

    @inlinable
    public mutating func writeInt128(_ value: Int128) {
        ensureCapacity(for: 16)
        let uval = UInt128(bitPattern: value)
        let low = UInt64(truncatingIfNeeded: uval)
        let high = UInt64(truncatingIfNeeded: uval &>> 64)
        storage.storeBytes(of: low.littleEndian, toByteOffset: _count, as: UInt64.self)
        storage.storeBytes(of: high.littleEndian, toByteOffset: _count &+ 8, as: UInt64.self)
        _count &+= 16
    }

    #if !os(macOS) || arch(arm64)
    @inlinable @inline(__always)
    public mutating func writeFloat16(_ value: Float16) {
        writeUInt16(value.bitPattern)
    }
    #endif

    @inlinable @inline(__always)
    public mutating func writeFloat32(_ value: Float) {
        writeUInt32(value.bitPattern)
    }

    @inlinable @inline(__always)
    public mutating func writeFloat64(_ value: Double) {
        writeUInt64(value.bitPattern)
    }

    @inlinable @inline(__always)
    public mutating func writeBFloat16(_ value: BFloat16) {
        writeUInt16(value.bitPattern)
    }

    // MARK: - String

    @inlinable
    public mutating func writeString(_ value: String, bounded: Bool = false) {
        var value = value
        value.withUTF8 { utf8 in
            let length = utf8.count
            if !bounded {
                writeUInt32(UInt32(length))
            }
            ensureCapacity(for: length + 1)
            if length > 0 {
                (storage + _count).copyMemory(
                    from: UnsafeRawPointer(utf8.baseAddress!), byteCount: length
                )
            }
            _count += length
            storage.storeBytes(of: 0 as UInt8, toByteOffset: _count, as: UInt8.self)
            _count += 1
        }
    }

    // MARK: - UUID

    @inlinable
    public mutating func writeUUID(_ value: BebopUUID) {
        ensureCapacity(for: 16)
        Swift.withUnsafeBytes(of: value) { src in
            (storage + _count).copyMemory(from: src.baseAddress!, byteCount: 16)
        }
        _count &+= 16
    }

    // MARK: - Timestamp & Duration

    @inlinable
    public mutating func writeTimestamp(_ value: BebopTimestamp) {
        ensureCapacity(for: 16)
        storage.storeBytes(
            of: value.seconds.littleEndian, toByteOffset: _count, as: Int64.self
        )
        storage.storeBytes(
            of: value.nanoseconds.littleEndian, toByteOffset: _count &+ 8, as: Int32.self
        )
        storage.storeBytes(
            of: value.offsetMs.littleEndian, toByteOffset: _count &+ 12, as: Int32.self
        )
        _count &+= 16
    }

    @inlinable
    public mutating func writeDuration(_ value: Duration) {
        let (seconds, attoseconds) = value.components
        ensureCapacity(for: 12)
        storage.storeBytes(
            of: seconds.littleEndian, toByteOffset: _count, as: Int64.self
        )
        storage.storeBytes(
            of: Int32(attoseconds / 1_000_000_000).littleEndian,
            toByteOffset: _count &+ 8,
            as: Int32.self
        )
        _count &+= 12
    }

    // MARK: - InlineArray

    /// Bulk-write a fixed-size `InlineArray` of `BebopScalar` elements via memcpy.
    @inlinable
    public mutating func writeInlineArray< let N: Int, T: BebopScalar > (
        _ array: InlineArray<N, T>
    ) {
        let (byteCount, overflow) = N.multipliedReportingOverflow(by: MemoryLayout<T>.stride)
        precondition(!overflow, "fixed array byte count overflow")
        guard byteCount > 0 else { return }
        ensureCapacity(for: byteCount)
        withUnsafePointer(to: array) { ptr in
            (storage + _count).copyMemory(
                from: UnsafeRawPointer(ptr), byteCount: byteCount
            )
        }
        _count &+= byteCount
    }

    public mutating func writeFixedInlineArray<let N: Int, T>(
        _ array: borrowing InlineArray<N, T>, variable: Bool,
        _ encode: (inout BebopWriter, T) -> Void
    ) {
        if variable, N != 0 {
            let table = beginBoundaries(count: N)
            for index in 0..<N {
                encode(&self, array[index])
                markBoundary(index + 1, in: table)
            }
            endBoundaries(table)
        } else {
            for index in 0..<N {
                encode(&self, array[index])
            }
        }
    }

    // MARK: - Bulk

    @inlinable
    public mutating func writeBytes(_ bytes: [UInt8]) {
        bytes.withUnsafeBufferPointer { buf in
            writeBytes(UnsafeRawBufferPointer(buf))
        }
    }

    /// Copies a contiguous raw buffer directly into the writer.
    @inlinable
    public mutating func writeBytes(_ bytes: UnsafeRawBufferPointer) {
        guard !bytes.isEmpty else { return }
        ensureCapacity(for: bytes.count)
        (storage + _count).copyMemory(from: bytes.baseAddress!, byteCount: bytes.count)
        _count &+= bytes.count
    }

    /// Bulk-write contiguous scalars via memcpy.
    ///
    /// Only valid for types whose in-memory layout matches the Bebop
    /// little-endian wire format (fixed-width integers and IEEE floats).
    @inlinable
    public mutating func writeArray<T: BebopScalar>(_ values: [T]) {
        let (byteCount, overflow) = values.count.multipliedReportingOverflow(
            by: MemoryLayout<T>.stride
        )
        precondition(!overflow, "array byte count overflow")
        guard byteCount > 0 else { return }
        ensureCapacity(for: byteCount)
        values.withUnsafeBufferPointer { buf in
            (storage + _count).copyMemory(
                from: UnsafeRawPointer(buf.baseAddress!), byteCount: byteCount
            )
        }
        _count &+= byteCount
    }

    @inlinable
    mutating func writeColumn(
        count: Int, variable: Bool, _ encode: (inout BebopWriter, Int) -> Void
    ) {
        if variable, count != 0 {
            let table = beginBoundaries(count: count)
            for index in 0..<count {
                encode(&self, index)
                markBoundary(index + 1, in: table)
            }
            endBoundaries(table)
        } else {
            for index in 0..<count {
                encode(&self, index)
            }
        }
    }

    @inlinable
    public mutating func writeDynamicArray<T>(
        _ values: [T], variable: Bool, _ encode: (inout BebopWriter, T) -> Void
    ) {
        writeUInt32(UInt32(values.count))
        if variable {
            writeColumn(count: values.count, variable: true) { writer, index in
                encode(&writer, values[index])
            }
        } else {
            for value in values {
                encode(&self, value)
            }
        }
    }

    public mutating func writeDynamicMap<K, V>(
        _ map: [K: V], variableKeys: Bool, variableValues: Bool,
        less: (K, K) -> Bool, key: (inout BebopWriter, K) -> Void,
        value: (inout BebopWriter, V) -> Void
    ) {
        writeUInt32(UInt32(map.count))
        let entries = map.sorted { less($0.key, $1.key) }
        writeColumn(count: entries.count, variable: variableKeys) { writer, index in
            key(&writer, entries[index].key)
        }
        writeColumn(count: entries.count, variable: variableValues) { writer, index in
            value(&writer, entries[index].value)
        }
    }

    @inlinable
    public mutating func writeLengthPrefixedArray(_ values: [some BebopScalar]) {
        precondition(values.count <= Int(UInt32.max), "array exceeds uint32 element count")
        writeUInt32(UInt32(values.count))
        writeArray(values)
    }

    // MARK: - Collection helpers (length prefix)

    @inlinable @inline(__always)
    public mutating func writeArrayLength(_ count: UInt32) {
        writeUInt32(count)
    }

    @inlinable @inline(__always)
    public mutating func writeMapLength(_ count: UInt32) {
        writeUInt32(count)
    }

    // MARK: - Message helpers

    /// The current number of encoded bytes.
    @inlinable @inline(__always)
    public var position: Int { _count }

    public mutating func beginMessage() {
        writeUInt32(0)
        writeUInt16(0)
    }

    public mutating func beginMessage<let N: Int>(
        tags: borrowing InlineArray<N, UInt8>, count: Int
    ) -> BebopBoundaryWriter {
        precondition(count >= 0 && count <= N)
        let values = tags.span
        let blocks = BebopMessageLayout.blockMask(tags: values, count: count)
        let position = beginLengthPrefixedValue()
        writeByte(UInt8(count))
        writeByte(blocks)
        var next = 0
        for block in UInt8(0)..<8 where blocks & (1 << block) != 0 {
            let first = block * 32 + 1
            let rank = next
            var mask: UInt32 = 0
            while next < count, Int(values[next]) < Int(first) + 32 {
                mask |= 1 << (values[next] - first)
                next += 1
            }
            writeByte(UInt8(rank))
            writeUInt32(mask)
        }
        return reserveBoundaries(count: count, sizePosition: position)
    }

    /// Begins a non-indexed, length-prefixed value and returns its reservation.
    @inlinable
    public mutating func beginLengthPrefixedValue() -> Int {
        ensureCapacity(for: 4)
        let pos = _count
        _count &+= 4
        return pos
    }

    /// Finishes the value begun at `position` and writes its body length.
    @inlinable
    public mutating func endLengthPrefixedValue(at position: Int) {
        precondition(_count - position - 4 <= Int(UInt32.max), "message exceeds uint32 length")
        let length = UInt32(_count - position - 4)
        storage.storeBytes(
            of: length.littleEndian, toByteOffset: position, as: UInt32.self
        )
    }

}
