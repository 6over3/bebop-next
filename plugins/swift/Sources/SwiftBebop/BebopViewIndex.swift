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

/// A record that can encode a separate view index with its payload.
public protocol BebopIndexedRecord: BebopRecord {
    static var viewIndexID: UInt128 { get }

    /// Writes a value and returns the offset of its index block.
    func _encode(
        to writer: inout BebopWriter,
        index: inout BebopWriter,
        state: inout BebopIndexEncoding
    ) throws -> UInt32
}

public extension BebopIndexedRecord {
    /// Appends the payload and index to two reusable writers.
    func encode(to writer: inout BebopWriter, index: inout BebopWriter) throws {
        var state = BebopIndexEncoding(payloadStart: writer.position, indexStart: index.position)
        do {
            index.writeUInt128(Self.viewIndexID)
            index.writeUInt32(0)
            index.writeUInt32(BebopIndexEncoding.none)
            index.writeUInt32(0)
            let root = try _encode(to: &writer, index: &index, state: &state)
            try state.finish(payload: writer.position, index: &index, root: root)
        } catch {
            writer._count = state.payloadStart
            index._count = state.indexStart
            throw error
        }
    }
}

public enum BebopIndexError: Error, Sendable {
    case sizeOverflow
    case malformedIndex
}

/// Lookup preparation on a record view.
public enum BebopMapLookup: Sendable {
    /// Build native lookup tables for all maps while opening the view.
    case hash
}

/// Index bytes accompanying a Bebop payload.
public struct BebopViewIndexInput: Sendable {
    public enum Validation: Sendable {
        case checked
        /// Use with immutable payload and index bytes from the same encode call.
        case trusted
    }
    let bytes: BebopView
    public let validation: Validation
    public init(_ bytes: BebopView, validation: Validation = .checked) {
        self.bytes = bytes
        self.validation = validation
    }

    public init(_ bytes: [UInt8], validation: Validation = .checked) {
        self.init(BebopView(bytes), validation: validation)
    }
}

/// Lookup geometry for a generated map with 32-bit integer keys.
public struct BebopIndexFences<Key: Sendable, Value: Sendable>: Sendable {
    @usableFromInline
    let stride: Int
    @usableFromInline
    let sign: UInt32
    @usableFromInline
    let rawKey: @Sendable (Key) -> UInt32
    @usableFromInline
    let scalar: (@Sendable (UnsafeRawBufferPointer, Int) -> Value)?

    public init(
        stride: Int, signed: Bool,
        key: @escaping @Sendable (Key) -> UInt32,
        scalar: (@Sendable (UnsafeRawBufferPointer, Int) -> Value)? = nil
    ) {
        precondition(stride >= 4, "BebopIndexFences stride must be at least 4")
        self.stride = stride
        self.sign = signed ? 0x8000_0000 : 0
        self.rawKey = key
        self.scalar = scalar
    }
}

/// Tracks sequential depth-first block traversal during `.checked` index validation.
/// Mutated exclusively on the single thread running `View.init`, then discarded on completion.
public final class _BebopIndexChecker: @unchecked Sendable {
    let bytesCount: Int
    let blockCount: UInt32
    var nextOffset: Int = 28
    var visitedBlocks: UInt32 = 0

    init(bytesCount: Int, blockCount: UInt32) {
        self.bytesCount = bytesCount
        self.blockCount = blockCount
    }

    func consumeBlock(at blockOffset: Int, byteLength: Int) throws {
        guard blockOffset == nextOffset,
              visitedBlocks < blockCount,
              byteLength >= 9,
              byteLength <= bytesCount - nextOffset
        else {
            throw BebopIndexError.malformedIndex
        }
        nextOffset += byteLength
        visitedBlocks += 1
    }

    public func finish() throws {
        guard visitedBlocks == blockCount, nextOffset == bytesCount else {
            throw BebopIndexError.malformedIndex
        }
    }
}

@usableFromInline
struct BebopIndexCursor: Sendable {
    @usableFromInline
    let bytes: BebopView
    let payloadBase: Int
    @usableFromInline
    let block: UInt32
    let validation: BebopViewIndexInput.Validation
    let mapLookups: BebopMapLookups?

