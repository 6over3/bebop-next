import { spawnSync } from "node:child_process";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { afterEach, expect, test } from "vitest";
import { DefinitionKind, TypeKind, type CodeGeneratorRequest } from "@bebop/plugin";
import { generate } from "../src/generator.js";

let directory: string | undefined;

afterEach(async () => {
  if (directory !== undefined) {
    await rm(directory, { recursive: true, force: true });
  }
});

test("mutable structs and messages expose writable fields and containers", async () => {
  const fields = [
    { name: "value", index: 1, type: { kind: TypeKind.UINT32 } },
    {
      name: "names", index: 2,
      type: { kind: TypeKind.ARRAY, arrayElement: { kind: TypeKind.STRING } },
    },
    {
      name: "tables", index: 3,
      type: {
        kind: TypeKind.ARRAY,
        arrayElement: {
          kind: TypeKind.MAP,
          mapKey: { kind: TypeKind.STRING },
          mapValue: { kind: TypeKind.ARRAY, arrayElement: { kind: TypeKind.STRING } },
        },
      },
    },
  ];
  const request = {
    filesToGenerate: ["values.bop"],
    schemas: [{
      path: "values.bop",
      definitions: [
        {
          kind: DefinitionKind.STRUCT, name: "Immutable", fqn: "Immutable",
          structDef: { fields, isMutable: false },
        },
        {
          kind: DefinitionKind.STRUCT, name: "Editable", fqn: "Editable",
          structDef: { fields, isMutable: true },
        },
        {
          kind: DefinitionKind.MESSAGE, name: "Message", fqn: "Message",
          messageDef: { fields },
        },
      ],
    }],
  } satisfies CodeGeneratorRequest;
  const response = generate(request);
  expect(response.error).toBeUndefined();
  directory = await mkdtemp(new URL(".tmp-mutability-", import.meta.url).pathname);
  for (const file of response.files ?? []) {
    await writeFile(`${directory}/${file.name}`, file.content ?? "");
  }
  await writeFile(`${directory}/usage.ts`, `
import assert from "node:assert/strict";
import type { BebopInput } from "@bebop/runtime";
import { Editable, Immutable, Message } from "./values.bb.js";

const source: BebopInput<Editable> = {
  value: 0,
  names: ["first"] as const,
  tables: [new Map<string, readonly string[]>([["key", ["value"]]])],
};
const decoded = Editable.decode(Editable.encode(source));
assert.deepEqual(decoded, source);
assert.deepEqual(Editable.encode(decoded), Immutable.encode(source));
decoded.names.push("second");
decoded.tables[0]!.get("key")!.push("another");
assert.deepEqual(source.names, ["first"]);
assert.deepEqual(source.tables[0]!.get("key"), ["value"]);

const editable: Editable = { value: 0, names: [], tables: [] };
editable.value = 1;
editable.names.push("name");
editable.tables.push(new Map());
editable.tables[0]!.set("key", []);
editable.tables[0]!.get("key")!.push("value");

const message = Message.decode(Message.encode({ names: [], tables: [] }));
message.value = 1;
message.names!.push("name");
message.tables!.push(new Map());

const immutable: Immutable = { value: 0, names: [], tables: [new Map()] };
// @ts-expect-error An immutable struct's field cannot be reassigned.
immutable.value = 1;
// @ts-expect-error An immutable struct's array cannot be extended.
immutable.names.push("name");
// @ts-expect-error Nested containers preserve the struct's immutability.
immutable.tables[0]!.set("key", []);
// @ts-expect-error Values inside immutable containers remain readonly.
immutable.tables[0]!.get("key")!.push("value");
`);
  await writeFile(`${directory}/tsconfig.json`, JSON.stringify({
    compilerOptions: {
      target: "ESNext", module: "Preserve", moduleResolution: "bundler",
      strict: true, noUncheckedIndexedAccess: true, exactOptionalPropertyTypes: true,
      skipLibCheck: true, outDir: "js", types: ["node"],
    },
    include: ["*.ts"],
  }));
  const result = spawnSync(process.execPath, [
    new URL("../../../node_modules/typescript/bin/tsc", import.meta.url).pathname,
    "-p", `${directory}/tsconfig.json`,
  ], { encoding: "utf8" });
  expect(result.status, `${result.stdout}\n${result.stderr}`).toBe(0);
  const runtime = spawnSync(process.execPath, [`${directory}/js/usage.js`], { encoding: "utf8" });
  expect(runtime.status, `${runtime.stdout}\n${runtime.stderr}`).toBe(0);
});
