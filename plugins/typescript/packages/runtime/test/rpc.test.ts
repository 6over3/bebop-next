import conformance from "../../../../../tests/fixtures/rpc/conformance.json" with { type: "json" };
import { describe, expect, test } from "vitest";
import { decode, encode, type BebopCodec } from "../src/codec.js";
import { BatchResults, createBatch } from "../src/rpc/batch.js";
import { bufferedPayload } from "../src/rpc/buffered-payload.js";
import {
  StreamResponse,
  clientStreamCall,
  duplexStreamCall,
  serverStreamCall,
  unaryCall,
  type BebopChannel,
  type RpcResponse,
} from "../src/rpc/channel.js";
import { peerInfoKey, RpcContext, withDeadline } from "../src/rpc/context.js";
import { BebopRouterBuilder } from "../src/rpc/router.js";
import type { BebopRouter } from "../src/rpc/router.js";
import { FutureDispatcher } from "../src/rpc/future.js";
import { InMemoryFutureStorage } from "../src/rpc/future-storage.js";
import type { BebopUUID } from "../src/uuid.js";
import type { BebopViewCodec } from "../src/reflection.js";
import { defineService } from "../src/rpc/service.js";
import { decodeFrameCall, Frame, FrameWriter, readFrames } from "../src/rpc/frame.js";
import { BatchOutcome, BatchRequest, BatchResponse, CallHeader, FrameFlags, FutureCancelRequest, MethodType, StatusCode } from "../src/rpc.bb.js";
import { BebopViewReader } from "../src/view.js";
import type { BebopReader, BebopReaderOptions, BebopWriter } from "../src/wire.js";

const Uint32Codec = {
  readFrom(reader: BebopReader): number {
    return reader.readUint32();
  },
  writeInto(writer: BebopWriter, value: number): void {
    writer.writeUint32(value);
  },
  encodedSize(): number {
    return 4;
  },
  view(bytes: Uint8Array, options?: BebopReaderOptions): number {
    const reader = new BebopViewReader(bytes, options);
    const value = this.readView(reader);
    reader.finish();
    return value;
  },
  readView(reader: BebopViewReader): number {
    return reader.readUint32();
  },
} satisfies BebopCodec<number> & BebopViewCodec<number, number>;

interface DoubleHandler {
  double(request: number): number | PromiseLike<number>;
}

interface TripleHandler {
  triple(request: number): number | PromiseLike<number>;
}

const DoubleService = defineService(
  "DoubleService",
  {
    double: {
      id: 1102,
      name: "Double",
      methodType: MethodType.UNARY,
      request: Uint32Codec,
      response: Uint32Codec,
      requestTypeUrl: "type.bebop.sh/test.Number",
      responseTypeUrl: "type.bebop.sh/test.Number",
    },
  },
  (builder, handler: DoubleHandler, methods) => builder.registerUnary(
    methods.double,
    (request) => handler.double(request),
  ),
);

const TripleService = defineService(
  "TripleService",
  {
    triple: {
      id: 1103,
      name: "Triple",
      methodType: MethodType.UNARY,
      request: Uint32Codec,
      response: Uint32Codec,
      requestTypeUrl: "type.bebop.sh/test.Number",
      responseTypeUrl: "type.bebop.sh/test.Number",
    },
  },
  (builder, handler: TripleHandler, methods) => builder.registerUnary(
    methods.triple,
    (request) => handler.triple(request),
  ),
);

class DecoratedDoubleHandler implements DoubleHandler, TripleHandler {
  double(request: number): number {
    return request * 2;
  }

  triple(request: number): number {
    return request * 3;
  }
}

DoubleService.handler(DecoratedDoubleHandler, {
  kind: "class",
  name: "DecoratedDoubleHandler",
  metadata: {},
  addInitializer() {},
});
TripleService.handler(DecoratedDoubleHandler, {
  kind: "class",
  name: "DecoratedDoubleHandler",
  metadata: {},
  addInitializer() {},
});

