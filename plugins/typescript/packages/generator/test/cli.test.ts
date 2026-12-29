import { spawnSync } from "node:child_process";
import { afterEach, describe, expect, test } from "vitest";
import { mkdir, rm, writeFile } from "node:fs/promises";
import { decode, encode } from "@bebop/runtime";
import {
  CodeGeneratorRequest,
  CodeGeneratorResponse,
  DefinitionKind,
  LiteralKind,
  MethodType,
  TypeKind,
  type CodeGeneratorRequest as CodeGeneratorRequestValue,
} from "@bebop/plugin";
import { generate, runGenerator } from "../src/generator.js";

describe("bebopc-gen-typescript bootstrap", () => {
  const tempDir = new URL("./.tmp-generated/", import.meta.url);

  afterEach(async () => {
    await rm(tempDir, { recursive: true, force: true });
  });

  test("generates compilable TypeScript from plugin descriptors", async () => {
    const request = bootstrapRequest();
    const response = generate(request);

    expect(response.error).toBeUndefined();
    expect(response.files?.map((file) => file.name)).toEqual(["base.bb.ts", "main.bb.ts"]);

    await mkdir(tempDir, { recursive: true });
    for (const file of response.files ?? []) {
      await writeFile(new URL(file.name ?? "unknown.ts", tempDir), file.content ?? "");
    }
    await writeFile(new URL("tsconfig.json", tempDir), JSON.stringify({
      compilerOptions: {
        target: "ESNext",
        module: "Preserve",
        moduleResolution: "bundler",
        strict: true,
        noUncheckedIndexedAccess: true,
        exactOptionalPropertyTypes: true,
        skipLibCheck: true,
        noEmit: true,
      },
      include: ["*.ts"],
    }, null, 2));

    const result = spawnSync(
      process.execPath,
      [new URL("../../../node_modules/typescript/bin/tsc", import.meta.url).pathname, "-p", new URL("tsconfig.json", tempDir).pathname],
      {
        cwd: new URL("../../..", import.meta.url),
        encoding: "utf8",
      },
    );

    expect(result.status, `${result.stdout}\n${result.stderr}`).toBe(0);
    expect(response.files?.[1]?.content).toContain(
      `import { Paint, PaintView, Point, PointView } from "./base.bb.js";`,
    );
    expect(response.files?.[0]?.content).toContain("export const Color =");
    expect(response.files?.[0]?.content).toContain("} as const;");
    expect(response.files?.[0]?.content).toContain("export type Color = (typeof Color)[keyof typeof Color];");
    expect(response.files?.[0]?.content).toContain("export const ColorReflection =");
    expect(response.files?.[0]?.content).toContain('kind: "enum",');
    expect(response.files?.[0]?.content).toContain("encode(value: BebopInput<Point>): Uint8Array");
    expect(response.files?.[0]?.content).toContain("decode(bytes: Uint8Array, options?: BebopReaderOptions): Point");
    expect(response.files?.[0]?.content).toContain("export class PointView");
    expect(response.files?.[0]?.content).toContain("view(bytes: Uint8Array, options?: BebopReaderOptions): PointView");
    expect(response.files?.[0]?.content).toContain("static skip(reader: BebopViewReader): void");
    expect(response.files?.[1]?.content).toContain("export type ShapeView =");
    expect(response.files?.[0]?.content).toContain("return encode(Point, value);");
    expect(response.files?.[0]?.content).toContain("return decode(Point, bytes, options);");
    expect(response.files?.[0]?.content).not.toContain("export const ColorCodec");
    expect(response.files?.[0]?.content).toContain("export const ANSWER: number = 42;");
    expect(response.files?.[0]?.content).toContain("export const LARGE: bigint = 42n;");
    expect(response.files?.[1]?.content).toContain(`export type Shape =`);
    expect(response.files?.[1]?.content).not.toContain("ShapeKind");
    expect(response.files?.[1]?.content).toContain(`readonly kind: "circle"`);
    expect(response.files?.[1]?.content).toContain(`case "circle":`);
    expect(response.files?.[1]?.content).toContain(
      "export interface CanvasServiceHandler<$Contract extends BebopHandlerContract = DefaultHandlerContract>",
    );
    expect(response.files?.[1]?.content).toContain("export const CanvasService = defineService(");
    expect(response.files?.[1]?.content).toContain(
      "export class CanvasServiceClient<Payload = Uint8Array, Metadata = RpcMetadata>",
    );
    expect(response.files?.[1]?.content).toContain("export class CanvasServiceBatch<Metadata = RpcMetadata>");
    expect(response.files?.[1]?.content).toContain("export class CanvasServiceFutures<Metadata = RpcMetadata>");
    expect(response.files?.[1]?.content).toContain(
      "batch(this: CanvasServiceClient<Uint8Array, Metadata>, metadata: RpcMetadata = new Map()): CanvasServiceBatch<Metadata>",
    );
    expect(response.files?.[1]?.content).toContain(
      "futures(this: CanvasServiceClient<Uint8Array, Metadata>): CanvasServiceFutures<Metadata>",
    );
    expect(response.files?.[1]?.content).toContain("methodType: MethodType.DUPLEX_STREAM");
    expect(response.files?.[1]?.content).toContain(
      "sync(requests: StreamSource<BebopInput<Paint>>, context = new RpcContext()): Promise<StreamResponse<Canvas, Metadata>>",
    );
    expect(response.files?.[1]?.content).toContain(
      `sync: StreamHandlerOf<$Contract, "duplex", PaintView, Canvas>;`,
    );
    expect(response.files?.[1]?.content).toContain(
      "return duplexStreamCall(this.channel, CanvasService.methods.sync, requests, context);",
    );

    await writeFile(new URL("contracts.ts", tempDir), `
      import type { RpcContext } from "@bebop/runtime/rpc/context";
      import type {
        BebopHandlerContract,
        BebopServiceDefinition,
        BebopServiceHandler,
        DefaultHandlerContract,
      } from "@bebop/runtime/rpc/service";
      import { CanvasService, type Canvas, type CanvasServiceHandler } from "./main.bb.js";
      import type { PaintView } from "./base.bb.js";

      @CanvasService.handler
      export class PlainHandler implements CanvasServiceHandler {
        get_(_req: PaintView): Canvas { return { shapes: [] }; }
        async *watch(_req: PaintView, _ctx: RpcContext): AsyncGenerator<Canvas> { yield { shapes: [] }; }
        async upload(reqs: ReadableStream<PaintView>): Promise<Canvas> {
          for await (const _ of reqs) break;
          return { shapes: [] };
        }
        async *sync(reqs: ReadableStream<PaintView>, _ctx: RpcContext): AsyncGenerator<Canvas> {
          for await (const _ of reqs) yield { shapes: [] };
        }
      }

      interface CustomContext extends RpcContext { readonly tenant: string; }
      interface ExtendedDefault extends DefaultHandlerContract { readonly context: CustomContext; }

      export const extendedHandler: CanvasServiceHandler<ExtendedDefault> = {
        get_(_req, ctx) { return { shapes: [], paints: new Map([[ctx.tenant, {}]]) }; },
        async *watch(_req, ctx) { yield { shapes: [], paints: new Map([[ctx.tenant, {}]]) }; },
        async upload(reqs, ctx) {
          for await (const _ of reqs) break;
          return { shapes: [], paints: new Map([[ctx.tenant, {}]]) };
        },
        async *sync(reqs, ctx) {
          for await (const _ of reqs) yield { shapes: [], paints: new Map([[ctx.tenant, {}]]) };
        },
      };

      export const fromMethods: BebopServiceHandler<typeof CanvasService.methods, ExtendedDefault> = extendedHandler;
      export const toGenerated: CanvasServiceHandler<ExtendedDefault> = fromMethods;

      interface PushServer<Req, Ctx> { readonly onSubscribe: (req: Req, ctx: Ctx) => void; }
      interface PushClient<Req, Res> { readonly onChunk: (req: Req) => void; readonly onEnd: () => Res; }
      interface PushDuplex<Req, Ctx> { readonly onMessage: (req: Req, ctx: Ctx) => void; }

      interface PushContract extends BebopHandlerContract {
        readonly context: CustomContext;
        readonly server: PushServer<this["req"], CustomContext>;
        readonly client: PushClient<this["req"], this["res"]>;
        readonly duplex: PushDuplex<this["req"], CustomContext>;
      }

      export const pushHandler: BebopServiceHandler<typeof CanvasService.methods, PushContract> = {
        get_(_req, ctx) { return { shapes: [], paints: new Map([[ctx.tenant, {}]]) }; },
        watch: { onSubscribe(_req, ctx) { void ctx.tenant; } },
        upload: { onChunk(_req) {}, onEnd() { return { shapes: [] }; } },
        sync: { onMessage(_req, ctx) { void ctx.tenant; } },
      };

      export const sameAsGenerated: CanvasServiceHandler<PushContract> = pushHandler;
      export const backToMethods: BebopServiceHandler<typeof CanvasService.methods, PushContract> = sameAsGenerated;

      // Non-literal MethodType union must not collapse to never
      type GenericHandler = BebopServiceHandler<BebopServiceDefinition["methods"]>;
      type AssertNotNever<T> = [T] extends [never] ? never : true;
      export const notNever: AssertNotNever<GenericHandler[string]> = true;

      // Narrowed request type must be rejected under strictFunctionTypes
      export const badNarrowReq: CanvasServiceHandler = {
        get_(_req) { return { shapes: [] }; },
        // @ts-expect-error cannot narrow PaintView to subtype
        watch(_req: PaintView & { readonly extra: string }) { return []; },
        async upload() { return { shapes: [] }; },
        sync() { return []; },
      };

      // Narrowed CustomContext must not register on plain @CanvasService.handler
      // @ts-expect-error CustomContext is narrower than RpcContext
      @CanvasService.handler
      export class BadCustomContextHandler implements CanvasServiceHandler<ExtendedDefault> {
        get_(_req: PaintView, ctx: CustomContext): Canvas { return { shapes: [], paints: new Map([[ctx.tenant, {}]]) }; }
        async *watch(_req: PaintView, ctx: CustomContext): AsyncGenerator<Canvas> { yield { shapes: [], paints: new Map([[ctx.tenant, {}]]) }; }
        async upload(_reqs: ReadableStream<PaintView>, ctx: CustomContext): Promise<Canvas> { return { shapes: [], paints: new Map([[ctx.tenant, {}]]) }; }
        async *sync(_reqs: ReadableStream<PaintView>, ctx: CustomContext): AsyncGenerator<Canvas> { yield { shapes: [], paints: new Map([[ctx.tenant, {}]]) }; }
      }
    `);
    const contractCheck = spawnSync(
      process.execPath,
      [new URL("../../../node_modules/typescript/bin/tsc", import.meta.url).pathname, "-p", new URL("tsconfig.json", tempDir).pathname],
      {
        cwd: new URL("../../..", import.meta.url),
        encoding: "utf8",
      },
    );
    expect(contractCheck.status, `${contractCheck.stdout}\n${contractCheck.stderr}`).toBe(0);
  });

  test("handles schema type named C, unary-only services, and empty services under noUnusedLocals", async () => {
    const response = generate({
      filesToGenerate: ["edge_services.bop"],
      schemas: [{
        path: "edge_services.bop",
        definitions: [
          {
            kind: DefinitionKind.STRUCT,
            name: "C",
            fqn: "C",
            structDef: { fields: [{ name: "v", type: { kind: TypeKind.UINT32 } }] },
          },
          {
            kind: DefinitionKind.SERVICE,
            name: "CollisionService",
            fqn: "CollisionService",
            serviceDef: {
              methods: [
                {
                  name: "Echo",
                  id: 0x1001,
                  methodType: MethodType.UNARY,
                  requestType: { kind: TypeKind.DEFINED, definedFqn: "C" },
                  responseType: { kind: TypeKind.DEFINED, definedFqn: "C" },
                },
                {
                  name: "Stream",
                  id: 0x1002,
                  methodType: MethodType.SERVER_STREAM,
                  requestType: { kind: TypeKind.DEFINED, definedFqn: "C" },
                  responseType: { kind: TypeKind.DEFINED, definedFqn: "C" },
                },
              ],
            },
          },
          {
            kind: DefinitionKind.SERVICE,
            name: "UnaryOnlyService",
            fqn: "UnaryOnlyService",
            serviceDef: {
              methods: [
                {
                  name: "Ping",
                  id: 0x1003,
                  methodType: MethodType.UNARY,
                  requestType: { kind: TypeKind.DEFINED, definedFqn: "C" },
                  responseType: { kind: TypeKind.DEFINED, definedFqn: "C" },
                },
              ],
            },
          },
          {
            kind: DefinitionKind.SERVICE,
            name: "EmptyService",
            fqn: "EmptyService",
            serviceDef: { methods: [] },
          },
        ],
      }],
    });
    expect(response.error).toBeUndefined();
    const code = response.files?.[0]?.content ?? "";
    expect(code).toContain("export interface CollisionServiceHandler<$Contract extends BebopHandlerContract = DefaultHandlerContract>");
    expect(code).toContain("export interface EmptyServiceHandler<_$Contract extends BebopHandlerContract = DefaultHandlerContract>");
    await mkdir(tempDir, { recursive: true });
    await writeFile(new URL("edge_services.bb.ts", tempDir), code);
    await writeFile(new URL("tsconfig.json", tempDir), JSON.stringify({
      compilerOptions: {
        target: "ESNext",
        module: "Preserve",
        moduleResolution: "bundler",
        strict: true,
        noUnusedLocals: true,
        noUncheckedIndexedAccess: true,
        exactOptionalPropertyTypes: true,
        skipLibCheck: true,
        noEmit: true,
      },
      include: ["edge_services.bb.ts"],
    }, null, 2));
    const check = spawnSync(
      process.execPath,
      [new URL("../../../node_modules/typescript/bin/tsc", import.meta.url).pathname, "-p", new URL("tsconfig.json", tempDir).pathname],
      { cwd: new URL("../../..", import.meta.url), encoding: "utf8" },
    );
    expect(check.status, `${check.stdout}\n${check.stderr}`).toBe(0);
  });

  test("reads and writes encoded plugin protocol messages", () => {
    const encodedRequest = encode(CodeGeneratorRequest, bootstrapRequest());
    const encodedResponse = runGenerator(encodedRequest);
    const response = decode(CodeGeneratorResponse, encodedResponse);

    expect(response.error).toBeUndefined();
    expect(response.files?.length).toBe(2);
  });

  test("generates full-width integer constants from encoded requests", () => {
    const values = [
      {
        name: "MAX_U64",
        kind: TypeKind.UINT64,
        magnitude: (1n << 64n) - 1n,
        negative: false,
        literal: "18446744073709551615n",
      },
      {
        name: "NEG_I128",
        kind: TypeKind.INT128,
        magnitude: (1n << 64n) + 1n,
        negative: true,
        literal: "-18446744073709551617n",
      },
      {
        name: "MIN_I128",
        kind: TypeKind.INT128,
        magnitude: 1n << 127n,
        negative: true,
        literal: "-170141183460469231731687303715884105728n",
      },
      {
        name: "MAX_U128",
        kind: TypeKind.UINT128,
        magnitude: (1n << 128n) - 1n,
        negative: false,
        literal: "340282366920938463463374607431768211455n",
      },
    ];
    const request: CodeGeneratorRequestValue = {
      filesToGenerate: ["numeric.bop"],
      schemas: [{
        path: "numeric.bop",
        definitions: values.map(({ name, kind, magnitude, negative }) => ({
          kind: DefinitionKind.CONST,
          name,
          fqn: name,
          constDef: {
            type: { kind },
            value: { kind: LiteralKind.INT, integerValue: { magnitude, negative } },
          },
        })),
      }],
    };
    const response = decode(CodeGeneratorResponse, runGenerator(encode(CodeGeneratorRequest, request)));
    expect(response.error).toBeUndefined();
    const code = response.files?.[0]?.content;
    for (const { name, literal } of values) {
      expect(code).toContain(`export const ${name}: bigint = ${literal};`);
    }
  });

  test("can target a custom runtime import module", () => {
    const response = generate({
      ...bootstrapRequest(),
      parameter: "generated/runtime",
      hostOptions: new Map([["runtime-import", "source"]]),
    });

    expect(response.error).toBeUndefined();
    expect(response.files?.[0]?.content).toContain(`from "./error.js";`);
    expect(response.files?.[0]?.content).toContain(`from "./wire.js";`);
    expect(response.files?.[0]?.content).not.toContain("function stringSize");
    expect(response.files?.[0]?.content).not.toContain("function readFixedArray");
    expect(response.files?.[0]?.content).not.toContain("package_");
  });

  test("generates UUID maps and fields that share names with view members", async () => {
    const response = generate({
      filesToGenerate: ["names.bop"],
      schemas: [{
        path: "names.bop",
        definitions: [{
          name: "Names",
          fqn: "Names",
          kind: DefinitionKind.STRUCT,
          viewIndexId: 74n,
          structDef: { fields: [
            { name: "encoded", type: { kind: TypeKind.UINT32 } },
            { name: "encodedField", type: { kind: TypeKind.UINT32 } },
            { name: "ids", type: {
              kind: TypeKind.MAP,
              mapKey: { kind: TypeKind.UUID },
              mapValue: { kind: TypeKind.UINT32 },
            } },
          ] },
        }],
      }],
    });
    expect(response.error).toBeUndefined();
    await mkdir(tempDir, { recursive: true });
    const file = new URL("names.bb.ts", tempDir);
    await writeFile(file, response.files?.[0]?.content ?? "");
    const { Names } = await import(file.href);

    const lower = "01234567-89ab-cdef-0123-456789abcdef";
    const upper = lower.toUpperCase();
    const source = { encoded: 11, encodedField: 17, ids: new Map([[upper, 42]]) };
    const plain = Names.encode(source);
    const indexed = Names.encode(source, { index: true });
    expect(Names.decode(plain).ids.get(lower)).toBe(42);
    for (const options of [
      undefined, { mapLookup: "hash" }, { index: indexed.index },
      { index: indexed.index, mapLookup: "hash" },
    ]) {
      const bytes = options?.index ? indexed.payload : plain;
      const view = Names.view(bytes, options);
      expect(view.encodedFieldField).toBe(11);
      expect(view.encodedField).toBe(17);
      expect(view.ids.get(lower)).toBe(42);
      expect(view.ids.get(upper)).toBe(42);
      expect(view.ids.has(upper)).toBe(true);
    }

    source.ids.set(lower, 43);
    expect(() => Names.encode(source)).toThrow("duplicate UUID");
    expect(() => Names.encode(source, { index: true })).toThrow("duplicate UUID");
  });

  test("returns protocol errors instead of throwing", () => {
    const response = decode(CodeGeneratorResponse, runGenerator(new Uint8Array()));

    expect(response.error).toContain("empty input");
  });

  test("supports custom runtime-import for UUID maps, bfloat16 constants, bebop.Empty, and zero-active-field messages", async () => {
    const deprecated = [{ fqn: "bebop.deprecated" }];
    const response = generate({
      filesToGenerate: ["extras.bop"],
      hostOptions: new Map([["runtime-import", "@bebop/runtime"]]),
      schemas: [{
        path: "extras.bop",
        definitions: [
          {
            kind: DefinitionKind.CONST,
            name: "HALF_BFLOAT",
            fqn: "HALF_BFLOAT",
            constDef: {
              type: { kind: TypeKind.BFLOAT16 },
              value: { kind: LiteralKind.FLOAT, floatValue: 1.5 },
            },
          },
          {
            kind: DefinitionKind.STRUCT,
            name: "EmptyWrapper",
            fqn: "EmptyWrapper",
            viewIndexId: 80n,
            structDef: {
              fields: [
                { name: "unit", type: { kind: TypeKind.DEFINED, definedFqn: "bebop.Empty" } },
                {
                  name: "units",
                  type: {
                    kind: TypeKind.FIXED_ARRAY,
                    fixedArraySize: 2,
                    fixedArrayElement: { kind: TypeKind.DEFINED, definedFqn: "bebop.Empty" },
                  },
                },
              ],
            },
          },
          {
            kind: DefinitionKind.STRUCT,
            name: "UuidHolder",
            fqn: "UuidHolder",
            viewIndexId: 81n,
            structDef: {
              fields: [
                {
                  name: "ids",
                  type: {
                    kind: TypeKind.MAP,
                    mapKey: { kind: TypeKind.UUID },
                    mapValue: { kind: TypeKind.UINT32 },
                  },
                },
              ],
            },
          },
          {
            kind: DefinitionKind.MESSAGE,
            name: "EmptyMsg",
            fqn: "EmptyMsg",
            viewIndexId: 82n,
            messageDef: { fields: [] },
          },
          {
            kind: DefinitionKind.MESSAGE,
            name: "AllDeprecatedMsg",
            fqn: "AllDeprecatedMsg",
            viewIndexId: 83n,
            messageDef: {
              fields: [
                { name: "old_val", index: 1, type: { kind: TypeKind.STRING }, decorators: deprecated },
              ],
            },
          },
          {
            kind: DefinitionKind.MESSAGE,
            name: "MixedDeprecatedMsg",
            fqn: "MixedDeprecatedMsg",
            viewIndexId: 84n,
            messageDef: {
              fields: [
                { name: "old_val", index: 1, type: { kind: TypeKind.STRING }, decorators: deprecated },
                { name: "live", index: 2, type: { kind: TypeKind.UINT32 } },
              ],
            },
          },
        ],
      }],
    });
    expect(response.error).toBeUndefined();
    const generated = response.files?.[0]?.content ?? "";
    expect(generated).toContain("export const HALF_BFLOAT: BFloat16 = BFloat16.fromNumber(1.5);");
    expect(generated).toContain("requireUniqueUUIDKeys");

    // Verify custom runtime-import using root "@bebop/runtime" barrel (not subpaths).
    const customImportResponse = generate({
      filesToGenerate: ["custom.bop"],
      hostOptions: new Map([["runtime-import", "@bebop/runtime"]]),
      schemas: [{
        path: "custom.bop",
        definitions: [{
          kind: DefinitionKind.STRUCT,
          name: "CustomUuid",
          fqn: "CustomUuid",
          structDef: {
            fields: [{
              name: "ids",
              type: { kind: TypeKind.MAP, mapKey: { kind: TypeKind.UUID }, mapValue: { kind: TypeKind.UINT32 } },
            }],
          },
        }],
      }],
    });
    expect(customImportResponse.error).toBeUndefined();

    // Also test a non-"@bebop/runtime" module specifier that resolves to @bebop/runtime root!
    const barrelResponse = generate({
      filesToGenerate: ["barrel.bop"],
      hostOptions: new Map([["runtime-import", "./custom-runtime.js"]]),
      schemas: [{
        path: "barrel.bop",
        definitions: [{
          kind: DefinitionKind.STRUCT,
          name: "BarrelUuid",
          fqn: "BarrelUuid",
          viewIndexId: 85n,
          structDef: {
            fields: [{
              name: "ids",
              type: { kind: TypeKind.MAP, mapKey: { kind: TypeKind.UUID }, mapValue: { kind: TypeKind.FLOAT16 } },
            }],
          },
        }],
      }],
    });
    expect(barrelResponse.error).toBeUndefined();
    expect(barrelResponse.files?.[0]?.content).toContain(`from "./custom-runtime.js"`);
    expect(barrelResponse.files?.[0]?.content).toContain("requireUniqueUUIDKeys");

    await mkdir(tempDir, { recursive: true });
    await writeFile(new URL("custom-runtime.ts", tempDir), `export * from "@bebop/runtime";\n`);
    await writeFile(new URL("extras.bb.ts", tempDir), generated);
    await writeFile(new URL("barrel.bb.ts", tempDir), barrelResponse.files?.[0]?.content ?? "");
    await writeFile(new URL("usage.ts", tempDir), `
import assert from "node:assert/strict";
import { BFloat16, BebopWriter, viewIndexNone } from "@bebop/runtime";
import type { BebopGeneratedCodec, BebopViewCodec } from "@bebop/runtime";
import { AllDeprecatedMsg, EmptyMsg, EmptyWrapper, HALF_BFLOAT, MixedDeprecatedMsg, UuidHolder } from "./extras.bb.js";
import { BarrelUuid } from "./barrel.bb.js";

assert.equal(BFloat16.toNumber(HALF_BFLOAT), 1.5);

// EmptyWrapper is fixed-size (0 wire bytes): valid empty index works; non-empty root rejected.
const emptyEnc = EmptyWrapper.encode({ unit: {}, units: [{}, {}] }, { index: true });
assert.equal(emptyEnc.payload.length, 0);
assert.equal(emptyEnc.index.length, 28);
assert.equal(EmptyWrapper.view(emptyEnc.payload, { index: emptyEnc.index }).encoded.length, 0);

// Zero-active-field messages validate their root block and deprecated slots in checked mode.
const emptyMsgEnc = EmptyMsg.encode({}, { index: true });
assert.equal(EmptyMsg.view(emptyMsgEnc.payload, { index: emptyMsgEnc.index }).encoded.length, 5);
const emptyHeader = new BebopWriter(28);
emptyHeader.writeUint128(EmptyMsg.schemaId);
emptyHeader.writeUint32(emptyMsgEnc.payload.length);
emptyHeader.writeUint32(viewIndexNone);
emptyHeader.writeUint32(0);
assert.throws(() => EmptyMsg.view(emptyMsgEnc.payload, { index: emptyHeader.toArray() }), /malformed/);

const allDepEnc = AllDeprecatedMsg.encode({}, { index: true });
assert.equal(AllDeprecatedMsg.view(allDepEnc.payload, { index: allDepEnc.index }).oldVal, undefined);
const badDepSlot = allDepEnc.index.slice();
new DataView(badDepSlot.buffer).setUint32(28 + 9, 4, true);
assert.throws(() => AllDeprecatedMsg.view(allDepEnc.payload, { index: badDepSlot }), /malformed/);

const mixedEnc = MixedDeprecatedMsg.encode({ live: 7 }, { index: true });
assert.equal(MixedDeprecatedMsg.view(mixedEnc.payload, { index: mixedEnc.index }).live, 7);
const badMixedDep = mixedEnc.index.slice();
new DataView(badMixedDep.buffer).setUint32(28 + 9, 4, true);
assert.throws(() => MixedDeprecatedMsg.view(mixedEnc.payload, { index: badMixedDep }), /malformed/);

// BebopGeneratedCodec and BebopViewCodec accept BebopEncodeOptions and BebopViewOptions.
const genCodec: BebopGeneratedCodec<MixedDeprecatedMsg, ReturnType<typeof MixedDeprecatedMsg.view>> = MixedDeprecatedMsg;
const viewCodec: BebopViewCodec<MixedDeprecatedMsg, ReturnType<typeof MixedDeprecatedMsg.view>> = MixedDeprecatedMsg;
const mixedFromGeneric = genCodec.encode({ live: 9 }, { index: true });
assert.equal("index" in mixedFromGeneric, true);
if ("index" in mixedFromGeneric) {
  assert.equal(viewCodec.view(mixedFromGeneric.payload, { index: mixedFromGeneric.index }).live, 9);
}

// Custom runtime-import UUID map works.
const id = "01234567-89ab-cdef-0123-456789abcdef";
const barrelEnc = BarrelUuid.encode({ ids: new Map([[id, 1.5]]) }, { index: true });
assert.equal(BarrelUuid.view(barrelEnc.payload, { index: barrelEnc.index }).ids.get(id), 1.5);
const holderEnc = UuidHolder.encode({ ids: new Map([[id, 42]]) }, { index: true });
assert.equal(UuidHolder.view(holderEnc.payload, { index: holderEnc.index }).ids.get(id), 42);
`);
    await writeFile(new URL("tsconfig.json", tempDir), JSON.stringify({
      compilerOptions: {
        target: "ESNext",
        module: "Preserve",
        moduleResolution: "bundler",
        strict: true,
        noUncheckedIndexedAccess: true,
        exactOptionalPropertyTypes: true,
        skipLibCheck: true,
        outDir: "js",
        types: ["node"],
      },
      include: ["*.ts"],
    }, null, 2));

    const compile = spawnSync(
      process.execPath,
      [new URL("../../../node_modules/typescript/bin/tsc", import.meta.url).pathname, "-p", new URL("tsconfig.json", tempDir).pathname],
      { cwd: new URL("../../..", import.meta.url), encoding: "utf8" },
    );
    expect(compile.status, `${compile.stdout}\n${compile.stderr}`).toBe(0);

    const runtime = spawnSync(
      process.execPath,
      [new URL("js/usage.js", tempDir).pathname],
      { cwd: new URL("../../..", import.meta.url), encoding: "utf8" },
    );
    expect(runtime.status, `${runtime.stdout}\n${runtime.stderr}`).toBe(0);
  });

  test("rejects unknown defined types in view skip generation", () => {
    const response = decode(CodeGeneratorResponse, runGenerator(encode(CodeGeneratorRequest, {
      filesToGenerate: ["broken.bop"],
      schemas: [{
        path: "broken.bop",
        definitions: [{
          kind: DefinitionKind.STRUCT,
          name: "Broken",
          fqn: "Broken",
          structDef: {
            fields: [{
              name: "items",
              type: {
                kind: TypeKind.ARRAY,
                arrayElement: { kind: TypeKind.DEFINED, definedFqn: "missing.Type" },
              },
            }],
          },
        }],
      }],
    })));
    expect(response.error).toContain("unknown type missing.Type");
  });

  test("resolves imported well-known bebop/json.bop, bebop/empty.bop, and bebop/any.bop to @bebop/runtime/*", async () => {
    const response = generate({
      filesToGenerate: ["doc.bop"],
      compilerVersion: { major: 2026, minor: 0, patch: 0, suffix: "" },
      schemas: [
        {
          path: "bebop/json.bop",
          package: "bebop",
          definitions: [
            { kind: DefinitionKind.STRUCT, name: "Null", fqn: "bebop.Null", structDef: { fields: [] } },
            { kind: DefinitionKind.UNION, name: "Value", fqn: "bebop.Value", viewIndexId: 1n, unionDef: { branches: [] } },
            { kind: DefinitionKind.MESSAGE, name: "Object", fqn: "bebop.Object", viewIndexId: 2n, messageDef: { fields: [] } },
            { kind: DefinitionKind.MESSAGE, name: "List", fqn: "bebop.List", viewIndexId: 3n, messageDef: { fields: [] } },
          ],
        },
        {
          path: "bebop/empty.bop",
          package: "bebop",
          definitions: [
            { kind: DefinitionKind.STRUCT, name: "Empty", fqn: "bebop.Empty", structDef: { fields: [] } },
          ],
        },
        {
          path: "bebop/any.bop",
          package: "bebop",
          definitions: [
            {
              kind: DefinitionKind.STRUCT,
              name: "Any",
              fqn: "bebop.Any",
              viewIndexId: 4n,
              structDef: {
                fields: [
                  { name: "type_url", type: { kind: TypeKind.STRING } },
                  { name: "value", type: { kind: TypeKind.ARRAY, arrayElement: { kind: TypeKind.BYTE } } },
                ],
              },
            },
          ],
        },
        {
          path: "doc.bop",
          package: "app",
          imports: ["bebop/json.bop", "bebop/empty.bop", "bebop/any.bop"],
          definitions: [
            {
              kind: DefinitionKind.STRUCT,
              name: "Envelope",
              fqn: "app.Envelope",
              viewIndexId: 10n,
              structDef: {
                fields: [
                  { name: "meta", type: { kind: TypeKind.DEFINED, definedFqn: "bebop.Object" } },
                  { name: "items", type: { kind: TypeKind.DEFINED, definedFqn: "bebop.List" } },
                  { name: "val", type: { kind: TypeKind.DEFINED, definedFqn: "bebop.Value" } },
                  { name: "nil", type: { kind: TypeKind.DEFINED, definedFqn: "bebop.Null" } },
                  { name: "empty", type: { kind: TypeKind.DEFINED, definedFqn: "bebop.Empty" } },
                  { name: "payload", type: { kind: TypeKind.DEFINED, definedFqn: "bebop.Any" } },
                ],
              },
            },
            {
              kind: DefinitionKind.SERVICE,
              name: "DocService",
              fqn: "app.DocService",
              serviceDef: {
                methods: [
                  {
                    name: "Ping",
                    id: 0x5001,
                    methodType: MethodType.UNARY,
                    requestType: { kind: TypeKind.DEFINED, definedFqn: "bebop.Empty" },
                    responseType: { kind: TypeKind.DEFINED, definedFqn: "bebop.Empty" },
                  },
                  {
                    name: "Patch",
                    id: 0x5002,
                    methodType: MethodType.UNARY,
                    requestType: { kind: TypeKind.DEFINED, definedFqn: "bebop.Object" },
                    responseType: { kind: TypeKind.DEFINED, definedFqn: "bebop.Any" },
                  },
                ],
              },
            },
          ],
        },
      ],
    });

    expect(response.error).toBeUndefined();
    const content = response.files?.[0]?.content ?? "";
    expect(content).toContain(`from "@bebop/runtime/json"`);
    expect(content).toContain(`from "@bebop/runtime/empty"`);
    expect(content).toContain(`from "@bebop/runtime/any"`);
    expect(content).not.toContain("./json.bb.js");
    expect(content).not.toContain("./empty.bb.js");
    expect(content).not.toContain("./any.bb.js");
    expect(content).toContain("BebopObject.writeIndexed(");
    expect(content).not.toContain("BebopAny.writeIndexed(");

    await mkdir(tempDir, { recursive: true });
    await writeFile(new URL("doc.bb.ts", tempDir), content);
    await writeFile(new URL("tsconfig.json", tempDir), JSON.stringify({
      compilerOptions: {
        target: "ESNext",
        module: "Preserve",
        moduleResolution: "bundler",
        strict: true,
        noUncheckedIndexedAccess: true,
        exactOptionalPropertyTypes: true,
        noUnusedLocals: true,
        skipLibCheck: true,
        noEmit: true,
      },
      include: ["*.ts"],
    }, null, 2));

    const result = spawnSync(
      process.execPath,
      [new URL("../../../node_modules/typescript/bin/tsc", import.meta.url).pathname, "-p", new URL("tsconfig.json", tempDir).pathname],
      { cwd: new URL("../../..", import.meta.url), encoding: "utf8" },
    );
    expect(result.status, `${result.stdout}\n${result.stderr}`).toBe(0);

    // Regenerating bebop/json.bop itself must NOT self-import @bebop/runtime/json
    const selfJson = generate({
      filesToGenerate: ["bebop/json.bop"],
      compilerVersion: { major: 2026, minor: 0, patch: 0, suffix: "" },
      schemas: [
        {
          path: "bebop/json.bop",
          package: "bebop",
          definitions: [
            { kind: DefinitionKind.STRUCT, name: "Null", fqn: "bebop.Null", structDef: { fields: [] } },
            {
              kind: DefinitionKind.MESSAGE,
              name: "Object",
              fqn: "bebop.Object",
              messageDef: {
                fields: [{ name: "nil", index: 1, type: { kind: TypeKind.DEFINED, definedFqn: "bebop.Null" } }],
              },
            },
          ],
        },
      ],
    });
    expect(selfJson.error).toBeUndefined();
    expect(selfJson.files?.[0]?.content).not.toContain("@bebop/runtime/json");
  });
});

