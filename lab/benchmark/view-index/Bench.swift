import Foundation
import SwiftBebop

nonisolated(unsafe) private var sink = 0

@inline(never)
private func keep<T>(_ value: T) {
    withUnsafeBytes(of: value) { bytes in
        sink ^= bytes.reduce(0) { $0 ^ Int($1) }
    }
}

private struct Results {
    let fixture: String
    let layout: String

    func measure<T>(_ operation: String, _ work: Int, checksum: Int = 0,
                    _ body: () throws -> T) rethrows {
        let clock = ContinuousClock()
        var loops = 1
        func run() throws -> Double {
            let start = clock.now
            for _ in 0..<loops { keep(try body()) }
            let elapsed = start.duration(to: clock.now).components
            return Double(elapsed.seconds) * 1e9 + Double(elapsed.attoseconds) / 1e9
        }
        while try run() < 2e6, loops < 65_536 { loops *= 2 }
        let samples = try (0..<5).map { _ in try run() / Double(loops * work) }.sorted()
        print("Swift,\(fixture),\(layout),\(operation),\(samples[2]),\(work),\(checksum)")
    }

    func access(_ operation: String, _ work: Int, _ body: () throws -> Int) rethrows {
        try measure(operation, work, checksum: body(), body)
    }
}

private func measureWorkload<Value: BebopIndexedRecord, View: BebopRecordView>(
    _ type: Value.Type, wire: [UInt8], fixture: String, artifact: String,
    open: ([UInt8], BebopViewIndexInput?, BebopMapLookup?) throws -> View,
    work: (View, Results) throws -> Void
) throws {
    let value = try type.decode(from: wire)
    var payload = BebopWriter(capacity: wire.count)
    var metadata = BebopWriter(capacity: wire.count)
    let plain = value.encode()
    try value.encode(to: &payload, index: &metadata)
    let indexed = payload.toBytes()
    let index = metadata.toBytes()
    precondition(plain.count == wire.count && indexed.count == wire.count)
    try Data(indexed).write(to: URL(filePath: artifact + ".payload"))
    try Data(index).write(to: URL(filePath: artifact + ".index"))
    let checked = BebopViewIndexInput(index)
    let trusted = BebopViewIndexInput(index, validation: .trusted)

    for useIndex in [false, true] {
        let emit = Results(fixture: fixture, layout: useIndex ? "indexed" : "plain")
        let bytes = useIndex ? indexed : plain
        let order = useIndex ? checked : nil
        try emit.measure("encode reuse", 1) {
            payload.reset()
            if useIndex {
                metadata.reset()
                try value.encode(to: &payload, index: &metadata)
            } else {
                value.encode(to: &payload)
            }
            return payload.withUnsafeBytes { $0.count + Int($0[0]) }
        }
        try emit.measure("encode fresh", 1) {
            var newPayload = BebopWriter(capacity: wire.count)
            if useIndex {
                var newIndex = BebopWriter(capacity: index.count)
                try value.encode(to: &newPayload, index: &newIndex)
                keep(newIndex.withUnsafeBytes { $0.count + Int($0[0]) })
            } else {
                value.encode(to: &newPayload)
            }
            return newPayload.withUnsafeBytes { $0.count + Int($0[0]) }
        }
        try emit.measure("decode owning", 1) { try type.decode(from: bytes) }
        try emit.measure("open checked", 1) { try open(bytes, order, nil) }
        if useIndex {
            try emit.measure("open trusted", 1) { try open(bytes, trusted, nil) }
        }
        try work(open(bytes, order, nil), emit)
    }
    let hash = Results(fixture: fixture, layout: "hash")
    try hash.measure("open checked", 1) { try open(indexed, checked, .hash) }
    try hash.measure("open trusted", 1) { try open(indexed, trusted, .hash) }
    try work(open(indexed, checked, .hash), hash)
    let local = Results(fixture: fixture, layout: "hash-plain")
    try local.measure("open checked", 1) { try open(plain, nil, .hash) }
    try work(open(plain, nil, .hash), local)
}

private func stringValue(_ view: BebopStringView) -> Int {
    let bytes = view.rawBytes
    return bytes.count + Int(bytes[0])
}

