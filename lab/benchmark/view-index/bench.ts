import { readFileSync, writeFileSync } from "node:fs";
import type { BebopEncodeOptions, BebopEncoding } from "@bebop/runtime/codec";
import type { BebopStringView, BebopViewOptions } from "@bebop/runtime/view";
import { BebopWriter } from "@bebop/runtime/wire";
import { AssetManifest, GameFrame, TelemetryBatch } from "./generated/workloads.bb.js";
import type { AssetManifestView, GameFrameView, TelemetryBatchView } from "./generated/workloads.bb.js";

type Codec<Value, View> = {
  decode(payload: Uint8Array): Value;
  encode<Options extends [] | [BebopEncodeOptions | undefined]>(
    value: Value, ...options: Options
  ): BebopEncoding<Options[0]>;
  view(payload: Uint8Array, options?: BebopViewOptions): View;
};

type Access = (name: string, count: number, read: () => number) => void;

let sink: unknown;

function measure(fixture: string, layout: string, name: string, count: number,
                 body: () => unknown, checksum = 0): void {
  let loops = 1;
  function run(): number {
    const start = performance.now();
    for (let i = 0; i < loops; i++) sink = body();
    return (performance.now() - start) * 1e6;
  }
  while (run() < 2e6 && loops < 65_536) loops *= 2;
  const times = Array.from({ length: 5 }, () => run() / (loops * count)).sort((a, b) => a - b);
  console.log(["TypeScript", fixture, layout, name, times[2]!.toFixed(6), count, checksum].join(","));
}

function run<Value, View>(
  fixture: string, artifact: string, wire: Uint8Array, codec: Codec<Value, View>,
  work: (view: View, access: Access) => void,
) {
  const source = codec.decode(wire);
  const plainWriter = new BebopWriter(wire.length);
  const payloadWriter = new BebopWriter(wire.length);
  const indexWriter = new BebopWriter(wire.length);
  const ordinary = codec.encode(source, { payload: plainWriter });
  const pair = codec.encode(source, { payload: payloadWriter, index: indexWriter });
  if (ordinary.length !== wire.length || pair.payload.length !== wire.length) {
    throw new Error("wrong payload length");
  }
  writeFileSync(artifact + ".payload", pair.payload);
  writeFileSync(artifact + ".index", pair.index);

  for (const indexed of [false, true]) {
    const layout = indexed ? "indexed" : "plain";
    const bytes = indexed ? pair.payload : ordinary;
    const emit = (name: string, count: number, body: () => unknown, checksum = 0) =>
      measure(fixture, layout, name, count, body, checksum);
    const encode = (payload: BebopWriter, index: BebopWriter) => {
      payload.reset();
      if (indexed) {
        index.reset();
        return codec.encode(source, { payload, index });
      }
      return codec.encode(source, { payload });
    };
    emit("encode reuse", 1, () => encode(indexed ? payloadWriter : plainWriter, indexWriter));
    emit("encode fresh", 1, () => {
      const payload = new BebopWriter(wire.length);
      if (indexed) return codec.encode(source, { payload, index: new BebopWriter(pair.index.length) });
      return codec.encode(source, { payload });
    });
    emit("decode owning", 1, () => codec.decode(bytes));
    const checked = indexed ? { index: pair.index } : undefined;
    emit("open checked", 1, () => codec.view(bytes, checked));
    if (indexed) {
      const trusted = { index: pair.index, indexValidation: "trusted" } as const;
      emit("open trusted", 1, () => codec.view(bytes, trusted));
    }
    work(codec.view(bytes, checked), (name, count, body) => emit(name, count, body, body()));
  }
  const checkedHash = { index: pair.index, mapLookup: "hash" } satisfies BebopViewOptions;
  const trustedHash = { ...checkedHash, indexValidation: "trusted" } satisfies BebopViewOptions;
  measure(fixture, "hash", "open checked", 1, () => codec.view(pair.payload, checkedHash));
  measure(fixture, "hash", "open trusted", 1, () => codec.view(pair.payload, trustedHash));
  work(codec.view(pair.payload, checkedHash), (name, count, body) => {
    measure(fixture, "hash", name, count, body, body());
  });
  const localHash = { mapLookup: "hash" } satisfies BebopViewOptions;
  measure(fixture, "hash-plain", "open checked", 1, () => codec.view(ordinary, localHash));
  work(codec.view(ordinary, localHash), (name, count, body) => {
    measure(fixture, "hash-plain", name, count, body, body());
  });
}

function stringValue(view: BebopStringView): number {
  const bytes = view.bytes;
  if (bytes.length === 0) throw new Error("expected nonempty string");
  return bytes.length + bytes[0]!;
}

