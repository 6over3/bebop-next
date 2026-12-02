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

/// Index bytes accompanying a Bebop payload.
public struct BebopViewIndexInput: Sendable {
    public enum Validation: Sendable {
        case checked
        /// Use with immutable payload and index bytes from the same encode call.
        case trusted
    }

    let bytes: BebopView
    let validation: Validation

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
        self.stride = stride
        self.sign = signed ? 0x8000_0000 : 0
        self.rawKey = key
        self.scalar = scalar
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

    func validated() -> Self {
        Self(bytes: bytes, payloadBase: payloadBase, block: block, validation: .trusted)
    }

    static func open(
        _ input: BebopViewIndexInput, payload: BebopView, id: UInt128
    ) throws -> Self? {
        let bytes = input.bytes
        guard bytes.count >= 28, bytes.count <= Int(UInt32.max) else {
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
        guard header.0 == id, header.1 == payload.count, header.3 <= (bytes.count - 28) / 9 else {
            throw BebopIndexError.malformedIndex
        }
        if header.2 == BebopIndexEncoding.none {
            guard header.3 == 0, bytes.count == 28 else {
                throw BebopIndexError.malformedIndex
            }
            return nil
        }
        guard header.2 == 28, header.3 != 0 else {
            throw BebopIndexError.malformedIndex
        }
        return Self(
            bytes: bytes, payloadBase: payload.bounds.lowerBound, block: header.2,
            validation: input.validation
        )
    }

    func table(count: Int, kind expected: BebopIndexEncoding.Kind? = nil) throws -> BebopIndexTable {
        let start = Int(block)
        guard start >= 28, start <= bytes.count - 9 else {
            throw BebopIndexError.malformedIndex
        }
        return try bytes.withUnsafeBytes { raw in
            let size = Int(UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: start, as: UInt32.self)))
            let tag = raw[start + 4]
            let entries = Int(UInt32(littleEndian: raw.loadUnaligned(fromByteOffset: start + 5, as: UInt32.self)))
            guard let kind = BebopIndexEncoding.Kind(rawValue: tag),
                  expected == nil || expected == kind,
                  size >= 5, size <= bytes.count - start - 4,
                  entries == count, count <= (size - 5) / kind.width
            else {
                throw BebopIndexError.malformedIndex
            }
            let body = 5 + count * kind.width
            if size != body {
                throw BebopIndexError.malformedIndex
            }
            return BebopIndexTable(cursor: self, kind: kind)
        }
    }
}

/// Offsets used by generated view readers.
public struct BebopIndexTable: Sendable {
    @usableFromInline
    let cursor: BebopIndexCursor
    let kind: BebopIndexEncoding.Kind

    func validated() -> Self {
        Self(cursor: cursor.validated(), kind: kind)
    }

    func word(_ row: Int, member: Int = 0) -> UInt32 {
        let offset = Int(cursor.block) + 9 + row * kind.width + member * 4
        return cursor.bytes.withUnsafeBytes {
            UInt32(littleEndian: $0.loadUnaligned(fromByteOffset: offset, as: UInt32.self))
        }
    }

    func child(_ row: Int) throws -> BebopIndexCursor? {
        guard kind != .offsets else { return nil }
        let member = kind == .mapEntries ? 2 : 1
        let delta = word(row, member: member)
        if delta == BebopIndexEncoding.none { return nil }
        let link = Int(cursor.block) + 9 + row * kind.width + member * 4 + Int(delta)
        guard delta != 0, link <= cursor.bytes.count - 9 else {
            throw BebopIndexError.malformedIndex
        }
        return BebopIndexCursor(
            bytes: cursor.bytes, payloadBase: cursor.payloadBase, block: UInt32(link),
            validation: cursor.validation
        )
    }

    func offset(_ view: BebopView) -> Int {
        view.bounds.lowerBound - cursor.payloadBase
    }

    func range(
        in view: BebopView, from start: UInt32, to end: UInt32
    ) throws -> BebopView {
        let base = offset(view)
        let lower = Int(start) - base
        let upper = Int(end) - base
        guard lower >= 0, upper >= lower, upper <= view.count else {
            throw BebopIndexError.malformedIndex
        }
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

        var width: Int {
            switch self {
            case .offsets, .integerFences: 4
            case .records: 8
            case .mapEntries: 12
            }
        }

    }

    public struct Block {
        public let offset: UInt32
        let entries: Int
        let width: Int
    }

    let payloadStart: Int
    let indexStart: Int
    var blockCount: UInt32 = 0

    public func position(_ absolute: Int) throws -> UInt32 {
        let relative = absolute - payloadStart
        guard relative >= 0, relative < Int(Self.none) else {
            throw BebopIndexError.sizeOverflow
        }
        return UInt32(relative)
    }

    public mutating func reserve(
        _ kind: Kind, count: Int, in index: inout BebopWriter
    ) throws -> Block {
        let start = index.position - indexStart
        let width = kind.width
        let overhead = 9
        guard start <= Int(Self.none) - overhead, count >= 0,
              count <= (Int(Self.none) - start - overhead) / width
        else {
            throw BebopIndexError.sizeOverflow
        }
        let bytes = count * width
        index.ensureCapacity(for: overhead + bytes)
        index.writeUInt32(UInt32(overhead + bytes - 4))
        index.writeByte(kind.rawValue)
        index.writeUInt32(UInt32(count))
        let entries = index.position
        if bytes != 0 {
            UnsafeMutableRawBufferPointer(start: index.storage + entries, count: bytes)
                .initializeMemory(as: UInt8.self, repeating: 0xff)
            index._count += bytes
        }
        blockCount += 1
        return Block(offset: UInt32(start), entries: entries, width: width)
    }

    public func record(
        _ block: Block, row: Int, offset: UInt32, child: UInt32, in index: inout BebopWriter
    ) {
        word(block, row: row, member: 0, value: offset, in: &index)
        if block.width == 8 {
            link(block, row: row, member: 1, child: child, in: &index)
        }
    }

    public func link(
        _ block: Block, row: Int, member: Int, child: UInt32, in index: inout BebopWriter
    ) {
        let position = block.entries + row * block.width + member * 4
        var delta = child
        if child != Self.none {
            delta -= UInt32(position - indexStart)
        }
        patch(delta, at: position, in: &index)
    }

    public func word(
        _ block: Block, row: Int, member: Int, value: UInt32, in index: inout BebopWriter
    ) {
        patch(value, at: block.entries + row * block.width + member * 4, in: &index)
    }

    func finish(payload: Int, index: inout BebopWriter, root: UInt32) throws {
        patch(try position(payload), at: indexStart + 16, in: &index)
        patch(root, at: indexStart + 20, in: &index)
        patch(blockCount, at: indexStart + 24, in: &index)
    }

    private func patch(_ value: UInt32, at position: Int, in index: inout BebopWriter) {
        index.storage.storeBytes(of: value.littleEndian, toByteOffset: position, as: UInt32.self)
    }

    public static func uuidLess(_ left: BebopUUID, _ right: BebopUUID) -> Bool {
        Swift.withUnsafeBytes(of: left.uuid) { a in
            Swift.withUnsafeBytes(of: right.uuid) { b in
                a.lexicographicallyPrecedes(b)
            }
        }
    }
}