describe("Bebop RPC frames", () => {
  test("writes headers and payloads directly without joining them", async () => {
    const chunks: Uint8Array[] = [];
    const writer = new FrameWriter(new WritableStream({
      write(chunk) { chunks.push(chunk); },
    }));
    const payload = new Uint8Array([1, 2, 3]);

    await writer.data(payload, 7);
    await writer.close();

    expect(chunks).toHaveLength(2);
    expect(chunks[1]).toBe(payload);
    expect(frameValue(Frame.decode(concatenate(chunks)))).toEqual(
      frameValue(new Frame(payload, 0, 7)),
    );
    await expect(writer.data(payload)).rejects.toThrow("frame writer is closed");
  });

  test("rejects unknown flags and values that would truncate on the wire", () => {
    expect(() => new Frame(new Uint8Array(), 0x80)).toThrow("invalid frame flags");
    expect(() => new Frame(new Uint8Array(), 0x10)).toThrow("CURSOR flag requires a cursor");
    expect(() => new Frame(new Uint8Array(), FrameFlags.CALL | FrameFlags.END_STREAM)).toThrow(
      "CALL flag cannot be combined",
    );
    expect(() => new Frame(new Uint8Array(), FrameFlags.CALL | FrameFlags.CANCEL)).toThrow(
      "CALL flag cannot be combined",
    );
    expect(() => new Frame(new Uint8Array(), FrameFlags.CANCEL | FrameFlags.END_STREAM)).toThrow(
      "CANCEL flag cannot be combined",
    );
    expect(() => new Frame(new Uint8Array([1]), FrameFlags.CANCEL)).toThrow(
      "CANCEL frame must have an empty payload",
    );
    expect(() => new Frame(new Uint8Array(), 0, 0x1_0000_0000)).toThrow("invalid frame stream ID");
    expect(() => new Frame(new Uint8Array(), 0, 0, -1n)).toThrow("invalid frame cursor");
  });

  test("round-trips CALL and CANCEL frames through FrameWriter, Frame.decode, and readFrames", async () => {
    const chunks: Uint8Array[] = [];
    const writer = new FrameWriter(new WritableStream({
      write(chunk) { chunks.push(chunk); },
    }));
    const rawHeader = encode(CallHeader, { methodId: 0x1234, metadata: new Map([["x-k", "v"]]) });

    await writer.call({ methodId: 0x1234, metadata: new Map([["x-k", "v"]]) }, 1);
    await writer.call(rawHeader, 3);
    await writer.cancel(1);
    await writer.close();

    const frames = await collect(readFrames(byteStream(chunks)));
    expect(frames).toHaveLength(3);

    expect(frames[0]?.isCall).toBe(true);
    expect(frames[0]?.isCancel).toBe(false);
    expect(frames[0]?.header.streamId).toBe(1);
    expect(decodeFrameCall(frames[0]!)).toEqual({
      methodId: 0x1234,
      deadline: undefined,
      metadata: new Map([["x-k", "v"]]),
      cursor: undefined,
    });

    expect(frames[1]?.isCall).toBe(true);
    expect(frames[1]?.header.streamId).toBe(3);
    expect(decodeFrameCall(frames[1]!)).toEqual({
      methodId: 0x1234,
      deadline: undefined,
      metadata: new Map([["x-k", "v"]]),
      cursor: undefined,
    });

    expect(frames[2]?.isCancel).toBe(true);
    expect(frames[2]?.isCall).toBe(false);
    expect(frames[2]?.header.streamId).toBe(1);
    expect(frames[2]?.payload.byteLength).toBe(0);
    expect(decodeFrameCall(frames[2]!)).toBeUndefined();

    const directDecodedCall = Frame.decode(new Frame(rawHeader, FrameFlags.CALL, 5).encode());
    expect(directDecodedCall.isCall).toBe(true);
    expect(directDecodedCall.isCursor).toBe(false);
    expect(decodeFrameCall(directDecodedCall)?.methodId).toBe(0x1234);

    const directDecodedCancel = Frame.decode(new Frame(new Uint8Array(), FrameFlags.CANCEL, 5).encode());
    expect(directDecodedCancel.isCancel).toBe(true);
    expect(directDecodedCancel.payload.byteLength).toBe(0);

    // FrameWriter.call rejects synchronously-invalid headers, empty Uint8Arrays, wrong views, and oversized payloads via Promise
    const limitedWriter = new FrameWriter(new WritableStream(), { maxPayloadSize: 16 });
    await expect(limitedWriter.call({ methodId: -1 })).rejects.toThrow("uint32 value is out of range");
    await expect(limitedWriter.call(new Uint8Array(0))).rejects.toThrow("CALL frame payload must not be empty");
    await expect(limitedWriter.call(new Int32Array([1]) as unknown as Uint8Array)).rejects.toThrow(
      "CALL frame payload must be a CallHeader or Uint8Array",
    );
    await expect(limitedWriter.call({ methodId: 1, metadata: new Map([["x", "toolong"]]) })).rejects.toThrow(
      "frame payload too large",
    );
    await limitedWriter.close();
    await expect(limitedWriter.call({ methodId: -1 })).rejects.toThrow("frame writer is closed");

    // Non-empty CANCEL payload fails immediately on header read in FrameDecoder
    const badCancelHeader = new Uint8Array([1, 0, 0, 0, FrameFlags.CANCEL, 1, 0, 0, 0]);
    await expect(collect(readFrames(byteStream([badCancelHeader]))))
      .rejects.toThrow("CANCEL frame must have an empty payload");
  });

  test("rejects invalid frame writes through the returned promise", async () => {
    const writer = new FrameWriter(new WritableStream());
    const frame = new Frame(new Uint8Array());
    Reflect.set(frame.header, "flags", FrameFlags.CURSOR);

    await expect(writer.write(frame)).rejects.toThrow("CURSOR flag requires a cursor");
    await writer.close();
  });

  test("keeps concurrent frame writes atomic", async () => {
    const chunks: Uint8Array[] = [];
    const writer = new FrameWriter(new WritableStream({
      async write(chunk) {
        await Promise.resolve();
        chunks.push(chunk);
      },
    }));

    await Promise.all([
      writer.data(new Uint8Array([1, 2]), 1),
      writer.data(new Uint8Array([3, 4]), 2),
    ]);
    await writer.close();

    const frames = await collect(readFrames(byteStream(chunks)));
    expect(frames.map(frameValue)).toEqual([
      frameValue(new Frame(new Uint8Array([1, 2]), 0, 1)),
      frameValue(new Frame(new Uint8Array([3, 4]), 0, 2)),
    ]);
  });

  test("decodes frames across every boundary and one-byte transport chunks", async () => {
    const expected = [
      new Frame(new Uint8Array([1, 2, 3]), 0, 7),
      new Frame(new Uint8Array([4, 5]), 0, 8, 123n),
      new Frame(new Uint8Array(), 1, 9),
    ];
    const encoded = concatenate(expected.map((frame) => frame.encode()));

    for (let split = 0; split <= encoded.length; split++) {
      const actual = await collect(readFrames(byteStream([
        encoded.slice(0, split),
        encoded.slice(split),
      ])));
      expect(actual.map(frameValue)).toEqual(expected.map(frameValue));
    }

    const actual = await collect(readFrames(byteStream([...encoded].map((byte) => new Uint8Array([byte])))));
    expect(actual.map(frameValue)).toEqual(expected.map(frameValue));
  });

  test("rejects a truncated final frame", async () => {
    const encoded = new Frame(new Uint8Array([1, 2, 3])).encode();
    await expect(collect(readFrames(byteStream([encoded.slice(0, -1)]))))
      .rejects.toThrow("incomplete frame");
  });
});

