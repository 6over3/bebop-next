struct ParsedMessageIndex: Sendable {
    let fields: BoundaryTable
    let blockMask: UInt8
}

func parseMessageIndex(
    _ bytes: UnsafeRawBufferPointer, validate: Bool = true
) throws -> ParsedMessageIndex {
    guard bytes.count >= 6 else { throw BebopDecodingError.malformedMessage }
    let size = Int(loadWireOffset(bytes, at: 0))
    let count = Int(bytes[4])
    let blockMask = bytes[5]
    let end = 6 + 5 * blockMask.nonzeroBitCount
    guard end <= bytes.count else { throw BebopDecodingError.malformedMessage }
    if validate {
        var rank = 0
        var entry = 6
        for block in 0..<8 where blockMask & (1 << block) != 0 {
            let mask = loadWireOffset(bytes, at: entry + 1)
            guard Int(bytes[entry]) == rank, mask != 0,
                  block != 7 || mask & 0x8000_0000 == 0 else {
                throw BebopDecodingError.malformedMessage
            }
            rank += mask.nonzeroBitCount
            entry += 5
        }
        guard rank == count else { throw BebopDecodingError.malformedMessage }
    }
    let fields = try BoundaryTable.read(bytes, count: count, ends: end, size: size, validate: validate)
    guard UInt64(fields.payload.upperBound) <= UInt64(UInt32.max) else {
        throw BebopDecodingError.limitExceeded
    }
    return ParsedMessageIndex(fields: fields, blockMask: blockMask)
}

@inline(__always)
func messageFieldRank(
    tag: UInt8, index: ParsedMessageIndex, bytes: UnsafeRawBufferPointer
) -> Int? {
    guard tag != 0 else { return nil }
    let block = UInt8(1) << ((tag - 1) >> 5)
    guard index.blockMask & block != 0 else { return nil }
    let preceding = (index.blockMask & (block - 1)).nonzeroBitCount
    let entry = 6 + 5 * preceding
    let mask = loadWireOffset(bytes, at: entry + 1)
    let bit = UInt32(1) << ((tag - 1) & 31)
    guard mask & bit != 0 else { return nil }
    return Int(bytes[entry]) + (mask & (bit - 1)).nonzeroBitCount
}

@inline(__always)
func messageFieldRange(
    rank: Int, index: ParsedMessageIndex, bytes: UnsafeRawBufferPointer
) -> Range<Int> {
    index.fields.slot(rank, in: bytes)
}

/// A validated, immutable, random-access view over an indexed Bebop message.
public struct BebopMessageView: Sendable {
    public let encoded: BebopView
    private let index: ParsedMessageIndex
    private let decodeLimits: BebopDecodeLimits
    private let depth: UInt16

    public init(
        _ encoded: BebopView,
        limits: BebopDecodeLimits = .default
    ) throws {
        try self.init(encoded, limits: limits, depth: 0)
    }

    @usableFromInline
    init(_ encoded: BebopView, limits: BebopDecodeLimits, depth: UInt16) throws {
        self.index = try encoded.withUnsafeBytes { try parseMessageIndex($0) }
        guard index.fields.payload.upperBound == encoded.count else {
            throw BebopDecodingError.trailingData
        }
        self.encoded = encoded
        decodeLimits = limits
        self.depth = depth
    }

    init(encoded: BebopView, index: ParsedMessageIndex, limits: BebopDecodeLimits, depth: UInt16) {
        self.encoded = encoded
        self.index = index
        decodeLimits = limits
        self.depth = depth
    }

    public init(
        _ bytes: [UInt8],
        limits: BebopDecodeLimits = .default
    ) throws {
        try self.init(BebopView(bytes), limits: limits)
    }

    public var limits: BebopDecodeLimits { decodeLimits }

    /// Returns the encoded value for `tag`, or `nil` when that field is absent.
    public func field(_ tag: UInt8) -> BebopView? {
        encoded.withUnsafeBytes { bytes in
            guard let rank = messageFieldRank(tag: tag, index: index, bytes: bytes) else { return nil }
            return encoded.slice(messageFieldRange(rank: rank, index: index, bytes: bytes))
        }
    }

    /// Decodes one known field while preserving the view's limits and ownership.
    public func decodeField<Value>(
        _ tag: UInt8, validate: Bool = true,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value? {
        guard let field = field(tag) else { return nil }
        var reader = BebopViewReader(field, limits: decodeLimits, depth: depth)
        reader.validates = validate
        let value = try decode(&reader)
        try reader.finish()
        return value
    }
}

public enum BebopMessageLayout {
    public static func encodedSize<let N: Int>(
        payloadSize: Int, tags: borrowing InlineArray<N, UInt8>, count: Int
    ) -> Int {
        precondition(count >= 0 && count <= N)
        let blocks = blockMask(tags: tags.span, count: count).nonzeroBitCount
        let size = 6 + 5 * blocks + 4 * max(0, count - 1) + payloadSize
        precondition(UInt64(size) <= UInt64(UInt32.max))
        return size
    }

    static func blockMask(tags: borrowing Span<UInt8>, count: Int) -> UInt8 {
        var mask: UInt8 = 0
        var previous: UInt8 = 0
        for index in 0..<count {
            let tag = tags[index]
            precondition(tag > previous)
            mask |= 1 << ((tag - 1) >> 5)
            previous = tag
        }
        return mask
    }
}
