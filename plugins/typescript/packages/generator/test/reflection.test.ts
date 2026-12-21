import { spawnSync } from "node:child_process";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { expect, test } from "vitest";
import { DefinitionKind, LiteralKind, TypeKind, type CodeGeneratorRequest } from "@bebop/plugin";
import { BebopDuration, BebopTimestamp } from "@bebop/runtime";
import { generate } from "../src/generator.js";

test("reflection preserves schema metadata and typed field visitation", async () => {
  const metadata = {
    fqn: "test.metadata",
    args: [
      { name: "large", value: { kind: LiteralKind.INT, integerValue: { magnitude: (1n << 128n) - 1n, negative: false } } },
      { name: "negative", value: { kind: LiteralKind.INT, integerValue: { magnitude: 1n << 127n, negative: true } } },
      { name: "zero", value: { kind: LiteralKind.FLOAT, floatValue: -0 } },
      { name: "when", value: { kind: LiteralKind.TIMESTAMP, timestampValue: BebopTimestamp.fromWire(17n, 23, 3_600_000) } },
      { name: "delay", value: { kind: LiteralKind.DURATION, durationValue: BebopDuration.fromWire(-1n, -25) } },
      { name: "enabled", value: { kind: LiteralKind.BOOL, boolValue: true } },
      { name: "id", value: { kind: LiteralKind.UUID, uuidValue: "00112233-4455-6677-8899-aabbccddeeff" } },
      { name: "nan", value: { kind: LiteralKind.FLOAT, floatValue: Number.NaN } },
      { name: "infinity", value: { kind: LiteralKind.FLOAT, floatValue: Number.POSITIVE_INFINITY } },
    ],
    exportData: new Map([
      ["text", { kind: LiteralKind.STRING, stringValue: "left\0right" }],
      ["bytes", { kind: LiteralKind.BYTES, bytesValue: new Uint8Array([0, 128, 255]) }],
    ]),
  };
  const request = {
    filesToGenerate: ["reflection.bop"],
    schemas: [{ path: "reflection.bop", definitions: [
      {
        kind: DefinitionKind.ENUM, name: "Signed", fqn: "test.Signed",
        enumDef: { baseType: TypeKind.INT64, members: [{ name: "MIN", value: 1n << 63n }] },
      },
      {
        kind: DefinitionKind.ENUM, name: "Wide", fqn: "test.Wide",
        documentation: "Unsigned values.",
        enumDef: { baseType: TypeKind.UINT64, isFlags: true, members: [{
          name: "MAX", value: (1n << 64n) - 1n, documentation: "Largest value.",
          decorators: [{ fqn: "deprecated" }],
        }] },
      },
      {
        kind: DefinitionKind.MESSAGE, name: "Entry", fqn: "test.Entry",
        documentation: "Record documentation.", decorators: [metadata],
        messageDef: { fields: [
          { name: "id", index: 1, type: { kind: TypeKind.UINT32 }, documentation: "Stable identifier." },
          { name: "display_name", index: 2, type: { kind: TypeKind.STRING }, decorators: [{ fqn: "deprecated" }] },
          { name: "tables", index: 3, type: {
            kind: TypeKind.MAP, mapKey: { kind: TypeKind.STRING }, mapValue: {
              kind: TypeKind.FIXED_ARRAY, fixedArraySize: 3,
              fixedArrayElement: { kind: TypeKind.DEFINED, definedFqn: "test.Entry" },
            },
          } },
        ] },
      },
      {
        kind: DefinitionKind.UNION, name: "Choice", fqn: "test.Choice",
        unionDef: { branches: [{
          name: "Entry", discriminator: 1, typeRefFqn: "test.Entry", documentation: "An entry.",
          decorators: [{ fqn: "deprecated" }],
        }] },
      },
    ] }],
  } satisfies CodeGeneratorRequest;
  const response = generate(request);
  expect(response.error).toBeUndefined();
  const directory = await mkdtemp(new URL(".tmp-reflection-", import.meta.url).pathname);
  try {
    await writeFile(`${directory}/reflection.bb.ts`, response.files?.[0]?.content ?? "");
    await writeFile(`${directory}/usage.ts`, `
import assert from "node:assert/strict";
import { Choice, Entry, SignedReflection, WideReflection } from "./reflection.bb.js";

assert.equal(Entry.reflection.documentation, "Record documentation.");
assert.equal(Entry.reflection.detail.fields[0].documentation, "Stable identifier.");
assert.equal(Entry.reflection.detail.fields[1].decorators[0].fqn, "deprecated");
assert.deepEqual(Entry.reflection.detail.fields[2].type, {
  kind: "map", key: { kind: "string" },
  value: { kind: "fixed_array", length: 3, element: { kind: "defined", fqn: "test.Entry" } },
});
const decorator = Entry.reflection.decorators[0];
assert.equal(decorator.arguments[0].value.value, (1n << 128n) - 1n);
assert.equal(decorator.arguments[1].value.value, -(1n << 127n));
assert(Object.is(decorator.arguments[2].value.value, -0));
assert.deepEqual(decorator.arguments[3].value, { kind: "timestamp", seconds: 17n, nanoseconds: 23, offsetMs: 3_600_000 });
assert.deepEqual(decorator.arguments[4].value, { kind: "duration", seconds: -1n, nanoseconds: -25 });
assert.equal(decorator.arguments[5].value.value, true);
assert.equal(decorator.arguments[6].value.value, "00112233-4455-6677-8899-aabbccddeeff");
assert(Number.isNaN(decorator.arguments[7].value.value));
assert.equal(decorator.arguments[8].value.value, Number.POSITIVE_INFINITY);
assert.equal(decorator.exports[0].value.value, "left\\0right");
assert.deepEqual(decorator.exports[1].value.value, new Uint8Array([0, 128, 255]));
assert.equal(SignedReflection.detail.baseType, "int64");
assert.equal(SignedReflection.detail.members[0].value, -(1n << 63n));
assert.equal(WideReflection.detail.members[0].value, (1n << 64n) - 1n);
assert.equal(WideReflection.detail.members[0].documentation, "Largest value.");
assert.equal(WideReflection.detail.members[0].decorators[0].fqn, "deprecated");
assert.equal(WideReflection.detail.isFlags, true);
assert.equal(Choice.reflection.detail.branches[0].fqn, "test.Entry");
assert.equal(Choice.reflection.detail.branches[0].documentation, "An entry.");
assert.equal(Choice.reflection.detail.branches[0].decorators[0].fqn, "deprecated");

const record: Entry = { id: 42 };
const seen: string[] = [];
Entry.visitFields(record, (...[name, value, field]) => {
  seen.push(name);
  assert.equal(field, Entry.reflection.detail.fields[seen.length - 1]);
  if (name === "id") {
    const numeric: number | undefined = value;
    assert.equal(numeric, 42);
    // @ts-expect-error Field visitation preserves the numeric field's type.
    const text: string = value;
  }
});
assert.deepEqual(seen, ["id", "displayName", "tables"]);
seen.length = 0;
Entry.visitPresentFields(record, (...[name, value]) => {
  seen.push(name);
  if (name === "id") {
    const numeric: number = value;
    assert.equal(numeric, 42);
  }
});
assert.deepEqual(seen, ["id"]);
`);
    await writeFile(`${directory}/tsconfig.json`, JSON.stringify({
      compilerOptions: {
        target: "ESNext", module: "Preserve", moduleResolution: "bundler",
        strict: true, noUncheckedIndexedAccess: true, exactOptionalPropertyTypes: true,
        skipLibCheck: true, outDir: "js", types: ["node"],
      },
      include: ["*.ts"],
    }));
    const compile = spawnSync(process.execPath, [
      new URL("../../../node_modules/typescript/bin/tsc", import.meta.url).pathname,
      "-p", `${directory}/tsconfig.json`,
    ], { encoding: "utf8" });
    expect(compile.status, `${compile.stdout}\n${compile.stderr}`).toBe(0);
    const runtime = spawnSync(process.execPath, [`${directory}/js/usage.js`], { encoding: "utf8" });
    expect(runtime.status, `${runtime.stdout}\n${runtime.stderr}`).toBe(0);
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});