describe("generated aggregate views", () => {
  test("preserves typed union branches and lazy nested collections", () => {
    const outcome: BatchOutcome = {
      kind: "success",
      value: {
        payloads: [new Uint8Array([1, 2, 3])],
        metadata: new Map([["trace-id", "abc"]]),
      },
    };
    const view = BatchOutcome.view(BatchOutcome.encode(outcome));

    expect(view.kind).toBe("success");
    if (view.kind !== "success") throw new Error("expected success view");
    expect(view.value.payloads.get(0).toArray()).toEqual([1, 2, 3]);
    expect(view.value.metadata.get("trace-id")?.string).toBe("abc");
    expect(view.decoded()).toEqual(outcome);
  });

  test("rejects trailing bytes inside a known union branch", () => {
    const encoded = BatchOutcome.encode({
      kind: "success",
      value: { payloads: [new Uint8Array([1])], metadata: new Map() },
    });
    const malformed = new Uint8Array(encoded.length + 1);
    malformed.set(encoded);
    new DataView(malformed.buffer).setUint32(0, encoded.length - 3, true);

    expect(() => BatchOutcome.decode(malformed)).toThrow("length-prefixed value contains trailing data");
    expect(() => BatchOutcome.view(malformed)).toThrow("Bebop value contains trailing data");
  });
});

