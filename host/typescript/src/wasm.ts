/**
 * 零 Node 原生依赖的 WebAssembly Host Worker 协议常量与通用宿主泵生成工具。
 * 与 C++ `FWasmSabHub` (`host/src/connect-manager/shared-memory/wasm-shared-memory-server.h`)
 * 及客户端 `WasmSabHub` 共享完全一致的 64 字节头 + 多槽二进制布局，并支持 Worker 内宿主元数据回传主线程。
 */
export const WASM_HOST_SAB_PROTOCOL = {
    MAGIC: 0x52504c57,
    VERSION: 1,
    HEADER_BYTES: 64,
    HEADER_I32_COUNT: 16,
    HDR_MAGIC: 0,
    HDR_VERSION: 1,
    HDR_MAX_CLIENTS: 2,
    HDR_CHUNK_CAPACITY: 3,
    HDR_WAKE_SEQ: 4,
    HDR_WAKE_WAITING: 5,
    HDR_HOST_CLOSED: 6,
    HDR_REPLY_WAKE_SEQ: 7,
    HDR_LAST_CLIENT_ID: 8,
    HDR_VIRTUAL_PORT: 9,
    SLOT_CTRL_BYTES: 32,
    SLOT_CTRL_I32_COUNT: 8,
    SLOT_STATE: 0,
    SLOT_CLIENT_ID: 1,
    SLOT_REQ_SEQ: 2,
    SLOT_REQ_LEN: 3,
    SLOT_REP_SEQ: 4,
    SLOT_REP_LEN: 5,
    SLOT_REP_NOTIFY_SEQ: 6,
    SLOT_REP_WAITING: 7,
    SLOT_STATE_FREE: 0,
    SLOT_STATE_OPENING: 1,
    SLOT_STATE_OPEN: 2,
    SLOT_STATE_CLOSING: 3,
    MAX_MESSAGE_BYTES: 64 * 1024 * 1024,
} as const;

export interface IWasmHostWorkerBootstrapOptions {
    /** 是否运行在 Node.js worker_threads 环境（false 为浏览器 Web Worker） */
    isNodeEnv: boolean;
    /** 是否启用 SharedArrayBuffer 直通（false 为 postMessage 槽位搬运回退） */
    isSab: boolean;
    /** Emscripten 模块导出的初始化 C 函数名 */
    initExport?: string;
    /** Emscripten 模块导出的轮询排空 C 函数名 */
    pollExport?: string;
    /** Emscripten 模块导出的关闭 C 函数名 */
    shutdownExport?: string;
    /** Emscripten 模块工厂默认导出备选名 */
    moduleFactoryName?: string;
}

// Worker 模板使用点运算符访问导出。只接受单个导出名，生成脚本前就报告配置错误。
function exportName(option: string, value: string): string {
    if (typeof value !== "string" || !/^[A-Za-z_$][A-Za-z0-9_$]*$/.test(value)) {
        throw new TypeError(`${option} must be a JavaScript identifier`);
    }
    return value;
}

