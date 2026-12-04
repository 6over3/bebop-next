import { mkdirSync, writeFileSync } from "node:fs";
import { BFloat16 } from "@bebop/runtime/bfloat16";
import { BebopDuration, BebopTimestamp } from "@bebop/runtime/temporal";
import { Actor, AssetKind, AssetManifest, GameFrame, Team, TelemetryBatch } from "./generated/workloads.bb.js";
import type { Asset, AssetMetadata, Channel, Directory, GameEvent, Resource } from "./generated/workloads.bb.js";

const timestamp = BebopTimestamp.fromWire(1_764_654_300n, 146_120_000, 0);
const second = BebopDuration.fromWire(1n, 0);
const samplePeriod = BebopDuration.fromWire(0n, 5_000_000);

const handles = ["Lighthouse", "Echo", "Kiku", "Eider", "Moth", "Vega", "Opal", "Juniper"];
const districts = ["harbor", "warehouse", "plaza", "market", "atrium", "station", "hangar", "outskirts"];
const assetsByKind = ["mesh", "texture", "audio"] as const;
const surfaces = ["painted-metal", "glass", "rubber", "wood", "stone"];

function uuid(id: number): string {
  return `19d222a8-4fee-43bf-99ac-${id.toString(16).padStart(12, "0")}`;
}

function positions(count: number): number[] {
  let state = 0x1f7a908b;
  return Array.from({ length: 128 }, () => {
    state ^= state << 13;
    state ^= state >>> 17;
    state ^= state << 5;
    return (state >>> 0) % count;
  });
}

function frame(count: number): GameFrame {
  const teams = [Team.BLUE, Team.RED, Team.NEUTRAL] as const;
  const actors: Actor[] = Array.from({ length: count }, (_, i) => ({
    id: 1000 + i * 37,
    team: teams[i % teams.length]!,
    health: 75 + i % 26,
    motion: {
      position: Float32Array.of(i * 0.5, 11.5 + i % 4, -i * 0.25),
      velocity: Int16Array.of(i % 8, 0, -(i % 6)),
      rotation: Int16Array.of(0, 0, (i * 379) % 32767, 32767 - i),
      heading: i / 8,
      grounded: i % 9 !== 0,
    },
    name: handles[i % handles.length]! + (i % 6 === 0 ? "・港" : "") + i.toString(36),
    effects: Uint16Array.from({ length: i % 5 }, (_, n) => 700 + n + i % 12),
  }));
  const events: GameEvent[] = Array.from({ length: Math.ceil(count / 3) }, (_, i) => {
    const actor = actors[i]!;
    const other = actors[(i + 1) % count]!;
    if (i % 7 === 0) return { kind: "chat", value: { sender: actor.id, text: "Regroup by the gate" } };
    if (i % 4 === 0) return { kind: "spawn", value: { actor: actor.id, position: actor.motion.position } };
    return { kind: "hit", value: { attacker: actor.id, target: other.id, damage: 12 + i % 34 } };
  });
  const scores = new Map<number, number>();
  for (let i = count - 1; i >= 0; i--) scores.set(actors[i]!.id, i * 11 - 50);
  return { tick: 182_401n, sentAt: timestamp, actors, events, scores, mapName: "Harbor at dusk" };
}

function telemetry(count: number): TelemetryBatch {
  const channels = new Map<number, Channel>();
  for (let i = 23; i >= 0; i--) {
    channels.set(i * 3 + 2, { device: uuid(i), unit: ["volts", "milliamps", "watts"][i % 3]!, period: samplePeriod });
  }
  const samples = Array.from({ length: count }, (_, i) => {
    const channel = 3 * (i % 24) + 2;
    const milliamps = 4900 + i % 203;
    const voltage = 11.75 + (i % 32) / 64;
    return {
      channel, milliamps, voltage, watts: voltage * milliamps / 1000,
      drift: i % 7 - 3, flags: i % 41 === 0 ? 2 : 0, valid: i % 89 !== 0,
      tickOffset: 5000 * i,
      temperature: BFloat16.fromNumber(21.25 + (i % 32) / 4),
      vibration: (i % 47) / 16,
      counterDelta: 4_294_967_297n + BigInt(i % 13),
    };
  });
  const alerts = Array.from({ length: Math.ceil(count / 97) }, (_, i) => ({
    channel: i * 3 + 2,
    code: 300 + (i % 3),
    ...(i % 3 === 0 ? { description: "Voltage outside nominal range" } : {}),
  }));
  return { capturedAt: timestamp, sequence: 8_430_001_131n, samples, channels, alerts };
}