describe("Bebop RPC interceptors", () => {
  test("compose around the handler in registration order", async () => {
    const events: string[] = [];
    const method = {
      id: 1100,
      name: "double",
      methodType: MethodType.UNARY,
      request: Uint32Codec,
      response: Uint32Codec,
      requestTypeUrl: "type.bebop.sh/test.Request",
      responseTypeUrl: "type.bebop.sh/test.Response",
    } as const;
    const router = new BebopRouterBuilder()
      .addInterceptor(async (_methodId, _context, proceed) => {
        events.push("outer:before");
        const result = await proceed();
        events.push("outer:after");
        return result;
      })
      .addInterceptor(async (_methodId, _context, proceed) => {
        events.push("inner:before");
        const result = await proceed();
        events.push("inner:after");
        return result;
      })
      .registerUnary(method, (value) => {
        events.push("handler");
        return value * 2;
      })
      .build();

    const response = await router.unary(method.id, encode(Uint32Codec, 21));

    expect(decode(Uint32Codec, response)).toBe(42);
    expect(events).toEqual([
      "outer:before",
      "inner:before",
      "handler",
      "inner:after",
      "outer:after",
    ]);
  });

  test("duplex handlers may await their first request without deadlocking setup", async () => {
    const method = {
      id: 1101,
      name: "duplex",
      methodType: MethodType.DUPLEX_STREAM,
      request: Uint32Codec,
      response: Uint32Codec,
      requestTypeUrl: "type.bebop.sh/test.Request",
      responseTypeUrl: "type.bebop.sh/test.Response",
    } as const;
    const router = new BebopRouterBuilder()
      .registerDuplexStream(method, async (requests) => {
        const reader = requests.getReader();
        const first = await reader.read();
        reader.releaseLock();
        return (async function* () {
          if (!first.done) yield first.value * 2;
        })();
      })
      .build();

    const stream = await router.duplexStream(method.id);
    await stream.send(encode(Uint32Codec, 21));
    await stream.finish();
    const responses = await collect(stream.responses);

    expect(responses.map((response) => decode(Uint32Codec, response.value))).toEqual([42]);
  });

  test("applies backpressure until handlers consume client-streamed requests", async () => {
    const method = rpcMethod(1104, MethodType.CLIENT_STREAM);
    const consume = Promise.withResolvers<void>();
    const router = new BebopRouterBuilder()
      .registerClientStream(method, async (requests) => {
        await consume.promise;
        let total = 0;
        for await (const value of requests) total += value;
        return total;
      })
      .build();
    const stream = await router.clientStream(method.id);
    for (let index = 0; index < 16; index++) {
      await stream.send(encode(Uint32Codec, index === 0 ? 40 : 0));
    }
    let sent = false;
    const sending = stream.send(encode(Uint32Codec, 2)).then(() => { sent = true; });

    await Promise.resolve();
    expect(sent).toBe(false);
    consume.resolve();
    await sending;
    expect(decode(Uint32Codec, await stream.finish())).toBe(42);
  });
});