    func validated() -> Self {
        Self(
            bytes: bytes, payloadBase: payloadBase, block: block,
            validation: .trusted, mapLookups: mapLookups
        )
    }

    static func open(
        _ input: BebopViewIndexInput, payload: BebopView, id: UInt128,
        mapLookups: BebopMapLookups?, expectsRoot: Bool = true
    ) throws -> (cursor: Self, checker: _BebopIndexChecker?)? {
        let bytes = input.bytes
        guard bytes.count >= 28, UInt64(bytes.count) <= UInt64(UInt32.max) else {
            throw BebopIndexError.malformedIndex
        }
        let header = bytes.withUnsafeBytes { raw in
            (
                UInt128(littleEndian: raw.loadUnaligned(as: UInt128.self)),
                UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: 16, as: UInt32.self)),
                UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: 20, as: UInt32.self)),
                UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: 24, as: UInt32.self))
            )
        }
        guard header.0 == id,
              header.1 != BebopIndexEncoding.none,
              UInt64(header.1) == UInt64(payload.count),
              UInt64(header.3) <= UInt64(bytes.count - 28) / 9
        else {
            throw BebopIndexError.malformedIndex
        }
        if !expectsRoot {
            guard header.2 == BebopIndexEncoding.none, header.3 == 0, bytes.count == 28 else {
                throw BebopIndexError.malformedIndex
            }
            return nil
        }
        guard header.2 == 28, header.3 != 0 else {
            throw BebopIndexError.malformedIndex
        }
        let checker = input.validation == .checked
            ? _BebopIndexChecker(bytesCount: bytes.count, blockCount: header.3)
            : nil
        let cursor = Self(
            bytes: bytes, payloadBase: payload.bounds.lowerBound, block: header.2,
            validation: input.validation, mapLookups: mapLookups
        )
        return (cursor, checker)
    }

    func table(
        count: Int, kind expected: BebopIndexEncoding.Kind? = nil,
        checker: _BebopIndexChecker? = nil
    ) throws -> BebopIndexTable {
        guard count >= 0, let start = Int(exactly: block), start >= 28, start <= bytes.count - 9 else {
            throw BebopIndexError.malformedIndex
        }
        return try bytes.withUnsafeBytes { raw in
            let rawSize = UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: start, as: UInt32.self))
            let tag = raw[start + 4]
            let rawEntries = UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: start + 5, as: UInt32.self))
            guard let kind = BebopIndexEncoding.Kind(rawValue: tag),
                  expected == nil || expected == kind,
                  rawSize >= 5,
                  UInt64(rawSize) <= UInt64(bytes.count - start - 4),
                  UInt64(rawEntries) == UInt64(count)
            else {
                throw BebopIndexError.malformedIndex
            }
            let (entriesBytes, overflow) = UInt64(count).multipliedReportingOverflow(by: UInt64(kind.width))
            guard !overflow, UInt64(rawSize) - 5 == entriesBytes else {
                throw BebopIndexError.malformedIndex
            }
            try checker?.consumeBlock(at: start, byteLength: Int(rawSize) + 4)
            return BebopIndexTable(cursor: self, rowCount: rawEntries, kind: kind)
        }
    }

    /// Resolves a message field's child cursor in a single `withUnsafeBytes` pass.
    func messageFieldChild(
        slot: Int, fields: Int, expectedOffset: Int
    ) throws -> BebopIndexCursor? {
        guard slot >= 0, slot < fields,
              let start = Int(exactly: block), start >= 28, start <= bytes.count - 9
        else {
            throw BebopIndexError.malformedIndex
        }
        let rowCount = fields + 1
        return try bytes.withUnsafeBytes { raw in
            let rawSize = UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: start, as: UInt32.self))
            let tag = raw[start + 4]
            let rawEntries = UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: start + 5, as: UInt32.self))
            let (entriesBytes, overflow) = UInt64(rowCount).multipliedReportingOverflow(by: 8)
            guard tag == BebopIndexEncoding.Kind.records.rawValue,
                  !overflow,
                  rawSize >= 5,
                  UInt64(rawSize) <= UInt64(bytes.count - start - 4),
                  UInt64(rawEntries) == UInt64(rowCount),
                  UInt64(rawSize) - 5 == entriesBytes
            else {
                throw BebopIndexError.malformedIndex
            }
            let rowPosition = start + 9 + slot * 8
            let offset = UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: rowPosition, as: UInt32.self))
            let delta = UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: rowPosition + 4, as: UInt32.self))
            guard UInt64(offset) == UInt64(expectedOffset) else {
                throw BebopIndexError.malformedIndex
            }
            return try resolveChild(at: rowPosition + 4, delta: delta)
        }
    }

    func resolveChild(at position: Int, delta: UInt32) throws -> BebopIndexCursor? {
        if delta == BebopIndexEncoding.none { return nil }
        guard delta != 0,
              let distance = Int(exactly: delta),
              distance <= bytes.count - 9 - position
        else {
            throw BebopIndexError.malformedIndex
        }
        let link = position + distance
        guard let blockOffset = UInt32(exactly: link) else {
            throw BebopIndexError.malformedIndex
        }
        return BebopIndexCursor(
            bytes: bytes, payloadBase: payloadBase, block: blockOffset,
            validation: validation, mapLookups: mapLookups
        )
    }
}

