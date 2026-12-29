public struct Frame: Sendable {
    public static let headerSize = 9
    static let knownFlags: FrameFlags = [.endStream, .error, .compressed, .trailer, .cursor, .call, .cancel]

    public let header: FrameHeader
    public let payload: [UInt8]
    public let cursor: UInt64?

    public init(header: FrameHeader, payload: [UInt8], cursor: UInt64? = nil) {
        precondition(
            header.flags.subtracting(Self.knownFlags).isEmpty, "invalid frame flags")
        precondition(
            header.flags.contains(.cursor) == (cursor != nil), "CURSOR flag requires a cursor")
        precondition(
            UInt64(header.length) == UInt64(payload.count),
            "frame header length does not match payload size")
        Self.assertValidFlags(header.flags)
        precondition(
            !header.flags.contains(.cancel) || payload.isEmpty,
            "CANCEL frame must have an empty payload")
        self.header = header
        self.payload = payload
        self.cursor = cursor
    }

    public init(payload: [UInt8], flags: FrameFlags, streamId: UInt32 = 0, cursor: UInt64? = nil) {
        precondition(UInt64(payload.count) <= UInt64(UInt32.max), "frame payload exceeds uint32 length")
        precondition(flags.subtracting(Self.knownFlags).isEmpty, "invalid frame flags")
        precondition(cursor != nil || !flags.contains(.cursor), "CURSOR flag requires a cursor")
        var resolvedFlags = flags
        if cursor != nil {
            resolvedFlags.insert(.cursor)
        }
        Self.assertValidFlags(resolvedFlags)
        precondition(
            !resolvedFlags.contains(.cancel) || payload.isEmpty,
            "CANCEL frame must have an empty payload")
        header = FrameHeader(
            length: UInt32(payload.count),
            flags: resolvedFlags,
            streamId: streamId
        )
        self.payload = payload
        self.cursor = cursor
    }

    public var isEndStream: Bool { header.flags.contains(.endStream) }
    public var isError: Bool { header.flags.contains(.error) }
    public var isTrailer: Bool { header.flags.contains(.trailer) }
    public var isCursor: Bool { header.flags.contains(.cursor) }
    public var isCall: Bool { header.flags.contains(.call) }
    public var isCancel: Bool { header.flags.contains(.cancel) }

    public static func decode(from bytes: [UInt8]) throws -> Frame {
        guard bytes.count >= headerSize else {
            throw BebopRpcError(
                code: .invalidArgument, detail: "frame too short: \(bytes.count) bytes")
        }
        let header = try bytes.withUnsafeBufferPointer { buf in
            var reader = BebopReader(data: UnsafeRawBufferPointer(buf))
            return try FrameHeader.decode(from: &reader)
        }
        try validate(header)
        let payloadStart = headerSize
        guard let payloadLength = Int(exactly: header.length) else {
            throw BebopRpcError(code: .resourceExhausted, detail: "frame payload too large")
        }
        let payloadEnd = payloadStart + payloadLength
        let totalNeeded = header.flags.contains(.cursor) ? payloadEnd + 8 : payloadEnd
        guard bytes.count == totalNeeded else {
            throw BebopRpcError(
                code: .invalidArgument,
                detail: "frame length mismatch: need \(totalNeeded) bytes, got \(bytes.count)"
            )
        }
        let payload = Array(bytes[payloadStart..<payloadEnd])
        var cursor: UInt64?
        if header.flags.contains(.cursor) {
            cursor = bytes.withUnsafeBufferPointer {
                UInt64(
                    littleEndian: UnsafeRawBufferPointer($0).loadUnaligned(
                        fromByteOffset: payloadEnd, as: UInt64.self
                    ))
            }
        }
        let normalizedHeader = FrameHeader(
            length: header.length,
            flags: header.flags.intersection(Self.knownFlags),
            streamId: header.streamId
        )
        return Frame(header: normalizedHeader, payload: payload, cursor: cursor)
    }

    private static func assertValidFlags(_ flags: FrameFlags) {
        precondition(
            !flags.contains(.call) || flags == .call,
            "CALL flag cannot be combined with other frame flags")
        precondition(
            !flags.contains(.cancel) || flags == .cancel,
            "CANCEL flag cannot be combined with other frame flags")
        precondition(!flags.contains(.error) || flags.contains(.endStream), "ERROR frame must end stream")
        precondition(!flags.contains(.trailer) || flags.contains(.endStream), "TRAILER frame must end stream")
        precondition(
            !(flags.contains(.error) && flags.contains(.trailer)),
            "ERROR and TRAILER cannot both be set")
    }

    static func validate(_ header: FrameHeader) throws {
        try validate(header.flags)
        if header.flags.contains(.cancel) && header.length != 0 {
            throw BebopRpcError(
                code: .invalidArgument, detail: "CANCEL frame must have an empty payload")
        }
    }

    static func validate(_ flags: FrameFlags) throws {
        let known = flags.intersection(Self.knownFlags)
        if known.contains(.call) && known != .call {
            throw BebopRpcError(
                code: .invalidArgument, detail: "CALL flag cannot be combined with other frame flags")
        }
        if known.contains(.cancel) && known != .cancel {
            throw BebopRpcError(
                code: .invalidArgument, detail: "CANCEL flag cannot be combined with other frame flags")
        }
        if known.contains(.error) && !known.contains(.endStream) {
            throw BebopRpcError(code: .invalidArgument, detail: "ERROR frame must end stream")
        }
        if known.contains(.trailer) && !known.contains(.endStream) {
            throw BebopRpcError(code: .invalidArgument, detail: "TRAILER frame must end stream")
        }
        if known.contains(.error) && known.contains(.trailer) {
            throw BebopRpcError(
                code: .invalidArgument, detail: "ERROR and TRAILER cannot both be set")
        }
    }

    public func encode() -> [UInt8] {
        let cursorSize = cursor != nil ? 8 : 0
        var writer = BebopWriter(capacity: Self.headerSize + payload.count + cursorSize)
        header.encode(to: &writer)
        writer.writeBytes(payload)
        if let cursor {
            writer.writeUInt64(cursor)
        }
        return writer.toBytes()
    }
}