describe("Bebop RPC generated service registration", () => {
  test("composes decorated services on one handler without global side effects", async () => {
    const router = new BebopRouterBuilder()
      .registerService(new DecoratedDoubleHandler())
      .build();

    const response = await router.unary(DoubleService.methods.double.id, encode(Uint32Codec, 21));
    const second = await router.unary(TripleService.methods.triple.id, encode(Uint32Codec, 14));

    expect(decode(Uint32Codec, response)).toBe(42);
    expect(decode(Uint32Codec, second)).toBe(42);
  });

  test("supports explicit registration without decorators", async () => {
    const router = DoubleService.register(new BebopRouterBuilder(), {
      double: (request) => request * 3,
    }).build();

    const response = await router.unary(DoubleService.methods.double.id, encode(Uint32Codec, 14));

    expect(decode(Uint32Codec, response)).toBe(42);
  });
});

describe("Bebop RPC typed client foundations", () => {
  test("runs unary and every streaming shape through typed method descriptors", async () => {
    const unary = rpcMethod(1110, MethodType.UNARY);
    const serverStream = rpcMethod(1111, MethodType.SERVER_STREAM);
    const clientStream = rpcMethod(1112, MethodType.CLIENT_STREAM);
    const duplex = rpcMethod(1113, MethodType.DUPLEX_STREAM);
    const builder = new BebopRouterBuilder()
      .registerUnary(unary, (value) => value * 2)
      .registerServerStream(serverStream, (value) => new ReadableStream({
        start(controller) {
          controller.enqueue(value);
          controller.enqueue(value * 2);
          controller.close();
        },
      }))
      .registerClientStream(clientStream, async (requests) => {
        let sum = 0;
        for await (const value of requests) sum += value;
        return sum;
      })
      .registerDuplexStream(duplex, async function* (requests) {
        for await (const value of requests) yield value * 2;
      });
    const channel = new InMemoryChannel(builder.build());

    expect((await unaryCall(channel, unary, 21, new RpcContext())).message).toBe(42);
    expect(await collect(await serverStreamCall(channel, serverStream, 21, new RpcContext())))
      .toEqual([21, 42]);

    const upload = await clientStreamCall(channel, clientStream, [20, 22], new RpcContext());
    expect(upload.message).toBe(42);

    const sync = await duplexStreamCall(channel, duplex, values(20, 21), new RpcContext());
    expect(await collect(sync)).toEqual([40, 42]);

  });

  test("executes typed dependent batches and futures", async () => {
    const method = rpcMethod(1114, MethodType.UNARY);
    const router = new BebopRouterBuilder({ futuresEnabled: true })
      .registerUnary(method, (value) => value * 2)
      .build();
    const channel = new InMemoryChannel(router);

    const batch = createBatch(channel);
    const first = batch.addUnary(method, 21);
    const second = batch.addUnary(method, first);
    const results = await batch.execute();
    expect(results.get(first)).toBe(42);
    expect(results.get(second)).toBe(84);

    const future = await new FutureDispatcher(channel).dispatch(method, 21);
    expect(await future.value()).toBe(42);
  });

  test("reports unsupported client and duplex streaming before starting a call", async () => {
    const channel: BebopChannel = {
      payload: bufferedPayload,
      unary: async (_methodId, request) => ({ message: request, metadata: new Map() }),
      serverStream: async () => new StreamResponse(emptyAsync(), Promise.resolve(new Map())),
    };

    await expect(clientStreamCall(
      channel,
      rpcMethod(1115, MethodType.CLIENT_STREAM),
      [],
      new RpcContext(),
    )).rejects.toMatchObject({ code: StatusCode.UNIMPLEMENTED });
    await expect(duplexStreamCall(
      channel,
      rpcMethod(1116, MethodType.DUPLEX_STREAM),
      [],
      new RpcContext(),
    )).rejects.toMatchObject({ code: StatusCode.UNIMPLEMENTED });
  });

  test("rejects invalid batch composition before sending it", () => {
    const channel = new InMemoryChannel(new BebopRouterBuilder().build());
    const unary = rpcMethod(1117, MethodType.UNARY);
    const firstBatch = createBatch(channel);
    const dependency = firstBatch.addUnary(unary, 1);

    expect(() => createBatch(channel).addUnary(unary, dependency))
      .toThrow("same batch");
    expect(() => firstBatch.addUnary(rpcMethod(1118, MethodType.SERVER_STREAM), 1))
      .toThrow("not unary");
    expect(() => new BatchResults({
      results: [
        { callId: 0, outcome: { kind: "success", value: { payloads: [], metadata: new Map() } } },
        { callId: 0, outcome: { kind: "success", value: { payloads: [], metadata: new Map() } } },
      ],
    })).toThrow("duplicate batch result");
  });

  test("composes transport, batch, and dependency metadata", async () => {
    const producer = rpcMethod(1119, MethodType.UNARY);
    const consumer = rpcMethod(1120, MethodType.UNARY);
    const channel = new InMemoryChannel(new BebopRouterBuilder()
      .registerUnary(producer, (value, context) => {
        context.responseMetadata.set("source", "dependency");
        return value;
      })
      .registerUnary(consumer, (value, context) => (
        context.metadata.get("transport") === "request"
        && context.metadata.get("batch") === "request"
        && context.metadata.get("source") === "dependency"
          ? value * 2
          : 0
      ))
      .build());
    const batch = createBatch(channel, new Map([
      ["batch", "request"],
      ["source", "batch"],
    ]));
    const first = batch.addUnary(producer, 21);
    const second = batch.addUnary(consumer, first);

    const results = await batch.execute(new RpcContext({
      metadata: new Map([["transport", "request"]]),
    }));

    expect(results.get(second)).toBe(42);
  });
});