function game(view: GameFrameView, queries: readonly number[], access: Access): void {
  const actors = view.actors!;
  const scores = view.scores!;
  const events = view.events!;
  access("random actor and name", queries.length, () => {
    let sum = 0;
    for (const row of queries) {
      const actor = actors.get(row);
      sum += actor.id + stringValue(actor.name);
    }
    return sum;
  });
  access("actor from root", queries.length, () => {
    let sum = 0;
    for (const row of queries) {
      const actor = view.actors!.get(row);
      sum += actor.id + stringValue(actor.name);
    }
    return sum;
  });
  access("scan actors and names", actors.length, () => {
    let sum = 0;
    for (const actor of actors) sum += actor.id + stringValue(actor.name);
    return sum;
  });
  access("score lookup", queries.length, () => {
    let sum = 0;
    for (const row of queries) sum += scores.get(row % 8 === 7 ? 0 : 1000 + row * 37) ?? 0;
    return sum;
  });
  access("random event header", queries.length, () => {
    let sum = 0;
    for (const row of queries) {
      const bytes = events.get(row % events.length).encoded;
      sum += bytes[4]! + bytes.length;
    }
    return sum;
  });
}

function telemetry(view: TelemetryBatchView, queries: readonly number[], access: Access): void {
  const { samples, channels } = view;
  access("random sample fields", queries.length, () => {
    let sum = 0;
    for (const row of queries) {
      const sample = samples.get(row);
      sum += sample.channel + sample.milliamps;
    }
    return sum;
  });
  access("sample from root", queries.length, () => {
    let sum = 0;
    for (const row of queries) {
      const sample = view.samples.get(row);
      sum += sample.channel + sample.milliamps;
    }
    return sum;
  });
  access("scan sample fields", samples.length, () => {
    let sum = 0;
    for (const sample of samples) sum += sample.channel + sample.milliamps;
    return sum;
  });
  access("channel unit lookup", queries.length, () => {
    let sum = 0;
    for (const row of queries) sum += stringValue(channels.get(row % 24 * 3 + 2)!.unit);
    return sum;
  });
}

function assets(view: AssetManifestView, queries: readonly number[], access: Access): void {
  const assets = view.assets!;
  const paths = view.byPath!;
  const folders = view.root!.children!;
  const subfolders = folders.get(0).children!;
  const keys = queries.map((row) => row % 8 === 7 ? "missing/asset" : assets.get(row).path.string);
  access("random asset and preview", queries.length, () => {
    let sum = 0;
    for (const row of queries) {
      const asset = assets.get(row);
      sum += stringValue(asset.path) + asset.preview.length + asset.preview.get(0);
    }
    return sum;
  });
  access("asset from root", queries.length, () => {
    let sum = 0;
    for (const row of queries) {
      const asset = view.assets!.get(row);
      sum += stringValue(asset.path) + asset.preview.length + asset.preview.get(0);
    }
    return sum;
  });
  access("asset path lookup", keys.length, () => {
    let sum = 0;
    for (const key of keys) sum += paths.get(key) ?? 0;
    return sum;
  });
  access("random resource header", queries.length, () => {
    let sum = 0;
    for (const row of queries) {
      const bytes = assets.get(row).resource.encoded;
      sum += bytes[4]! + bytes.length;
    }
    return sum;
  });
  access("nested directory name", queries.length, () => {
    let sum = 0;
    for (const row of queries) sum += stringValue(subfolders.get(row % subfolders.length).name!);
    return sum;
  });
}

const [fixture, input, artifacts] = process.argv.slice(2);
if (!fixture || !input || !artifacts) throw new Error("bench FIXTURE FIXTURE_DIR ARTIFACT_DIR");
const wire = new Uint8Array(readFileSync(`${input}/${fixture}.bin`));
const queries = readFileSync(`${input}/${fixture}.queries`, "utf8").trim().split("\n").map(Number);
const artifact = `${artifacts}/ts-${fixture}`;
if (fixture.startsWith("game-")) {
  run<GameFrame, GameFrameView>(fixture, artifact, wire, GameFrame, (view, access) => game(view, queries, access));
} else if (fixture.startsWith("telemetry-")) {
  run<TelemetryBatch, TelemetryBatchView>(fixture, artifact, wire, TelemetryBatch, (view, access) => telemetry(view, queries, access));
} else if (fixture.startsWith("assets-")) {
  run<AssetManifest, AssetManifestView>(fixture, artifact, wire, AssetManifest, (view, access) => assets(view, queries, access));
} else {
  throw new Error("unknown fixture");
}
if (sink === undefined) throw new Error("no results");