/// Offsets used by generated view readers.
public struct BebopIndexTable: Sendable {
    @usableFromInline
    let cursor: BebopIndexCursor
    let rowCount: UInt32
    let kind: BebopIndexEncoding.Kind

    public var _isChecked: Bool {
        cursor.validation == .checked
    }

    func validated() -> Self {
        Self(cursor: cursor.validated(), rowCount: rowCount, kind: kind)
    }

    func word(_ row: Int, member: Int = 0) -> UInt32 {
        precondition(row >= 0 && UInt64(row) < UInt64(rowCount), "BebopIndexTable row out of bounds")
        precondition(member >= 0 && member < kind.wordCount, "BebopIndexTable member out of bounds")
        let offset = Int(cursor.block) + 9 + row * kind.width + member * 4
        return cursor.bytes.withUnsafeBytes {
            UInt32(littleEndian: $0.loadUnaligned(fromByteOffset: offset, as: UInt32.self))
        }
    }

    func recordRow(_ row: Int) -> (offset: UInt32, childDelta: UInt32, linkPosition: Int) {
        precondition(kind == .records, "BebopIndexTable.recordRow requires records block")
        precondition(row >= 0 && UInt64(row) < UInt64(rowCount), "BebopIndexTable row out of bounds")
        let position = Int(cursor.block) + 9 + row * 8
        return cursor.bytes.withUnsafeBytes { bytes in
            (
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position, as: UInt32.self)),
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position + 4, as: UInt32.self)),
                position + 4
            )
        }
    }

    func recordBounds(_ row: Int) -> (start: UInt32, end: UInt32, childDelta: UInt32) {
        precondition(kind == .records, "BebopIndexTable.recordBounds requires records block")
        precondition(row >= 0 && UInt64(row) + 1 < UInt64(rowCount), "BebopIndexTable row bounds out of range")
        let position = Int(cursor.block) + 9 + row * 8
        return cursor.bytes.withUnsafeBytes { bytes in
            (
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position, as: UInt32.self)),
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position + 8, as: UInt32.self)),
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position + 4, as: UInt32.self))
            )
        }
    }

    func bounds(_ row: Int) -> (UInt32, UInt32) {
        precondition(row >= 0 && UInt64(row) + 1 < UInt64(rowCount), "BebopIndexTable row bounds out of range")
        let width = kind.width
        let offset = Int(cursor.block) + 9 + row * width
        return cursor.bytes.withUnsafeBytes { bytes in
            (
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: offset, as: UInt32.self)),
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: offset + width, as: UInt32.self))
            )
        }
    }

    func offset(_ view: BebopView) -> Int {
        view.bounds.lowerBound - cursor.payloadBase
    }

    func range(in view: BebopView, row: Int) throws -> BebopView {
        let (start, end) = bounds(row)
        return try range(in: view, from: start, to: end)
    }

    func entry(
        in view: BebopView, row: Int, fromMember member: Int = 0
    ) throws -> (bytes: BebopView, child: BebopIndexCursor?) {
        precondition(row >= 0 && UInt64(row) + 1 < UInt64(rowCount), "BebopIndexTable row out of bounds")
        precondition(member >= 0 && member < kind.wordCount, "BebopIndexTable member out of bounds")
        let width = kind.width
        let position = Int(cursor.block) + 9 + row * width
        let link = position + width - 4
        let hasLinks = kind == .records || kind == .mapEntries
        let (start, end, delta) = cursor.bytes.withUnsafeBytes { bytes in
            let start = UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position + member * 4, as: UInt32.self))
            let end = UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position + width, as: UInt32.self))
            var delta = BebopIndexEncoding.none
            if hasLinks {
                delta = UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: link, as: UInt32.self))
            }
            return (start, end, delta)
        }
        let bytes = try range(in: view, from: start, to: end)
        return (bytes, try cursor.resolveChild(at: link, delta: delta))
    }

    /// Reads `(start, valueStart, end, delta)` for a `.mapEntries` row in a single `withUnsafeBytes`.
    func mapEntry(
        in view: BebopView, row: Int
    ) throws -> (keyBytes: BebopView, valueBytes: BebopView, child: BebopIndexCursor?) {
        precondition(kind == .mapEntries, "BebopIndexTable.mapEntry requires mapEntries block")
        precondition(row >= 0 && UInt64(row) + 1 < UInt64(rowCount), "BebopIndexTable row out of bounds")
        let position = Int(cursor.block) + 9 + row * 12
        let link = position + 8
        let (start, valueStart, delta, end) = cursor.bytes.withUnsafeBytes { bytes in
            (
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position, as: UInt32.self)),
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position + 4, as: UInt32.self)),
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: link, as: UInt32.self)),
                UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: position + 12, as: UInt32.self))
            )
        }
        let keyBytes = try range(in: view, from: start, to: valueStart)
        let valueBytes = try range(in: view, from: valueStart, to: end)
        return (keyBytes, valueBytes, try cursor.resolveChild(at: link, delta: delta))
    }

    func range(
        in view: BebopView, from start: UInt32, to end: UInt32
    ) throws -> BebopView {
        let base = UInt64(offset(view))
        guard UInt64(start) >= base,
              end >= start,
              UInt64(end) - base <= UInt64(view.count)
        else {
            throw BebopIndexError.malformedIndex
        }
        let lower = Int(UInt64(start) - base)
        let upper = Int(UInt64(end) - base)
        return view.slice(lower..<upper)
    }
}