function bootstrapRequest(): CodeGeneratorRequestValue {
  return {
    filesToGenerate: ["base.bop", "main.bop"],
    compilerVersion: { major: 2026, minor: 0, patch: 0, suffix: "" },
    schemas: [
      {
        path: "base.bop",
        package: "base",
        definitions: [
          {
            kind: DefinitionKind.ENUM,
            name: "Color",
            fqn: "base.Color",
            enumDef: {
              baseType: TypeKind.BYTE,
              isFlags: false,
              members: [
                { name: "RED", value: 1n },
                { name: "BLUE", value: 2n },
              ],
            },
          },
          {
            kind: DefinitionKind.STRUCT,
            name: "Point",
            fqn: "base.Point",
            structDef: {
              fields: [
                { name: "x", type: { kind: TypeKind.INT32 } },
                { name: "y", type: { kind: TypeKind.INT32 } },
                { name: "shade", type: { kind: TypeKind.DEFINED, definedFqn: "base.Color" } },
              ],
            },
          },
          {
            kind: DefinitionKind.MESSAGE,
            name: "Paint",
            fqn: "base.Paint",
            messageDef: {
              fields: [
                { name: "name", index: 1, type: { kind: TypeKind.STRING } },
                { name: "point", index: 2, type: { kind: TypeKind.DEFINED, definedFqn: "base.Point" } },
                { name: "samples", index: 3, type: { kind: TypeKind.ARRAY, arrayElement: { kind: TypeKind.FLOAT32 } } },
                { name: "stamp", index: 4, type: { kind: TypeKind.TIMESTAMP } },
                { name: "id", index: 5, type: { kind: TypeKind.UUID } },
                { name: "rgba", index: 6, type: { kind: TypeKind.FIXED_ARRAY, fixedArrayElement: { kind: TypeKind.BYTE }, fixedArraySize: 4 } },
              ],
            },
          },
          {
            kind: DefinitionKind.CONST,
            name: "GREETING",
            fqn: "base.GREETING",
            constDef: {
              type: { kind: TypeKind.STRING },
              value: { kind: LiteralKind.STRING, stringValue: "hello" },
            },
          },
          {
            kind: DefinitionKind.CONST,
            name: "ANSWER",
            fqn: "base.ANSWER",
            constDef: {
              type: { kind: TypeKind.INT32 },
              value: { kind: LiteralKind.INT, intValue: 42n },
            },
          },
          {
            kind: DefinitionKind.CONST,
            name: "LARGE",
            fqn: "base.LARGE",
            constDef: {
              type: { kind: TypeKind.INT64 },
              value: { kind: LiteralKind.INT, intValue: 42n },
            },
          },
        ],
      },
      {
        path: "main.bop",
        package: "main",
        imports: ["base.bop"],
        definitions: [
          {
            kind: DefinitionKind.UNION,
            name: "Shape",
            fqn: "main.Shape",
            nested: [
              {
                kind: DefinitionKind.MESSAGE,
                name: "Circle",
                fqn: "main.Shape.Circle",
                messageDef: {
                  fields: [
                    { name: "radius", index: 1, type: { kind: TypeKind.FLOAT64 } },
                  ],
                },
              },
            ],
            unionDef: {
              branches: [
                { name: "point", discriminator: 1, typeRefFqn: "base.Point" },
                { name: "circle", discriminator: 2, inlineFqn: "main.Shape.Circle" },
              ],
            },
          },
          {
            kind: DefinitionKind.MESSAGE,
            name: "Canvas",
            fqn: "main.Canvas",
            messageDef: {
              fields: [
                { name: "shapes", index: 1, type: { kind: TypeKind.ARRAY, arrayElement: { kind: TypeKind.DEFINED, definedFqn: "main.Shape" } } },
                { name: "paints", index: 2, type: { kind: TypeKind.MAP, mapKey: { kind: TypeKind.STRING }, mapValue: { kind: TypeKind.DEFINED, definedFqn: "base.Paint" } } },
              ],
            },
          },
          {
            kind: DefinitionKind.SERVICE,
            name: "CanvasService",
            fqn: "main.CanvasService",
            serviceDef: {
              methods: [
                {
                  name: "Get",
                  id: 0xA3F7_3AA7,
                  methodType: MethodType.UNARY,
                  requestType: { kind: TypeKind.DEFINED, definedFqn: "base.Paint" },
                  responseType: { kind: TypeKind.DEFINED, definedFqn: "main.Canvas" },
                },
                {
                  name: "Watch",
                  id: 0xBB7F_3698,
                  methodType: MethodType.SERVER_STREAM,
                  requestType: { kind: TypeKind.DEFINED, definedFqn: "base.Paint" },
                  responseType: { kind: TypeKind.DEFINED, definedFqn: "main.Canvas" },
                },
                {
                  name: "Upload",
                  id: 0xC1A3_0C3B,
                  methodType: MethodType.CLIENT_STREAM,
                  requestType: { kind: TypeKind.DEFINED, definedFqn: "base.Paint" },
                  responseType: { kind: TypeKind.DEFINED, definedFqn: "main.Canvas" },
                },
                {
                  name: "Sync",
                  id: 0x317F_5C17,
                  methodType: MethodType.DUPLEX_STREAM,
                  requestType: { kind: TypeKind.DEFINED, definedFqn: "base.Paint" },
                  responseType: { kind: TypeKind.DEFINED, definedFqn: "main.Canvas" },
                },
              ],
            },
          },
        ],
      },
    ],
  };
}
