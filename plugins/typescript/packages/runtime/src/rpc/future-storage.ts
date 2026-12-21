import type { BebopInput } from "../codec.js";
import type { FutureOutcome, FutureResult } from "../rpc.bb.js";
import type { BebopUUID } from "../uuid.js";
import type { RpcContext } from "./context.js";
import { BebopRpcError } from "./error.js";
import { StatusCode } from "../rpc.bb.js";
import { FifoQueue } from "./queue.js";

export type FutureRegistration = {
  readonly context: RpcContext;
  readonly idempotencyKey?: BebopUUID;
  readonly owner: string;
  readonly discardResult?: boolean;
  readonly execute: (id: BebopUUID) => Promise<BebopInput<FutureResult>>;
};

export interface FutureStorage {
  /** Takes ownership of `registration.context` when registration succeeds. */
  register(registration: FutureRegistration): Promise<BebopUUID>;
  /** Returns false for an unknown ID; rejects cancellation by another owner. */
  cancel(id: BebopUUID, owner: string): Promise<boolean>;
  subscribe(ids: readonly BebopUUID[] | undefined, owner: string): Promise<{
    readonly immediate: readonly BebopInput<FutureResult>[];
    readonly stream: ReadableStream<BebopInput<FutureResult>>;
  }>;
  contains(id: BebopUUID): Promise<boolean>;
}

type FutureEntry = {
  readonly owner: string;
  readonly context: RpcContext;
  readonly idempotencyKey?: BebopUUID;
  state: { readonly kind: "pending" } | { readonly kind: "completed"; readonly result: BebopInput<FutureResult> };
};

type Subscriber = {
  readonly owner: string;
  readonly ids: Set<BebopUUID> | undefined;
  readonly controller: ReadableStreamDefaultController<BebopInput<FutureResult>>;
};

export type InMemoryFutureStorageOptions = {
  readonly maxPending?: number;
  readonly maxCompleted?: number;
  readonly subscriberBufferCapacity?: number;
};

export class InMemoryFutureStorage implements FutureStorage {
  private readonly entries = new Map<BebopUUID, FutureEntry>();
  private readonly idempotency = new Map<string, Map<BebopUUID, BebopUUID>>();
  private readonly subscribers = new Set<Subscriber>();
  private readonly completedOrder = new FifoQueue<BebopUUID>();
  private readonly maxPending: number;
  private readonly maxCompleted: number;
  private readonly subscriberBufferCapacity: number;
  private pendingCount = 0;

  constructor(options: InMemoryFutureStorageOptions = {}) {
    this.maxPending = validLimit(options.maxPending, 10_000, "maxPending");
    this.maxCompleted = validLimit(options.maxCompleted, 10_000, "maxCompleted");
    this.subscriberBufferCapacity = options.subscriberBufferCapacity ?? 256;
    if (!Number.isSafeInteger(this.subscriberBufferCapacity) || this.subscriberBufferCapacity < 1) {
      throw new RangeError(
        `subscriberBufferCapacity must be a positive safe integer: ${this.subscriberBufferCapacity}`,
      );
    }
  }

  async register(registration: FutureRegistration): Promise<BebopUUID> {
    if (registration.idempotencyKey !== undefined) {
      const existingId = this.idempotency.get(registration.owner)?.get(registration.idempotencyKey);
      if (existingId !== undefined) {
        registration.context[Symbol.dispose]();
        return existingId;
      }
    }
    if (this.pendingCount >= this.maxPending) {
      throw new BebopRpcError(StatusCode.RESOURCE_EXHAUSTED, "too many pending futures");
    }

    const id = crypto.randomUUID();
    const entry: FutureEntry = {
      owner: registration.owner,
      context: registration.context,
      state: { kind: "pending" },
      ...(registration.idempotencyKey === undefined
        ? {}
        : { idempotencyKey: registration.idempotencyKey }),
    };
    this.entries.set(id, entry);
    if (registration.idempotencyKey !== undefined) {
      let ownerKeys = this.idempotency.get(registration.owner);
      if (ownerKeys === undefined) {
        ownerKeys = new Map();
        this.idempotency.set(registration.owner, ownerKeys);
      }
      ownerKeys.set(registration.idempotencyKey, id);
    }
    this.pendingCount++;

    void Promise.resolve().then(() => registration.execute(id)).then(
      (result) => this.complete(id, result, registration.discardResult === true),
      (error) => this.complete(id, {
        id,
        outcome: errorOutcome(error),
      }, registration.discardResult === true),
    );
    return id;
  }

