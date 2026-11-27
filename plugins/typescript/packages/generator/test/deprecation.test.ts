import { spawnSync } from "node:child_process";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { expect, test } from "vitest";
import { DefinitionKind, LiteralKind, TypeKind, type CodeGeneratorRequest } from "@bebop/plugin";
import { generate } from "../src/generator.js";

test("deprecated message fields are annotated and ignored on the wire", async () => {
  const deprecated = [{
    fqn: "bebop.deprecated",
    args: [{ name: "reason", value: { kind: LiteralKind.STRING, stringValue: "Use current." } }],
  }];
  const old = { name: "old_text", index: 1, type: { kind: TypeKind.STRING } };
  const current = { name: "current", index: 2, type: { kind: TypeKind.UINT32 } };
  const request = {
    filesToGenerate: ["deprecation.bop"],
    schemas: [{ path: "deprecation.bop", definitions: [
      { kind: DefinitionKind.MESSAGE, name: "Wire", fqn: "Wire", messageDef: { fields: [old, current] } },
      {
        kind: DefinitionKind.MESSAGE, name: "Current", fqn: "Current",
        messageDef: { fields: [{ ...old, documentation: "Obsolete */ field.", decorators: deprecated }, current] },
      },
      {
        kind: DefinitionKind.MESSAGE, name: "Empty", fqn: "Empty",
        decorators: deprecated, messageDef: { fields: [{ ...old, decorators: deprecated }] },
      },
      {
        kind: DefinitionKind.ENUM, name: "State", fqn: "State", decorators: deprecated,
        enumDef: { baseType: TypeKind.BYTE, members: [{
          name: "OLD", value: 1n, decorators: deprecated,
        }] },
      },
    ] }],
  } satisfies CodeGeneratorRequest;
  const response = generate(request);
  expect(response.error).toBeUndefined();
  const source = response.files?.[0]?.content ?? "";
  expect(source).toContain("@deprecated Use current.");
  expect(source).toContain("Obsolete *\\/ field.");
  const directory = await mkdtemp(new URL(".tmp-deprecation-", import.meta.url).pathname);
  try {
    await writeFile(`${directory}/deprecation.bb.ts`, source);
    await writeFile(`${directory}/usage.ts`, `
import assert from "node:assert/strict";
import { Current, Empty, Wire } from "./deprecation.bb.js";

const encoded = Current.encode({ oldText: "omit", current: 42 });
assert.equal(encoded.length, Current.encodedSize({ current: 42 }));
assert.equal(Wire.decode(encoded).oldText, undefined);
assert.equal(Empty.encode({ oldText: "omit" }).length, 6);

const old = Wire.encode({ oldText: "malformed", current: 17 });
const field = Wire.view(old).field(1)!;
old[field.byteOffset - old.byteOffset + field.byteLength - 1] = 255;
const decoded = Current.decode(old);
assert.equal(decoded.oldText, undefined);
assert.equal(decoded.current, 17);
const view = Current.view(old);
assert.equal(view.oldText, undefined);
assert.equal(view.current, 17);
assert.equal(Empty.decode(old).oldText, undefined);
assert.equal(Empty.view(old).oldText, undefined);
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