/// Index state shared by generated record encoders.
public struct BebopIndexEncoding {
    public static let none = UInt32.max

    public enum Kind: UInt8, Sendable {
        case offsets = 1
        case records = 2
        case mapEntries = 3
        case integerFences = 4

        @inlinable
        var width: Int {
            switch self {
            case .offsets, .integerFences: 4
            case .records: 8
            case .mapEntries: 12
            }
        }

        @inlinable
        var wordCount: Int {
            switch self {
            case .offsets, .integerFences: 1
            case .records: 2
            case .mapEntries: 3
            }
        }
    }

    public struct Block {
        public let offset: UInt32
        @usableFromInline let entries: Int
        @usableFromInline let width: Int
        @usableFromInline let count: Int

        @usableFromInline
        init(offset: UInt32, entries: Int, width: Int, count: Int) {
            self.offset = offset
            self.entries = entries
            self.width = width
            self.count = count
        }
    }

    @usableFromInline let payloadStart: Int
    @usableFromInline let indexStart: Int
    @usableFromInline var blockCount: UInt32 = 0

    @inlinable
    public func position(_ absolute: Int) throws -> UInt32 {
        let relative = absolute - payloadStart
        guard _fastPath(relative >= 0 && UInt64(relative) < UInt64(Self.none)) else {
            throw BebopIndexError.sizeOverflow
        }
        return UInt32(relative)
    }

