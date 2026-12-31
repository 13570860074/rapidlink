import assert from "node:assert/strict";
import { createRequire } from "node:module";

const createHost = createRequire(import.meta.url)(process.argv[2]);
const BufferType = process.argv[3] === "shared" ? SharedArrayBuffer : ArrayBuffer;
const chunkCapacity = 256;
const sab = new BufferType(64 + 32 + 2 * chunkCapacity);
const words = new Int32Array(sab);
words.set([0x52504c57, 1, 1, chunkCapacity]);
words[9] = 100001;
// 模拟客户端在首次轮询前撤销连接。Host 必须回收槽位并清除客户端 ID。
words.set([3, 42], 16);
globalThis.__rapidlinkWasmSab = sab;
let notifications = 0;
globalThis.__rapidlinkWasmOnNotify = () => { ++notifications; };
let metadata;
globalThis.__rapidlinkOnHostMeta = (type, bytes) => { metadata = { type, bytes }; };

await createHost();
assert.deepEqual(metadata, { type: "wasm-test", bytes: Uint8Array.of(0, 255) });
assert.equal(words[16], 0);
assert.equal(words[17], 0);
assert.ok(words[7] > 0);
if (BufferType === ArrayBuffer) assert.ok(notifications > 0);