/** 生成支持共享内存和 postMessage 回退的 Emscripten Host Worker 启动脚本。 */
export function buildWasmHostWorkerScript(options: IWasmHostWorkerBootstrapOptions): string {
    const P = WASM_HOST_SAB_PROTOCOL;
    const initFn = exportName("initExport", options.initExport ?? "_runtime_wasm_init");
    const pollFn = exportName("pollExport", options.pollExport ?? "_runtime_wasm_poll");
    const shutdownFn = exportName("shutdownExport", options.shutdownExport ?? "_runtime_wasm_shutdown");
    const factoryFallback = options.moduleFactoryName === undefined
        ? "" : ` || ns.${exportName("moduleFactoryName", options.moduleFactoryName)}`;

    const channelPrelude = options.isNodeEnv
        ? `(async () => {
const wt = typeof require === "function" ? require("node:worker_threads") : await import("node:worker_threads");
const parentPort = wt.parentPort;
const postOut = (msg, transfer) => parentPort.postMessage(msg, transfer);
const onIn = (fn) => parentPort.on("message", fn);
let cfg = wt.workerData;
`
        : `
const postOut = (msg, transfer) => self.postMessage(msg, transfer);
const onIn = (fn) => self.addEventListener("message", (ev) => fn(ev.data));
let cfg = null;
`;

    return `${channelPrelude}
let mod = null;
let shuttingDown = false;
let sabI32 = null;
let sabTimer = null;
let fallbackMaxClients = 0;
let fallbackChunkCapacity = 0;
let fallbackStride = 0;
let fallbackStrideI32 = 0;
let fallbackU8 = null;
let fallbackI32 = null;
const fallbackActiveSlots = new Set();
const fallbackReqQueues = new Map();
let draining = false;

globalThis.__rapidlinkOnHostMeta = (hostType, metadata) => {
    const copy = metadata instanceof Uint8Array ? new Uint8Array(metadata) : new Uint8Array(0);
    postOut({
        type: "host-meta",
        hostType: String(hostType ?? ""),
        metadata: copy,
    }, copy.byteLength > 0 ? [copy.buffer] : []);
};

function handleVfsMessage(msg) {
    if (!mod || !mod.FS) {
        postOut({ type: "vfs-reply", reqId: msg.reqId, ok: false, error: "FS unavailable" });
        return;
    }
    try {
        if (msg.type === "vfs-write") {
            const dirIdx = msg.path.lastIndexOf("/");
            if (dirIdx > 0) {
                mod.FS.mkdirTree(msg.path.slice(0, dirIdx));
            }
            const bytes = msg.data instanceof Uint8Array ? msg.data : new TextEncoder().encode(String(msg.data ?? ""));
            mod.FS.writeFile(msg.path, bytes);
            postOut({ type: "vfs-reply", reqId: msg.reqId, ok: true });
        } else if (msg.type === "vfs-read") {
            const bytes = mod.FS.readFile(msg.path, { encoding: "binary" });
            const copy = new Uint8Array(bytes);
            postOut({ type: "vfs-reply", reqId: msg.reqId, ok: true, data: copy }, [copy.buffer]);
        } else if (msg.type === "vfs-delete") {
            try { mod.FS.unlink(msg.path); } catch (_) {}
            postOut({ type: "vfs-reply", reqId: msg.reqId, ok: true });
        }
    } catch (err) {
        postOut({ type: "vfs-reply", reqId: msg.reqId, ok: false, error: String(err && err.message ? err.message : err) });
    }
}

function drainFallbackSlots() {
    if (draining || !fallbackI32) {
        return;
    }
    draining = true;
    try {
        for (let slotIdx = 0; slotIdx < fallbackMaxClients; slotIdx++) {
            const base = ${P.HEADER_I32_COUNT} + slotIdx * fallbackStrideI32;
            const st = fallbackI32[base + ${P.SLOT_STATE}] | 0;
            const repSeq = fallbackI32[base + ${P.SLOT_REP_SEQ}] | 0;
            if (repSeq === 1) {
                const len = fallbackI32[base + ${P.SLOT_REP_LEN}] >>> 0;
                fallbackI32[base + ${P.SLOT_REP_LEN}] = 0;
                fallbackI32[base + ${P.SLOT_REP_SEQ}] = 0;
                if (len > 0 && len <= fallbackChunkCapacity) {
                    const repOff = ${P.HEADER_BYTES} + slotIdx * fallbackStride + ${P.SLOT_CTRL_BYTES} + fallbackChunkCapacity;
                    const chunk = new Uint8Array(len);
                    chunk.set(fallbackU8.subarray(repOff, repOff + len));
                    postOut({ type: "chan-data", slotIdx, chunk }, [chunk.buffer]);
                }
            }
            if (st === ${P.SLOT_STATE_FREE} && fallbackActiveSlots.has(slotIdx)) {
                fallbackActiveSlots.delete(slotIdx);
                fallbackReqQueues.delete(slotIdx);
                postOut({ type: "chan-closed", slotIdx });
            }
        }
    } finally {
        draining = false;
    }
}

function flushFallbackInbound() {
    if (!fallbackI32) {
        return;
    }
    for (const [slotIdx, queue] of fallbackReqQueues) {
        const base = ${P.HEADER_I32_COUNT} + slotIdx * fallbackStrideI32;
        while (
            queue.length > 0
            && (fallbackI32[base + ${P.SLOT_STATE}] | 0) === ${P.SLOT_STATE_OPEN}
            && (fallbackI32[base + ${P.SLOT_REQ_SEQ}] | 0) === 0
        ) {
            const chunk = queue.shift();
            const reqOff = ${P.HEADER_BYTES} + slotIdx * fallbackStride + ${P.SLOT_CTRL_BYTES};
            fallbackU8.set(chunk, reqOff);
            fallbackI32[base + ${P.SLOT_REQ_LEN}] = chunk.byteLength | 0;
            fallbackI32[base + ${P.SLOT_REQ_SEQ}] = 1;
            if (mod) {
                while (mod.${pollFn}()) {
                    drainFallbackSlots();
                }
            }
        }
    }
    drainFallbackSlots();
}

function pollAllFallback() {
    if (!mod || shuttingDown) {
        return;
    }
    flushFallbackInbound();
    while (mod.${pollFn}()) {
        drainFallbackSlots();
        flushFallbackInbound();
    }
    drainFallbackSlots();
}

const waitAsync = typeof Atomics === "object" && typeof Atomics.waitAsync === "function"
    ? Atomics.waitAsync.bind(Atomics)
    : null;

function sabPump() {
    if (shuttingDown || !mod || !sabI32) {
        return;
    }
    Atomics.store(sabI32, ${P.HDR_WAKE_WAITING}, 0);
    while (mod.${pollFn}()) {}
    if (shuttingDown || Atomics.load(sabI32, ${P.HDR_HOST_CLOSED}) !== 0) {
        return;
    }

    if (waitAsync) {
        Atomics.store(sabI32, ${P.HDR_WAKE_WAITING}, 1);
        const seen = Atomics.load(sabI32, ${P.HDR_WAKE_SEQ});
        if (mod.${pollFn}()) {
            Atomics.store(sabI32, ${P.HDR_WAKE_WAITING}, 0);
            queueMicrotask(sabPump);
            return;
        }
        if (shuttingDown || Atomics.load(sabI32, ${P.HDR_HOST_CLOSED}) !== 0) {
            Atomics.store(sabI32, ${P.HDR_WAKE_WAITING}, 0);
            return;
        }
        const res = waitAsync(sabI32, ${P.HDR_WAKE_SEQ}, seen);
        if (!res.async) {
            Atomics.store(sabI32, ${P.HDR_WAKE_WAITING}, 0);
            queueMicrotask(sabPump);
        } else {
            res.value.then(sabPump, () => {
                if (sabI32) {
                    Atomics.store(sabI32, ${P.HDR_WAKE_WAITING}, 0);
                }
            });
        }
        return;
    }
    sabTimer = setTimeout(sabPump, 4);
}

async function boot(initCfg) {
    cfg = initCfg;
    try {
        if (${options.isSab ? "true" : "false"}) {
            sabI32 = new Int32Array(cfg.sab);
            globalThis.__rapidlinkWasmSab = cfg.sab;
        } else {
            fallbackMaxClients = cfg.maxClients;
            fallbackChunkCapacity = cfg.chunkCapacity;
            fallbackStride = ${P.SLOT_CTRL_BYTES} + 2 * fallbackChunkCapacity;
            fallbackStrideI32 = fallbackStride >> 2;
            const buf = new ArrayBuffer(${P.HEADER_BYTES} + fallbackMaxClients * fallbackStride);
            fallbackI32 = new Int32Array(buf);
            fallbackU8 = new Uint8Array(buf);
            fallbackI32[${P.HDR_MAGIC}] = ${P.MAGIC};
            fallbackI32[${P.HDR_VERSION}] = ${P.VERSION};
            fallbackI32[${P.HDR_MAX_CLIENTS}] = fallbackMaxClients;
            fallbackI32[${P.HDR_CHUNK_CAPACITY}] = fallbackChunkCapacity;
            fallbackI32[${P.HDR_VIRTUAL_PORT}] = cfg.virtualPort | 0;
            globalThis.__rapidlinkWasmSab = buf;
            globalThis.__rapidlinkWasmOnNotify = () => drainFallbackSlots();
        }

        const ns = await import(cfg.wasmJsUrl);
        const createModule = ns.default${factoryFallback};
        mod = await createModule({
            locateFile: (file) => (file.endsWith(".wasm") && cfg.wasmLocatePath) ? cfg.wasmLocatePath : file,
        });
        const ok = mod.${initFn}();
        if (ok !== 1) {
            postOut({ type: "boot-error", error: "${initFn} returned 0" });
            return;
        }
        postOut({ type: "ready" });
        if (${options.isSab ? "true" : "false"}) {
            sabPump();
        }
    } catch (err) {
        postOut({ type: "boot-error", error: String(err && err.stack ? err.stack : err) });
    }
}

onIn((msg) => {
    if (!msg || typeof msg !== "object") {
        return;
    }
    if (msg.type === "init" && !${options.isNodeEnv ? "true" : "false"}) {
        void boot(msg);
        return;
    }
    if (msg.type === "shutdown") {
        shuttingDown = true;
        if (sabTimer !== null) { clearTimeout(sabTimer); sabTimer = null; }
        if (sabI32) {
            Atomics.store(sabI32, ${P.HDR_WAKE_WAITING}, 0);
        }
        if (mod) { try { mod.${shutdownFn}(); } catch (_) {} }
        postOut({ type: "shutdown-ack" });
        return;
    }
    if (msg.type === "vfs-write" || msg.type === "vfs-read" || msg.type === "vfs-delete") {
        handleVfsMessage(msg);
        return;
    }
    if (!${options.isSab ? "true" : "false"}) {
        if (msg.type === "chan-open") {
            const slotIdx = msg.slotIdx | 0;
            const base = ${P.HEADER_I32_COUNT} + slotIdx * fallbackStrideI32;
            fallbackI32[base + ${P.SLOT_REQ_SEQ}] = 0;
            fallbackI32[base + ${P.SLOT_REQ_LEN}] = 0;
            fallbackI32[base + ${P.SLOT_REP_SEQ}] = 0;
            fallbackI32[base + ${P.SLOT_REP_LEN}] = 0;
            fallbackI32[base + ${P.SLOT_REP_NOTIFY_SEQ}] = 0;
            fallbackI32[base + ${P.SLOT_CLIENT_ID}] = msg.clientId | 0;
            fallbackI32[base + ${P.SLOT_STATE}] = ${P.SLOT_STATE_OPENING};
            fallbackActiveSlots.add(slotIdx);
            pollAllFallback();
        } else if (msg.type === "chan-send") {
            const slotIdx = msg.slotIdx | 0;
            const chunk = msg.chunk instanceof Uint8Array ? msg.chunk : new Uint8Array(msg.chunk);
            let q = fallbackReqQueues.get(slotIdx);
            if (!q) { q = []; fallbackReqQueues.set(slotIdx, q); }
            q.push(chunk);
            pollAllFallback();
        } else if (msg.type === "chan-close") {
            const slotIdx = msg.slotIdx | 0;
            const base = ${P.HEADER_I32_COUNT} + slotIdx * fallbackStrideI32;
            fallbackActiveSlots.delete(slotIdx);
            fallbackReqQueues.delete(slotIdx);
            if ((fallbackI32[base + ${P.SLOT_STATE}] | 0) !== ${P.SLOT_STATE_FREE}) {
                fallbackI32[base + ${P.SLOT_STATE}] = ${P.SLOT_STATE_CLOSING};
            }
            pollAllFallback();
        }
    }
});

if (${options.isNodeEnv ? "true" : "false"}) {
    void boot(cfg);
}
${options.isNodeEnv ? "})();" : ""}
`;
}