function manifest(count: number): AssetManifest {
  const kinds = [AssetKind.MESH, AssetKind.TEXTURE, AssetKind.AUDIO] as const;
  const assets: Asset[] = Array.from({ length: count }, (_, i) => {
    const kind = i % 3;
    const district = districts[i % districts.length]!;
    const name = surfaces[i % surfaces.length]!;
    const path = `world/${district}/${assetsByKind[kind]}/${name}_${i.toString(36)}`;
    const preview = Uint8Array.from({ length: 24 + (i * 47) % 177 }, (_, j) => (j * 31 + i * 17) & 255);
    let resource: Resource;
    if (kind === 0) {
      resource = { kind: "mesh", value: {
        levels: Array.from({ length: 2 + i % 4 }, (_, lod) => ({
          minimum: Float32Array.of(-2, -1, -0.5),
          maximum: Float32Array.of(2, 3.5, 0.5),
          vertices: Math.floor((2400 + i * 19) / (lod + 1)),
          triangleCount: Math.floor((800 + i * 5) / (lod + 1)),
        })),
        surfaces: [name, ...surfaces.slice(0, i % 4)],
      } };
    } else if (kind === 1) {
      resource = { kind: "texture", value: { width: 256 << (i % 4), height: 256 << (i % 3), channels: 4 } };
    } else {
      resource = { kind: "audio", value: { sampleRate: i % 2 === 0 ? 44100 : 48000, duration: second, channels: 2 } };
    }
    let metadata: AssetMetadata = {};
    if (i % 5 === 0) {
      metadata = { author: "world art", sizeDelta: -(1n << 66n) + BigInt(i),
        source: `src/${district}`, reimport: true };
    } else if (i % 2 === 0) {
      metadata = { author: "lighting" };
    }
    const properties = new Map([["platform", "desktop"], ["compression", kind === 1 ? "BC7" : "default"]]);
    if (i % 3 === 0) properties.set("group", district);
    return {
      id: uuid(i),
      digest: (0xdd1fc534be67f2e3n << 64n) ^ BigInt(i * 152239 + 1),
      kind: kinds[kind]!,
      path, preview, resource, metadata, properties,
      dependencies: Array.from({ length: i % 6 }, (_, j) => uuid((i + j + 1) % count)),
    };
  });
  const byPath = new Map<string, number>();
  for (let i = count - 1; i >= 0; i--) byPath.set(assets[i]!.path, i);
  const children: Directory[] = districts.map((name, i) => ({
    name,
    children: assetsByKind.map((kind, j) => ({
      name: kind,
      assetIds: Uint32Array.from(assets.flatMap((_, at) => at % districts.length === i && at % 3 === j ? [at] : [])),
    })),
  }));
  return {
    revision: 70115n, generatedAt: timestamp, assets, byPath,
    root: { name: "world", children },
    importerData: { typeUrl: "type.bebop.sh/bench.Actor", value: Actor.encode(frame(1).actors![0]!) },
  };
}

const output = process.argv[2];
if (output === undefined) throw new Error("fixture directory is required");
mkdirSync(output, { recursive: true });

const inputs = [
  ["game", 24, () => GameFrame.encode(frame(24))],
  ["game", 128, () => GameFrame.encode(frame(128))],
  ["telemetry", 256, () => TelemetryBatch.encode(telemetry(256))],
  ["telemetry", 2048, () => TelemetryBatch.encode(telemetry(2048))],
  ["assets", 96, () => AssetManifest.encode(manifest(96))],
  ["assets", 768, () => AssetManifest.encode(manifest(768))],
] as const;
for (const [kind, count, encode] of inputs) {
  const name = `${kind}-${count}`;
  writeFileSync(`${output}/${name}.bin`, encode());
  writeFileSync(`${output}/${name}.queries`, positions(count).join("\n") + "\n");
}
writeFileSync(`${output}/cases.tsv`, inputs.map(([kind, count]) => `${kind}\t${kind}-${count}`).join("\n") + "\n");