describe("Bebop RPC future storage", () => {
  test("rejects invalid retention and subscriber limits", () => {
    expect(() => new InMemoryFutureStorage({ maxPending: -1 })).toThrow("maxPending");
    expect(() => new InMemoryFutureStorage({ maxCompleted: 1.5 })).toThrow("maxCompleted");
    expect(() => new InMemoryFutureStorage({ subscriberBufferCapacity: 0 }))
      .toThrow("subscriberBufferCapacity");
  });

  test("fails slow subscribers instead of buffering without bound", async () => {
    const storage = new InMemoryFutureStorage({ subscriberBufferCapacity: 1 });
    const { stream } = await storage.subscribe(undefined, "owner");
    const execute = async (id: string) => ({
      id,
      outcome: {
        kind: "success" as const,
        value: { payload: new Uint8Array(), metadata: new Map<string, string>() },
      },
    });

    await storage.register({ context: new RpcContext(), owner: "owner", execute });
    await storage.register({ context: new RpcContext(), owner: "owner", execute });
    await new Promise((resolve) => setTimeout(resolve, 0));

    await expect(stream.getReader().read()).rejects.toMatchObject({
      code: StatusCode.RESOURCE_EXHAUSTED,
    });
  });
});

function byteStream(chunks: readonly Uint8Array[]): ReadableStream<Uint8Array> {
  return new ReadableStream({
    start(controller) {
      for (const chunk of chunks) controller.enqueue(chunk);
      controller.close();
    },
  });
}

function concatenate(chunks: readonly Uint8Array[]): Uint8Array {
  const result = new Uint8Array(chunks.reduce((length, chunk) => length + chunk.length, 0));
  let offset = 0;
  for (const chunk of chunks) {
    result.set(chunk, offset);
    offset += chunk.length;
  }
  return result;
}

async function collect<T>(source: AsyncIterable<T>): Promise<T[]> {
  const values: T[] = [];
  for await (const value of source) values.push(value);
  return values;
}

async function* values(...items: readonly number[]): AsyncGenerator<number> {
  for (const item of items) yield item;
}

async function* emptyAsync<T>(): AsyncGenerator<T> {}

function frameValue(frame: Frame): unknown {
  return {
    header: frame.header,
    payload: [...frame.payload],
    cursor: frame.cursor,
  };
}

