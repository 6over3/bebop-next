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
    var indexCursor: BebopIndexCursor?
    var validateStrings = true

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
        _ encoded: BebopView, index: BebopViewIndexInput, schemaID: UInt128,
        limits: BebopDecodeLimits = .default
    ) throws {
        self.init(encoded, limits: limits, depth: 0)
        indexCursor = try BebopIndexCursor.open(index, payload: encoded, id: schemaID)
        validateStrings = index.validation == .checked
    }

    public func recordIndex(fields: Int) throws -> BebopIndexTable? {
        try indexCursor?.table(count: fields + 1, kind: .records)
    }

    public mutating func readIndexedField<Value>(
        _ row: Int, offsets: BebopIndexTable?,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        guard let table = offsets else { return try decode(&self) }
        let start = table.word(row)
        let end = table.word(row + 1)
        guard Int(start) == table.offset(encoded) + offset else {
            throw BebopIndexError.malformedIndex
        }
        let bytes = try table.range(in: encoded, from: start, to: end)
        let child = try table.child(row)
        offset += bytes.count
        return try Self.decodeIndexed(bytes, cursor: child, limits: decodeLimits, depth: depth,
            validateStrings: validateStrings, decode)
    }

    static func decodeIndexed<Value>(
        _ bytes: BebopView, cursor: BebopIndexCursor?, limits: BebopDecodeLimits, depth: UInt16,
        validateStrings: Bool = true,
        _ decode: (inout BebopViewReader) throws -> Value
    ) throws -> Value {
        var reader = BebopViewReader(bytes, limits: limits, depth: depth)
        reader.indexCursor = cursor
        reader.validateStrings = validateStrings
        let value = try decode(&reader)
        try reader.finish()
        return value
    }

    private mutating func indexCollection(
        count: Int, kind: BebopIndexEncoding.Kind? = nil
    ) throws -> BebopIndexTable? {
        guard let indexCursor else { return nil }
        let table = try indexCursor.table(count: count + 1, kind: kind)
        if kind == nil, table.kind != .offsets, table.kind != .records {
            throw BebopIndexError.malformedIndex
        }
        let start = table.word(0)
        let end = table.word(count)
        guard Int(start) == table.offset(encoded) + offset, end >= start else {
            throw BebopIndexError.malformedIndex
        }
        let length = Int(end - start)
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
        let length = Int(try readUInt32())
        guard length >= 0, length < remaining else { throw BebopDecodingError.unexpectedEndOfData }
        let content = encoded.slice(offset..<(offset + length))
        guard encoded[offset + length] == 0 else {
            throw BebopDecodingError.invalidStringTerminator
        }
        let valid = !validateStrings || content.withUnsafeBytes { bytes in
            let codeUnits = bytes.bindMemory(to: UInt8.self)
            return (try? UTF8Span(validating: codeUnits.span)) != nil
        }
        guard valid else { throw BebopDecodingError.invalidUTF8 }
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
        let bodyLength = Int(try readUInt32())
        guard bodyLength > 0, bodyLength <= remaining else {
            throw BebopDecodingError.unexpectedEndOfData
        }
        offset += bodyLength
        return try BebopMessageView(
            encoded.slice(start..<offset),
            limits: decodeLimits,
            depth: depth,
            viewIndex: indexCursor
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
        body.indexCursor = indexCursor
        body.validateStrings = validateStrings
        let value = try decode(&body)
        try body.finish()
        return (encodedValue, value)
    }

    public mutating func readArrayView<Element: Sendable>(
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        let start = offset
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        let count = Int(wireCount)
        let table = try indexCollection(count: count)
        if table == nil {
            for _ in 0..<count {
                let _: Element = try decode(&self)
            }
        }
        var view = BebopArrayView(
            validated: encoded.slice(start..<offset),
            count: count,
            limits: decodeLimits,
            depth: depth,
            decode: decode,
            viewIndex: table
        )
        try view.validateIndex()
        return view
    }

    public mutating func readContiguousArrayView<Element: Sendable>(
        elementSize: Int,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        precondition(elementSize >= 0, "elementSize must be nonnegative")
        let start = offset
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        let count = Int(wireCount)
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

    public mutating func readFixedArrayView<Element: Sendable>(
        count: Int,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        guard count >= 0, UInt64(count) <= UInt64(decodeLimits.maxCollectionElements) else {
            throw BebopDecodingError.limitExceeded
        }
        let start = offset
        let table = try indexCollection(count: count)
        if table == nil {
            for _ in 0..<count {
                let _: Element = try decode(&self)
            }
        }
        var view = BebopArrayView(
            validated: encoded.slice(start..<offset),
            count: count,
            prefixSize: 0,
            limits: decodeLimits,
            depth: depth,
            decode: decode,
            viewIndex: table
        )
        try view.validateIndex()
        return view
    }

    public mutating func readContiguousFixedArrayView<Element: Sendable>(
        count: Int,
        elementSize: Int,
        _ decode: @escaping @Sendable (inout BebopViewReader) throws -> Element
    ) throws -> BebopArrayView<Element> {
        guard count >= 0, UInt64(count) <= UInt64(decodeLimits.maxCollectionElements) else {
            throw BebopDecodingError.limitExceeded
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
        leafValues: Bool = false,
        key: @escaping @Sendable (inout BebopViewReader) throws -> Key,
        value: @escaping @Sendable (inout BebopViewReader) throws -> Value
    ) throws -> BebopMapView<Key, Value> {
        let start = offset
        let wireCount = try readUInt32()
        guard wireCount <= decodeLimits.maxCollectionElements else {
            throw BebopDecodingError.limitExceeded
        }
        let count = Int(wireCount)
        let table: BebopIndexTable?
        if let fences, let indexCursor {
            table = try indexCursor.table(count: (count + 7) / 8, kind: .integerFences)
            let (size, overflow) = count.multipliedReportingOverflow(by: fences.stride)
            guard !overflow else { throw BebopIndexError.malformedIndex }
            try ensureBytes(size)
            offset += size
        } else {
            table = try indexCollection(count: count, kind: leafValues ? .offsets : .mapEntries)
        }
        if table == nil {
            for _ in 0..<count {
                let _: Key = try key(&self)
                let _: Value = try value(&self)
            }
        }
        var view = BebopMapView(
            validated: encoded.slice(start..<offset),
            count: count,
            limits: decodeLimits,
            depth: depth,
            key: key,
            value: value,
            viewIndex: table,
            orderedBy: orderedBy,
            fences: fences
        )
        try view.validateIndex()
        return view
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
        nested.indexCursor = indexCursor
        nested.validateStrings = validateStrings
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
    private var offsets: [Int]?
    private var viewIndex: BebopIndexTable?

    @usableFromInline
    init(
        validated encoded: BebopView,
        count: Int,
        prefixSize: Int = 4,
        elementSize: Int? = nil,
        limits: BebopDecodeLimits,
        depth: UInt16,
        decode: @escaping @Sendable (inout BebopViewReader) throws -> Element,
        viewIndex: BebopIndexTable? = nil
    ) {
        self.encoded = encoded
        self.count = count
        self.prefixSize = prefixSize
        self.elementSize = elementSize
        self.limits = limits
        self.depth = depth
        self.decode = decode
        self.offsets = nil
        self.viewIndex = viewIndex
    }

    mutating func validateIndex() throws {
        guard let viewIndex, viewIndex.cursor.validation == .checked else { return }
        for row in 0..<count {
            let _: Element = try indexedElement(row, table: viewIndex)
        }
        self.viewIndex = viewIndex.validated()
    }

    private func indexedElement(_ row: Int, table: BebopIndexTable) throws -> Element {
        let bytes = try table.range(in: encoded, from: table.word(row), to: table.word(row + 1))
        return try BebopViewReader.decodeIndexed(
            bytes, cursor: table.child(row), limits: limits, depth: depth,
            validateStrings: table.cursor.validation == .checked, decode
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
        for _ in 0..<count {
            storage.append(reader.position)
            let _: Element = try decode(&reader)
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
        Iterator(
            reader: BebopViewReader(
                encoded.slice(prefixSize..<encoded.count),
                limits: limits,
                depth: depth
            ),
            remaining: count,
            decode: decode,
            indexed: viewIndex == nil ? nil : self)
    }

    public struct Iterator: IteratorProtocol {
        private var reader: BebopViewReader
        private var remaining: Int
        private let decode: @Sendable (inout BebopViewReader) throws -> Element
        private let indexed: BebopArrayView?

        fileprivate init(
            reader: BebopViewReader,
            remaining: Int,
            decode: @escaping @Sendable (inout BebopViewReader) throws -> Element,
            indexed: BebopArrayView?
        ) {
            self.reader = reader
            self.remaining = remaining
            self.decode = decode
            self.indexed = indexed
        }

        public mutating func next() -> Element? {
            guard remaining > 0 else { return nil }
            remaining -= 1
            if let indexed {
                return indexed[indexed.count - remaining - 1]
            }
            do {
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
        if let viewIndex {
            do {
                return try indexedElement(position, table: viewIndex)
            } catch {
                preconditionFailure("validated Bebop array invariant failed: \(error)")
            }
        }
        let range: Range<Int>
        if let elementSize {
            let start = prefixSize + position * elementSize
            range = start..<(start + elementSize)
        } else if let offsets {
            range = offsets[position]..<offsets[position + 1]
        } else {
            var reader = BebopViewReader(encoded, limits: limits, depth: depth)
            do {
                reader.offset = prefixSize
                for _ in 0..<position {
                    let _: Element = try decode(&reader)
                }
                return try decode(&reader)
            } catch {
                preconditionFailure("validated Bebop array invariant failed: \(error)")
            }
        }
        var reader = BebopViewReader(
            encoded.slice(range),
            limits: limits,
            depth: depth
        )
        do {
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

private enum MapViewLookup<Key: Hashable & Sendable>: Sendable {
    case keys([Key: Int])
    case strings([String: Int])
}

/// An immutable, lazily materialized view over wire-order map entries.
///
/// Constructing a view validates each encoded key and value without allocating
/// a native dictionary. Materializing the decoded record additionally enforces
/// unique keys.
public struct BebopMapView<Key: Hashable & Sendable, Value: Sendable>: Sendable, Sequence {
    public typealias Element = (key: Key, value: Value)

    public let count: Int
    @usableFromInline
    let encoded: BebopView
    private let limits: BebopDecodeLimits
    private let depth: UInt16
    private let readKey: @Sendable (inout BebopViewReader) throws -> Key
    private let readValue: @Sendable (inout BebopViewReader) throws -> Value
    private var lookup: MapViewLookup<Key>?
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
        viewIndex: BebopIndexTable? = nil,
        orderedBy: (@Sendable (Key, Key) -> Bool)? = nil,
        fences: BebopIndexFences<Key, Value>? = nil
    ) {
        self.encoded = encoded
        self.count = count
        self.limits = limits
        self.depth = depth
        self.readKey = key
        self.readValue = value
        self.lookup = nil
        self.viewIndex = viewIndex
        self.orderedBy = orderedBy
        self.fences = fences
    }

    mutating func validateIndex() throws {
        guard let viewIndex, viewIndex.cursor.validation == .checked else { return }
        if let fences, fences.scalar != nil {
            let start = Int(viewIndex.cursor.block) + 9
            try viewIndex.cursor.bytes.withUnsafeBytes { metadata in
                try encoded.withUnsafeBytes { payload in
                    var previous: UInt32 = 0
                    for row in 0..<count {
                        let value = payload.loadUnaligned(fromByteOffset: 4 + row * fences.stride, as: UInt32.self)
                        let order = UInt32(littleEndian: value) ^ fences.sign
                        if row != 0, order <= previous { throw BebopIndexError.malformedIndex }
                        if row % 8 == 0 {
                            let fence = metadata.loadUnaligned(fromByteOffset: start + row / 8 * 4, as: UInt32.self)
                            guard UInt32(littleEndian: fence) == order else {
                                throw BebopIndexError.malformedIndex
                            }
                        }
                        previous = order
                    }
                }
            }
            self.viewIndex = viewIndex.validated()
            return
        }
        guard let orderedBy else { throw BebopIndexError.malformedIndex }
        var previous: Key?
        for row in 0..<count {
            let key = try indexedKey(row, table: viewIndex)
            if let previous, !orderedBy(previous, key) {
                throw BebopIndexError.malformedIndex
            }
            if let fences, row % 8 == 0,
               viewIndex.word(row / 8) != (fences.rawKey(key) ^ fences.sign) {
                throw BebopIndexError.malformedIndex
            }
            previous = key
            let _: Value = try indexedValue(row, table: viewIndex)
        }
        self.viewIndex = viewIndex.validated()
    }

    private func indexedKey(_ row: Int, table: BebopIndexTable) throws -> Key {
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
            bytes, cursor: nil, limits: limits, depth: depth,
            validateStrings: table.cursor.validation == .checked, readKey
        )
    }

    @usableFromInline
    func indexedValue(_ row: Int, table: BebopIndexTable) throws -> Value {
        if let fences {
            let start = 4 + row * fences.stride
            if let scalar = fences.scalar {
                return encoded.withUnsafeBytes { scalar($0, start + 4) }
            }
            return try BebopViewReader.decodeIndexed(
                encoded.slice((start + 4)..<(start + fences.stride)),
                cursor: nil, limits: limits, depth: depth, readValue
            )
        }
        if table.kind == .offsets {
            var reader = try indexedEntry(row, table: table)
            let _: Key = try readKey(&reader)
            let value = try readValue(&reader)
            try reader.finish()
            return value
        }
        let bytes = try table.range(in: encoded, from: table.word(row, member: 1), to: table.word(row + 1))
        return try BebopViewReader.decodeIndexed(
            bytes, cursor: table.child(row), limits: limits, depth: depth,
            validateStrings: table.cursor.validation == .checked, readValue
        )
    }

    private func indexedEntry(_ row: Int, table: BebopIndexTable) throws -> BebopViewReader {
        let bytes = try table.range(in: encoded, from: table.word(row), to: table.word(row + 1))
        var reader = BebopViewReader(bytes, limits: limits, depth: depth)
        reader.validateStrings = table.cursor.validation == .checked
        return reader
    }

    private func findIndexed(_ key: Key, table: BebopIndexTable) -> Value? {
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
    func findFenced(
        _ key: Key, table: borrowing BebopIndexTable, fences: borrowing BebopIndexFences<Key, Value>
    ) -> Value? {
        guard count != 0 else { return nil }
        let target = fences.rawKey(key) ^ fences.sign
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
        let match: Int? = encoded.withUnsafeBytes { bytes in
            func load(_ row: Int) -> UInt32 {
                let value = bytes.loadUnaligned(fromByteOffset: 4 + row * fences.stride, as: UInt32.self)
                return UInt32(littleEndian: value) ^ fences.sign
            }
            var row = group * 8
            let end = Swift.min(row + 8, count)
            var step = 4
            while step != 0 {
                if row + step < end, load(row + step) <= target {
                    row += step
                }
                step >>= 1
            }
            return load(row) == target ? row : nil
        }
        guard let match else { return nil }
        if let scalar = fences.scalar {
            return encoded.withUnsafeBytes { scalar($0, 8 + match * fences.stride) }
        }
        do {
            return try indexedValue(match, table: table)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    public var isEmpty: Bool { count == 0 }

    /// Fills and retains key offsets. Reserve `count` entries to avoid growth.
    public func index(into storage: inout [Key: Int]) throws -> Self {
        if viewIndex != nil { return self }
        storage.removeAll(keepingCapacity: true)
        storage.reserveCapacity(count)
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.offset = 4
        for _ in 0..<count {
            let key = try readKey(&reader)
            guard storage.updateValue(reader.position, forKey: key) == nil else {
                throw BebopDecodingError.duplicateMapKey
            }
            let _: Value = try readValue(&reader)
        }
        try reader.finish()
        var view = self
        view.lookup = .keys(storage)
        return view
    }

    private func value(at offset: Int?) -> Value? {
        guard let offset else {
            return nil
        }
        var reader = BebopViewReader(
            encoded.slice(offset..<encoded.count), limits: limits, depth: depth
        )
        do {
            return try readValue(&reader)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }

    public var first: Element? {
        var iterator = makeIterator()
        return iterator.next()
    }

    public func makeIterator() -> Iterator {
        Iterator(
            reader: BebopViewReader(
                encoded.slice(4..<encoded.count),
                limits: limits,
                depth: depth
            ),
            remaining: count,
            readKey: readKey,
            readValue: readValue,
            indexed: viewIndex == nil ? nil : self)
    }

    public struct Iterator: IteratorProtocol {
        private var reader: BebopViewReader
        private var remaining: Int
        private let readKey: @Sendable (inout BebopViewReader) throws -> Key
        private let readValue: @Sendable (inout BebopViewReader) throws -> Value
        private let indexed: BebopMapView?

        fileprivate init(
            reader: BebopViewReader,
            remaining: Int,
            readKey: @escaping @Sendable (inout BebopViewReader) throws -> Key,
            readValue: @escaping @Sendable (inout BebopViewReader) throws -> Value,
            indexed: BebopMapView?
        ) {
            self.reader = reader
            self.remaining = remaining
            self.readKey = readKey
            self.readValue = readValue
            self.indexed = indexed
        }

        public mutating func next() -> Element? {
            guard remaining > 0 else { return nil }
            remaining -= 1
            do {
                if let indexed, let table = indexed.viewIndex {
                    let row = indexed.count - remaining - 1
                    return try (indexed.indexedKey(row, table: table), indexed.indexedValue(row, table: table))
                }
                return try (readKey(&reader), readValue(&reader))
            } catch {
                preconditionFailure("validated Bebop map invariant failed: \(error)")
            }
        }
    }
}

public extension BebopMapView where Key: Equatable {
    /// Finds a key in linear time, or expected constant time after indexing.
    @inlinable
    subscript(key: Key) -> Value? {
        if let viewIndex, let fences {
            return findFenced(key, table: viewIndex, fences: fences)
        }
        return findUnfenced(key)
    }

    @usableFromInline
    internal func findUnfenced(_ key: Key) -> Value? {
        if let viewIndex { return findIndexed(key, table: viewIndex) }
        switch lookup {
        case .keys(let offsets):
            return value(at: offsets[key])
        case .strings(let offsets):
            guard let stringKey = key as? BebopStringView else {
                preconditionFailure("string index requires string view keys")
            }
            return value(at: offsets[stringKey.string])
        case nil:
            return first { $0.key == key }?.value
        }
    }
}

public extension BebopMapView where Key == BebopStringView {
    /// Fills and retains native string-key offsets without retaining decoded values.
    func index(into storage: inout [String: Int]) throws -> Self {
        if viewIndex != nil { return self }
        storage.removeAll(keepingCapacity: true)
        storage.reserveCapacity(count)
        var reader = BebopViewReader(encoded, limits: limits, depth: depth)
        reader.offset = 4
        for _ in 0..<count {
            let key = try readKey(&reader).string
            guard storage.updateValue(reader.position, forKey: key) == nil else {
                throw BebopDecodingError.duplicateMapKey
            }
            let _: Value = try readValue(&reader)
        }
        try reader.finish()
        var view = self
        view.lookup = .strings(storage)
        return view
    }

    /// Finds a key in linear time, or expected constant time after indexing.
    subscript(key: String) -> Value? {
        if let viewIndex {
            var key = key
            return key.withUTF8 { findString(UnsafeRawBufferPointer($0), table: viewIndex) }
        }
        switch lookup {
        case .strings(let offsets):
            return value(at: offsets[key])
        case .keys(let offsets):
            let stringKey = BebopStringView(validated: BebopView(Array(key.utf8)))
            return value(at: offsets[stringKey])
        case nil:
            return first { $0.key == key }?.value
        }
    }

    private func findString(_ key: UnsafeRawBufferPointer, table: BebopIndexTable) -> Value? {
        var prefix: UInt64?
        if key.count >= MemoryLayout<UInt64>.size {
            prefix = UInt64(bigEndian: key.loadUnaligned(as: UInt64.self))
        }
        let match: Int? = table.cursor.bytes.withUnsafeBytes { index in
            encoded.withUnsafeBytes { payload in
                let width = table.kind.width
                let base = table.offset(encoded)
                let block = Int(table.cursor.block) + 9
                var low = 0
                var high = count
                while low < high {
                    let row = low + (high - low) / 2
                    let offset = index.loadUnaligned(fromByteOffset: block + row * width, as: UInt32.self)
                    let start = Int(UInt32(littleEndian: offset)) - base
                    guard start >= 4, start <= payload.count - 5 else { return nil }
                    let rawLength = payload.loadUnaligned(fromByteOffset: start, as: UInt32.self)
                    let length = Int(UInt32(littleEndian: rawLength))
                    guard length <= payload.count - start - 5 else { return nil }
                    let common = Swift.min(length, key.count)
                    var byte = 0
                    var order = 0
                    if let prefix, common >= MemoryLayout<UInt64>.size {
                        let first = UInt64(bigEndian: payload.loadUnaligned(fromByteOffset: start + 4, as: UInt64.self))
                        if first < prefix {
                            order = -1
                        } else if first > prefix {
                            order = 1
                        }
                        byte = MemoryLayout<UInt64>.size
                    }
                    while order == 0, byte < common {
                        order = Int(payload[start + 4 + byte]) - Int(key[byte])
                        byte += 1
                    }
                    if order == 0 { order = length - key.count }
                    if order == 0 { return row }
                    if order < 0 { low = row + 1 } else { high = row }
                }
                return nil
            }
        }
        guard let match else { return nil }
        do {
            return try indexedValue(match, table: table)
        } catch {
            preconditionFailure("validated Bebop map invariant failed: \(error)")
        }
    }
}
