import { BebopRuntimeError } from "./error.js";
import type { BebopReflectableCodec } from "./reflection.js";
import type { BebopReader, BebopWriter } from "./wire.js";

export type BebopUUID = string;

const guidDelimiter = "-";
const hexDigits = "0123456789abcdef";
const byteToHex: string[] = [];
for (const x of hexDigits) {
  for (const y of hexDigits) {
    byteToHex.push(x + y);
  }
}

const asciiToHex = new Int8Array(128).fill(-1);
for (let i = 0; i < 10; i++) {
  asciiToHex[48 + i] = i;
}
for (let i = 0; i < 6; i++) {
  asciiToHex[65 + i] = 10 + i;
  asciiToHex[97 + i] = 10 + i;
}

const uuidWordOffsets = [
  [0, 2, 4, 6],
  [9, 11, 14, 16],
  [19, 21, 24, 26],
  [28, 30, 32, 34],
] as const;
const uuidWriteScratch = new Uint8Array(16);

function uuidByte(value: string, offset: number): number {
  const high = asciiToHex[value.charCodeAt(offset)] ?? -1;
  const low = asciiToHex[value.charCodeAt(offset + 1)] ?? -1;
  if (high < 0 || low < 0) {
    throw new BebopRuntimeError("UUID contains invalid hex");
  }
  return (high << 4) | low;
}

/** @internal */
export function parseUUIDBytes(value: string, out: Uint8Array): boolean {
  if (value.length !== 36) return false;
  if (
    value.charCodeAt(8) !== 45 ||
    value.charCodeAt(13) !== 45 ||
    value.charCodeAt(18) !== 45 ||
    value.charCodeAt(23) !== 45
  ) {
    return false;
  }
  let pos = 0;
  for (const group of uuidWordOffsets) {
    for (const offset of group) {
      const high = asciiToHex[value.charCodeAt(offset)] ?? -1;
      const low = asciiToHex[value.charCodeAt(offset + 1)] ?? -1;
      if (high < 0 || low < 0) return false;
      out[pos++] = (high << 4) | low;
    }
  }
  return true;
}

/** @internal */
export function readUUIDDataView(data: DataView, offset: number): BebopUUID {
  let s = byteToHex[data.getUint8(offset)]!;
  s += byteToHex[data.getUint8(offset + 1)]!;
  s += byteToHex[data.getUint8(offset + 2)]!;
  s += byteToHex[data.getUint8(offset + 3)]!;
  s += guidDelimiter;
  s += byteToHex[data.getUint8(offset + 4)]!;
  s += byteToHex[data.getUint8(offset + 5)]!;
  s += guidDelimiter;
  s += byteToHex[data.getUint8(offset + 6)]!;
  s += byteToHex[data.getUint8(offset + 7)]!;
  s += guidDelimiter;
  s += byteToHex[data.getUint8(offset + 8)]!;
  s += byteToHex[data.getUint8(offset + 9)]!;
  s += guidDelimiter;
  s += byteToHex[data.getUint8(offset + 10)]!;
  s += byteToHex[data.getUint8(offset + 11)]!;
  s += byteToHex[data.getUint8(offset + 12)]!;
  s += byteToHex[data.getUint8(offset + 13)]!;
  s += byteToHex[data.getUint8(offset + 14)]!;
  s += byteToHex[data.getUint8(offset + 15)]!;
  return s;
}

/** @internal */
export function normalizeUUIDKey(key: string): string {
  return key.toLowerCase();
}

/** @internal */
export function requireUniqueUUIDKeys(values: ReadonlyMap<unknown, unknown>): void {
  let aliases: Set<string> | undefined;
  for (const key of values.keys()) {
    if (typeof key !== "string") throw new BebopRuntimeError("UUID keys must be strings");
    const normalized = normalizeUUIDKey(key);
    if (normalized === key) continue;
    if (values.has(normalized) || aliases?.has(normalized)) {
      throw new BebopRuntimeError("map contains duplicate UUID keys");
    }
    (aliases ??= new Set()).add(normalized);
  }
}

export const BebopUUID = {
  readFrom(reader: BebopReader): BebopUUID {
    const start = reader.index;
    reader.skip(16);
    const buffer = reader.buffer;

    let s = byteToHex[buffer[start]!]!;
    s += byteToHex[buffer[start + 1]!]!;
    s += byteToHex[buffer[start + 2]!]!;
    s += byteToHex[buffer[start + 3]!]!;
    s += guidDelimiter;
    s += byteToHex[buffer[start + 4]!]!;
    s += byteToHex[buffer[start + 5]!]!;
    s += guidDelimiter;
    s += byteToHex[buffer[start + 6]!]!;
    s += byteToHex[buffer[start + 7]!]!;
    s += guidDelimiter;
    s += byteToHex[buffer[start + 8]!]!;
    s += byteToHex[buffer[start + 9]!]!;
    s += guidDelimiter;
    s += byteToHex[buffer[start + 10]!]!;
    s += byteToHex[buffer[start + 11]!]!;
    s += byteToHex[buffer[start + 12]!]!;
    s += byteToHex[buffer[start + 13]!]!;
    s += byteToHex[buffer[start + 14]!]!;
    s += byteToHex[buffer[start + 15]!]!;
    return s;
  },

  writeInto(writer: BebopWriter, value: BebopUUID): void {
    if (value.length !== 36) {
      throw new BebopRuntimeError("UUID must use canonical 36-character form");
    }
    if (
      value.charCodeAt(8) !== 45 ||
      value.charCodeAt(13) !== 45 ||
      value.charCodeAt(18) !== 45 ||
      value.charCodeAt(23) !== 45
    ) {
      throw new BebopRuntimeError("UUID has invalid delimiter positions");
    }

    const out = uuidWriteScratch;
    out[0] = uuidByte(value, 0);
    out[1] = uuidByte(value, 2);
    out[2] = uuidByte(value, 4);
    out[3] = uuidByte(value, 6);
    out[4] = uuidByte(value, 9);
    out[5] = uuidByte(value, 11);
    out[6] = uuidByte(value, 14);
    out[7] = uuidByte(value, 16);
    out[8] = uuidByte(value, 19);
    out[9] = uuidByte(value, 21);
    out[10] = uuidByte(value, 24);
    out[11] = uuidByte(value, 26);
    out[12] = uuidByte(value, 28);
    out[13] = uuidByte(value, 30);
    out[14] = uuidByte(value, 32);
    out[15] = uuidByte(value, 34);
    writer.writeBytes(out);
  },

  encodedSize(_value: BebopUUID): number {
    return 16;
  },

  reflection: {
    name: "BebopUUID",
    fqn: "bebop.UUID",
    kind: "struct",
    detail: { fields: [], isMutable: false },
  },
} satisfies BebopReflectableCodec<BebopUUID>;