function rpcMethod(id: number, methodType: MethodType) {
  return {
    id,
    name: `Method${id}`,
    methodType,
    request: Uint32Codec,
    response: Uint32Codec,
    requestTypeUrl: "type.bebop.sh/test.Number",
    responseTypeUrl: "type.bebop.sh/test.Number",
  } as const;
}

class InMemoryChannel implements BebopChannel {
  readonly payload = bufferedPayload;

  constructor(private readonly router: BebopRouter) {}

  async unary(methodId: number, request: Uint8Array, context: RpcContext): Promise<RpcResponse<Uint8Array>> {
    this.attachPeer(context);
    return {
      message: await this.router.unary(methodId, request, context),
      metadata: context.responseMetadata,
    };
  }

  async serverStream(
    methodId: number,
    request: Uint8Array,
    context: RpcContext,
  ): Promise<StreamResponse<Uint8Array>> {
    this.attachPeer(context);
    const source = await this.router.serverStream(methodId, request, context);
    return new StreamResponse(mapElements(source, context), Promise.resolve(context.responseMetadata));
  }

  async clientStream(methodId: number, context: RpcContext): Promise<{
    readonly send: (request: Uint8Array) => Promise<void>;
    readonly finish: () => Promise<RpcResponse<Uint8Array>>;
  }> {
    this.attachPeer(context);
    const stream = await this.router.clientStream(methodId, context);
    return {
      send: stream.send,
      finish: async () => ({
        message: await stream.finish(),
        metadata: context.responseMetadata,
      }),
    };
  }

  async duplexStream(methodId: number, context: RpcContext): Promise<{
    readonly send: (request: Uint8Array) => Promise<void>;
    readonly finish: () => Promise<void>;
    readonly responses: StreamResponse<Uint8Array>;
  }> {
    this.attachPeer(context);
    const stream = await this.router.duplexStream(methodId, context);
    return {
      send: stream.send,
      finish: stream.finish,
      responses: new StreamResponse(
        mapElements(stream.responses, context),
        Promise.resolve(context.responseMetadata),
      ),
    };
  }

  private attachPeer(context: RpcContext): void {
    context.setAttachment(peerInfoKey, { identity: "test-user" });
  }
}

async function* mapElements(
  source: AsyncIterable<{ readonly value: Uint8Array; readonly cursor?: bigint }>,
  context: RpcContext,
): AsyncGenerator<Uint8Array> {
  for await (const element of source) {
    if (element.cursor !== undefined) context.enqueueCursor(element.cursor);
    yield element.value;
  }
}


describe("shared RPC conformance", () => {
  for (const fixture of conformance.frames) {
    test(fixture.name, async () => {
      const bytes = new Uint8Array(Buffer.from(fixture.hex, "hex"));
      if (!fixture.valid) {
        expect(() => Frame.decode(bytes)).toThrow();
        await expect(collect(readFrames((async function* () {
          yield bytes;
        })()))).rejects.toThrow();
        return;
      }
      const decoded = Frame.decode(bytes);
      expect(decoded.header.flags).toBe(fixture.flags);
      if (decoded.isCall) {
        expect(decodeFrameCall(decoded)).toBeDefined();
      }
      const frames = await collect(readFrames((async function* () {
        for (const byte of bytes) {
          yield Uint8Array.of(byte);
        }
      })()));
      expect(frames).toHaveLength(1);
      expect(frames[0]?.header.flags).toBe(fixture.flags);
    });
  }

  for (const fixture of conformance.batches) {
    test(`batch: ${fixture.name}`, async () => {
      let invoked = 0;
      const method = {
        id: 1024, name: "Echo", methodType: MethodType.UNARY,
        request: Uint32Codec, response: Uint32Codec,
        requestTypeUrl: "test", responseTypeUrl: "test",
      } as const;
      const router = new BebopRouterBuilder().registerUnary(method, (value) => {
        invoked++;
        return value;
      }).build();
      const request = encode(BatchRequest, {
        calls: fixture.calls.map((call) => ({
          callId: call.id, inputFrom: call.inputFrom,
          methodId: method.id, payload: encode(Uint32Codec, 42),
        })),
        metadata: new Map(),
      });
      if (!fixture.valid) {
        await expect(router.unary(1, request)).rejects.toMatchObject({ code: StatusCode.INVALID_ARGUMENT });
        expect(invoked).toBe(0);
        return;
      }
      const response = decode(BatchResponse, await router.unary(1, request));
      expect(response.results.map((result) => result.callId)).toEqual(fixture.calls.map((call) => call.id));
      expect(response.results.every((result) => result.outcome.kind === "success")).toBe(true);
      expect(invoked).toBe(fixture.calls.length);
    });
  }

  test("child contexts retain the earlier deadline and both cancellation sources", () => {
    using parent = new RpcContext({ deadline: Temporal.Now.instant().add({ seconds: 30 }) });
    const additional = new AbortController();
    using child = parent.fork({
      deadline: Temporal.Now.instant().add({ seconds: 60 }),
      signal: additional.signal,
    });
    expect(child.deadline).toBe(parent.deadline);
    child.cancel();
    expect(parent.signal.aborted).toBe(false);
    using sibling = parent.fork({ signal: additional.signal });
    parent.cancel();
    expect(sibling.signal.aborted).toBe(true);
  });
});