  async cancel(id: BebopUUID, owner: string): Promise<boolean> {
    const entry = this.entries.get(id);
    if (entry === undefined) return false;
    if (entry.owner !== owner) {
      throw new BebopRpcError(StatusCode.PERMISSION_DENIED);
    }
    if (entry.state.kind === "completed") return true;
    this.entries.delete(id);
    this.pendingCount--;
    this.releaseIdempotency(entry);
    entry.context.cancel();
    return true;
  }

  async subscribe(ids: readonly BebopUUID[] | undefined, owner: string): Promise<{
    readonly immediate: readonly BebopInput<FutureResult>[];
    readonly stream: ReadableStream<BebopInput<FutureResult>>;
  }> {
    const remainingIds = ids === undefined || ids.length === 0 ? undefined : new Set(ids);
    const immediate: BebopInput<FutureResult>[] = [];
    for (const [id, entry] of this.entries) {
      if (
        entry.owner === owner
        && entry.state.kind === "completed"
        && (remainingIds === undefined || remainingIds.has(id))
      ) {
        immediate.push(entry.state.result);
        remainingIds?.delete(id);
      }
    }
    if (remainingIds?.size === 0) {
      return {
        immediate,
        stream: new ReadableStream({ start: (controller) => controller.close() }),
      };
    }
    let subscriber: Subscriber | undefined;
    const stream = new ReadableStream<BebopInput<FutureResult>>({
      start: (controller) => {
        subscriber = { owner, ids: remainingIds, controller };
        this.subscribers.add(subscriber);
      },
      cancel: () => {
        if (subscriber !== undefined) this.subscribers.delete(subscriber);
      },
    }, { highWaterMark: this.subscriberBufferCapacity });
    return { immediate, stream };
  }

  async contains(id: BebopUUID): Promise<boolean> {
    return this.entries.has(id);
  }

  private releaseIdempotency(entry: FutureEntry): void {
    if (entry.idempotencyKey === undefined) return;
    const ownerKeys = this.idempotency.get(entry.owner);
    ownerKeys?.delete(entry.idempotencyKey);
    if (ownerKeys?.size === 0) {
      this.idempotency.delete(entry.owner);
    }
  }

  private complete(id: BebopUUID, result: BebopInput<FutureResult>, discard: boolean): void {
    const entry = this.entries.get(id);
    if (entry === undefined || entry.state.kind !== "pending") return;
    entry.context[Symbol.dispose]();
    this.pendingCount--;
    for (const subscriber of this.subscribers) {
      if (subscriber.owner !== entry.owner || (subscriber.ids !== undefined && !subscriber.ids.has(id))) {
        continue;
      }
      if ((subscriber.controller.desiredSize ?? 0) <= 0) {
        this.subscribers.delete(subscriber);
        subscriber.controller.error(new BebopRpcError(
          StatusCode.RESOURCE_EXHAUSTED,
          "future subscriber could not keep up",
        ));
        continue;
      }
      subscriber.controller.enqueue(result);
      subscriber.ids?.delete(id);
      if (subscriber.ids?.size === 0) {
        this.subscribers.delete(subscriber);
        subscriber.controller.close();
      }
    }
    if (discard) {
      this.entries.delete(id);
      this.releaseIdempotency(entry);
      return;
    }
    entry.state = { kind: "completed", result };
    this.completedOrder.push(id);
    while (this.completedOrder.length > this.maxCompleted) {
      const evicted = this.completedOrder.shift();
      if (evicted === undefined) break;
      const removed = this.entries.get(evicted);
      this.entries.delete(evicted);
      if (removed !== undefined) this.releaseIdempotency(removed);
    }
  }
}

function errorOutcome(error: unknown): BebopInput<FutureOutcome> {
  return { kind: "error", value: BebopRpcError.from(error).toWire() };
}

function validLimit(value: number | undefined, fallback: number, name: string): number {
  const limit = value ?? fallback;
  if (limit !== Number.POSITIVE_INFINITY && (!Number.isSafeInteger(limit) || limit < 0)) {
    throw new RangeError(`${name} must be a non-negative safe integer or Infinity: ${limit}`);
  }
  return limit;
}