    @inlinable
    public mutating func reserve(
        _ kind: Kind, count: Int, in index: inout BebopWriter
    ) throws -> Block {
        let start = index.position - indexStart
        let width = kind.width
        let overhead = 9
        guard start >= 0, count >= 0,
              UInt64(start) <= UInt64(Self.none) - UInt64(overhead),
              UInt64(count) <= (UInt64(Self.none) - UInt64(start) - UInt64(overhead)) / UInt64(width)
        else {
            throw BebopIndexError.sizeOverflow
        }
        let (bytes, overflow) = count.multipliedReportingOverflow(by: width)
        guard !overflow, bytes <= Int.max - overhead, index.position <= Int.max - (overhead + bytes) else {
            throw BebopIndexError.sizeOverflow
        }
        index.ensureCapacity(for: overhead + bytes)
        index.writeUInt32(UInt32(overhead + bytes - 4))
        index.writeByte(kind.rawValue)
        index.writeUInt32(UInt32(count))
        let entries = index.position
        if bytes != 0 {
            if kind == .records || kind == .mapEntries {
                UnsafeMutableRawBufferPointer(start: index.storage + entries, count: bytes)
                    .initializeMemory(as: UInt8.self, repeating: 0xff)
            }
            index._count += bytes
        }
        blockCount += 1
        return Block(offset: UInt32(start), entries: entries, width: width, count: count)
    }

    @inlinable
    public func record(
        _ block: Block, row: Int, offset: UInt32, child: UInt32, in index: inout BebopWriter
    ) {
        precondition(row >= 0 && row < block.count, "BebopIndexEncoding row out of bounds")
        let position = block.entries + row * block.width
        precondition(
            position >= indexStart && position <= index._count - block.width,
            "BebopIndexEncoding record out of bounds"
        )
        patch(offset, at: position, in: &index)
        if block.width == 8 {
            var delta = child
            if child != Self.none {
                let linkPosition = position + 4
                let relativePosition = UInt32(linkPosition - indexStart)
                precondition(child > relativePosition, "BebopIndexEncoding child must follow link position")
                delta -= relativePosition
            }
            patch(delta, at: position + 4, in: &index)
        }
    }

    @inlinable
    public func link(
        _ block: Block, row: Int, member: Int, child: UInt32, in index: inout BebopWriter
    ) {
        precondition(row >= 0 && row < block.count, "BebopIndexEncoding row out of bounds")
        precondition(member >= 0 && member < block.width / 4, "BebopIndexEncoding member out of bounds")
        let position = block.entries + row * block.width + member * 4
        precondition(position >= indexStart && position <= index._count - 4, "BebopIndexEncoding link out of bounds")
        var delta = child
        if child != Self.none {
            let relativePosition = UInt32(position - indexStart)
            precondition(child > relativePosition, "BebopIndexEncoding child must follow link position")
            delta -= relativePosition
        }
        patch(delta, at: position, in: &index)
    }

    @inlinable
    public func word(
        _ block: Block, row: Int, member: Int, value: UInt32, in index: inout BebopWriter
    ) {
        precondition(row >= 0 && row < block.count, "BebopIndexEncoding row out of bounds")
        precondition(member >= 0 && member < block.width / 4, "BebopIndexEncoding member out of bounds")
        let position = block.entries + row * block.width + member * 4
        precondition(position >= indexStart && position <= index._count - 4, "BebopIndexEncoding word out of bounds")
        patch(value, at: position, in: &index)
    }

    func finish(payload: Int, index: inout BebopWriter, root: UInt32) throws {
        precondition(indexStart >= 0 && indexStart <= index._count - 28, "BebopIndexEncoding header out of bounds")
        patch(try position(payload), at: indexStart + 16, in: &index)
        patch(root, at: indexStart + 20, in: &index)
        patch(blockCount, at: indexStart + 24, in: &index)
    }

    @inlinable
    @inline(__always)
    func patch(_ value: UInt32, at position: Int, in index: inout BebopWriter) {
        index.storage.storeBytes(of: value.littleEndian, toByteOffset: position, as: UInt32.self)
    }