private func game(_ view: GameFrame.View, _ queries: [Int], _ out: Results) throws {
    let actors = try view.actors!
    let scores = try view.scores!
    let events = try view.events!
    func actor(_ item: Actor.View) -> Int { Int(item.id) + stringValue(item.name) }
    out.access("random actor and name", queries.count) {
        var sum = 0
        for row in queries { sum += actor(actors[row]) }
        return sum
    }
    try out.access("actor from root", queries.count) {
        var sum = 0
        for row in queries { sum += try actor(view.actors![row]) }
        return sum
    }
    out.access("scan actors and names", actors.count) {
        var sum = 0
        for item in actors { sum += actor(item) }
        return sum
    }
    out.access("score lookup", queries.count) {
        var sum = 0
        for row in queries {
            let key = row % 8 == 7 ? 0 : 1000 + row * 37
            sum += Int(scores[UInt32(key)] ?? 0)
        }
        return sum
    }
    out.access("random event header", queries.count) {
        var sum = 0
        for row in queries {
            let bytes = events[row % events.count].encoded
            sum += Int(bytes[4]) + bytes.count
        }
        return sum
    }
}

private func telemetry(_ view: TelemetryBatch.View, _ queries: [Int], _ out: Results) {
    let samples = view.samples
    let channels = view.channels
    func reading(_ sample: Sample.View) -> Int { Int(sample.channel) + Int(sample.milliamps) }
    out.access("random sample fields", queries.count) {
        var sum = 0
        for row in queries { sum += reading(samples[row]) }
        return sum
    }
    out.access("sample from root", queries.count) {
        var sum = 0
        for row in queries { sum += reading(view.samples[row]) }
        return sum
    }
    out.access("scan sample fields", samples.count) {
        var sum = 0
        for sample in samples { sum += reading(sample) }
        return sum
    }
    out.access("channel unit lookup", queries.count) {
        var sum = 0
        for row in queries {
            sum += stringValue(channels[UInt16(row % 24 * 3 + 2)]!.unit)
        }
        return sum
    }
}

private func assets(_ view: AssetManifest.View, _ queries: [Int], _ out: Results) throws {
    let assets = try view.assets!
    let paths = try view.byPath!
    let folders = try view.root!.children!
    let subfolders = try folders[0].children!
    let keys = queries.map { $0 % 8 == 7 ? "missing/asset" : assets[$0].path.string }
    out.access("random asset and preview", queries.count) {
        var sum = 0
        for row in queries {
            let asset = assets[row]
            sum += stringValue(asset.path) + asset.preview.count + Int(asset.preview[0])
        }
        return sum
    }
    try out.access("asset from root", queries.count) {
        var sum = 0
        for row in queries {
            let asset = try view.assets![row]
            sum += stringValue(asset.path) + asset.preview.count + Int(asset.preview[0])
        }
        return sum
    }
    out.access("asset path lookup", keys.count) {
        var sum = 0
        for key in keys { sum += Int(paths[key] ?? 0) }
        return sum
    }
    out.access("random resource header", queries.count) {
        var sum = 0
        for row in queries {
            let bytes = assets[row].resource.encoded
            sum += Int(bytes[4]) + bytes.count
        }
        return sum
    }
    try out.access("nested directory name", queries.count) {
        var sum = 0
        for row in queries {
            sum += try stringValue(subfolders[row % subfolders.count].name!)
        }
        return sum
    }
}

@main
struct Bench {
    static func main() throws {
        let arguments = CommandLine.arguments
        precondition(arguments.count == 4, "bench FIXTURE FIXTURE_DIR ARTIFACT_DIR")
        let fixture = arguments[1]
        let name = "\(arguments[2])/\(fixture)"
        let wire = Array(try Data(contentsOf: URL(filePath: name + ".bin")))
        let queryText = try String(contentsOfFile: name + ".queries", encoding: .utf8)
        let queries = queryText.split(whereSeparator: \.isNewline).map { Int($0)! }
        let artifact = "\(arguments[3])/swift-\(fixture)"
        switch fixture.split(separator: "-").first {
        case "game":
            try measureWorkload(GameFrame.self, wire: wire, fixture: fixture, artifact: artifact) { bytes, index, lookup in
                if index != nil || lookup != nil {
                    return try GameFrame.View(bytes, index: index, mapLookup: lookup)
                }
                return try GameFrame.View(bytes)
            } work: { view, out in
                try game(view, queries, out)
            }
        case "telemetry":
            try measureWorkload(TelemetryBatch.self, wire: wire, fixture: fixture, artifact: artifact) { bytes, index, lookup in
                if index != nil || lookup != nil {
                    return try TelemetryBatch.View(bytes, index: index, mapLookup: lookup)
                }
                return try TelemetryBatch.View(bytes)
            } work: { view, out in
                telemetry(view, queries, out)
            }
        case "assets":
            try measureWorkload(AssetManifest.self, wire: wire, fixture: fixture, artifact: artifact) { bytes, index, lookup in
                if index != nil || lookup != nil {
                    return try AssetManifest.View(bytes, index: index, mapLookup: lookup)
                }
                return try AssetManifest.View(bytes)
            } work: { view, out in
                try assets(view, queries, out)
            }
        default:
            preconditionFailure("unknown fixture")
        }
    }
}