describe("future ownership conformance", () => {
  const execute = async (id: BebopUUID) => ({
    id,
    outcome: { kind: "success", value: { payload: new Uint8Array(), metadata: new Map<string, string>() } } as const,
  });

  test("idempotency keys are scoped to caller identity", async () => {
    const storage = new InMemoryFutureStorage();
    const idempotencyKey = crypto.randomUUID();
    const first = await storage.register({ context: new RpcContext(), owner: "alice", idempotencyKey, execute });
    const other = await storage.register({ context: new RpcContext(), owner: "bob", idempotencyKey, execute });
    const repeated = await storage.register({ context: new RpcContext(), owner: "alice", idempotencyKey, execute });
    expect(first).not.toBe(other);
    expect(first).toBe(repeated);
  });

  test("cancel rejects other owners and succeeds for completed owned calls", async () => {
    const storage = new InMemoryFutureStorage();
    const id = await storage.register({ context: new RpcContext(), owner: "alice", execute });
    await expect(storage.cancel(id, "bob")).rejects.toMatchObject({ code: StatusCode.PERMISSION_DENIED });
    const subscription = await storage.subscribe([id], "alice");
    if (subscription.immediate.length === 0) {
      const reader = subscription.stream.getReader();
      await reader.read();
      reader.releaseLock();
    }
    expect(await storage.cancel(id, "alice")).toBe(true);
    expect(await storage.cancel(crypto.randomUUID(), "alice")).toBe(false);
  });

  test("the cancel RPC reports unknown handles", async () => {
    const router = new BebopRouterBuilder({ futuresEnabled: true }).build();
    using context = new RpcContext();
    context.setAttachment(peerInfoKey, { identity: "alice" });
    await expect(router.unary(4, encode(FutureCancelRequest, { id: crypto.randomUUID() }), context))
      .rejects.toMatchObject({ code: StatusCode.NOT_FOUND });
  });
});


describe("RPC deadline execution", () => {
  test("keeps the operation alive until it completes", async () => {
    const result = await withDeadline(Temporal.Now.instant().add({ seconds: 30 }), async (signal) => {
      await new Promise<void>((resolve) => setTimeout(resolve, 1));
      expect(signal.aborted).toBe(false);
      return 42;
    });
    expect(result).toBe(42);
  });

  test("expired deadlines do not invoke application code", async () => {
    let invoked = false;
    await expect(withDeadline(Temporal.Now.instant().subtract({ seconds: 1 }), async () => {
      invoked = true;
    })).rejects.toMatchObject({ code: StatusCode.DEADLINE_EXCEEDED });
    expect(invoked).toBe(false);
  });

  test("synchronous application errors preserve their cause", async () => {
    const failure = new Error("handler failed");
    await expect(withDeadline(Temporal.Now.instant().add({ seconds: 30 }), () => {
      throw failure;
    })).rejects.toBe(failure);
  });
});