    /// Visits map entries in wire key order, avoiding value copies for large value types.
    @inlinable
    public static func forEachSortedEntry<Key: Hashable, Value>(
        _ map: [Key: Value],
        orderedBy: (Key, Key) -> Bool,
        _ visit: (Int, (key: Key, value: Value)) throws -> Void
    ) rethrows {
        let count = map.count
        if MemoryLayout<Value>.stride <= 32 {
            if count > 3 {
                var entries = ContiguousArray<(key: Key, value: Value)>()
                entries.reserveCapacity(count)
                for entry in map {
                    entries.append(entry)
                }
                entries.sort { orderedBy($0.key, $1.key) }
                for row in 0..<entries.count {
                    try visit(row, entries[row])
                }
                return
            }
            var entries = map.makeIterator()
            guard var first = entries.next() else { return }
            guard var second = entries.next() else {
                try visit(0, first)
                return
            }
            if orderedBy(second.key, first.key) {
                swap(&first, &second)
            }
            if var third = entries.next() {
                if orderedBy(third.key, second.key) {
                    swap(&second, &third)
                    if orderedBy(second.key, first.key) {
                        swap(&first, &second)
                    }
                }
                try visit(0, first)
                try visit(1, second)
                try visit(2, third)
                return
            }
            try visit(0, first)
            try visit(1, second)
            return
        }
        if count > 3 {
            var order = ContiguousArray<(Key, Dictionary<Key, Value>.Index)>()
            order.reserveCapacity(count)
            var index = map.startIndex
            while index != map.endIndex {
                order.append((map[index].key, index))
                map.formIndex(after: &index)
            }
            order.sort { orderedBy($0.0, $1.0) }
            for row in 0..<order.count {
                try visit(row, map[order[row].1])
            }
            return
        }
        var i0 = map.startIndex
        guard i0 != map.endIndex else { return }
        var i1 = map.index(after: i0)
        guard i1 != map.endIndex else {
            try visit(0, map[i0])
            return
        }
        var i2 = map.index(after: i1)
        var k0 = map[i0].key
        var k1 = map[i1].key
        if orderedBy(k1, k0) {
            swap(&i0, &i1)
            swap(&k0, &k1)
        }
        if i2 != map.endIndex {
            var k2 = map[i2].key
            if orderedBy(k2, k1) {
                swap(&i1, &i2)
                swap(&k1, &k2)
                if orderedBy(k1, k0) {
                    swap(&i0, &i1)
                    swap(&k0, &k1)
                }
            }
            try visit(0, map[i0])
            try visit(1, map[i1])
            try visit(2, map[i2])
            return
        }
        try visit(0, map[i0])
        try visit(1, map[i1])
    }

    @inlinable
    public static func uuidLess(_ left: BebopUUID, _ right: BebopUUID) -> Bool {
        Swift.withUnsafeBytes(of: left.uuid) { a in
            Swift.withUnsafeBytes(of: right.uuid) { b in
                let a0 = UInt64(bigEndian: a.loadUnaligned(as: UInt64.self))
                let b0 = UInt64(bigEndian: b.loadUnaligned(as: UInt64.self))
                if a0 != b0 { return a0 < b0 }
                let a1 = UInt64(bigEndian: a.loadUnaligned(fromByteOffset: 8, as: UInt64.self))
                let b1 = UInt64(bigEndian: b.loadUnaligned(fromByteOffset: 8, as: UInt64.self))
                return a1 < b1
            }
        }
    }

    @inlinable
    @inline(__always)
    static func utf8Order(_ left: UnsafeRawBufferPointer, _ right: UnsafeRawBufferPointer) -> Int {
        let count = min(left.count, right.count)
        if count != 0 {
            let difference = memcmp(left.baseAddress!, right.baseAddress!, count)
            if difference != 0 { return Int(difference) }
        }
        return left.count - right.count
    }

    @inlinable
    public static func _utf8Less(_ left: String, _ right: String) -> Bool {
        let order = left.utf8.withContiguousStorageIfAvailable { a in
            right.utf8.withContiguousStorageIfAvailable { b in
                utf8Order(UnsafeRawBufferPointer(a), UnsafeRawBufferPointer(b)) < 0
            }
        }
        if case let .some(.some(result)) = order {
            return result
        }
        return left.utf8.lexicographicallyPrecedes(right.utf8)
    }
}
