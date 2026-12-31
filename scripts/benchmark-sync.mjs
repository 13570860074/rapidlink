/** 用两个独立的 Node 进程复测 Envelope v1 同步回显，计时不含建连、预热和完整性校验。 */
import assert from "node:assert/strict";
import { fork } from "node:child_process";
import { once } from "node:events";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

async function host() {
    const { runtimeHost } = await import("../host/typescript/dist/index.js");
    runtimeHost.onTask((clientId, message) => {
        runtimeHost.reply({ clientId, taskId: message.id, payload: message.payload });
    });
    assert.ok(runtimeHost.init({ hostType: "rapidlink-benchmark" }));
    process.on("disconnect", () => runtimeHost.destroy());
    process.send(runtimeHost.hostInfo().hostPort);
}

async function benchmark() {
    const { RuntimeAdapter, RuntimeClient } = await import("../client/typescript/dist/index.js");
    const dir = mkdtempSync(join(tmpdir(), "rapidlink-bench-"));
    process.env.RAPIDLINK_RUNTIME_DIR = dir;
    const child = fork(import.meta.filename, ["--host"]);
    const timeout = setTimeout(() => child.kill(), 60000).unref();
    const client = new RuntimeClient();
    const adapter = new RuntimeAdapter();
    try {
        const [port] = await Promise.race([
            once(child, "message"),
            once(child, "exit").then(() => { throw Error("Host stopped before startup"); }),
        ]);
        await client.init();
        assert.ok(await client.registerAdapterAsync(port, adapter));
        assert.ok(adapter.isFastChannel(), "Expected the shared memory channel");
        console.log(`${process.platform} ${process.arch} ${process.version}`);
        console.log("payload_bytes,calls_per_round,round_1_us,round_2_us,round_3_us,median_us");
        // 分别测量 64 B、恰好占满一个槽、多一个字节和 4 MiB 四种载荷。
        const maxSinglePayload = 1024 * 1024 - 48;
        const cases = [[64, 100000], [maxSinglePayload, 200], [maxSinglePayload + 1, 200], [4 * 1024 * 1024, 50]];
        for (const [size, calls] of cases) {
            const request = { flag: 1, payload: new Uint8Array(size).fill(0x5a) };
            const target = new Uint8Array(size);
            const sample = (count) => {
                target.fill(0);
                const start = performance.now();
                for (let i = 0; i < count; ++i) {
                    const result = adapter.taskSync(request, target);
                    if (result?.payload.byteLength !== size) throw Error("Invalid echo");
                }
                const elapsed = performance.now() - start;
                assert.deepEqual(target, request.payload);
                return elapsed * 1000 / count;
            };
            sample(Math.ceil(calls / 10));
            const rounds = Array.from({ length: 3 }, () => sample(calls));
            const median = [...rounds].sort((a, b) => a - b)[1];
            console.log([size, calls, ...rounds.map(x => x.toFixed(3)), median.toFixed(3)].join(","));
        }
    } finally {
        client.destroy();
        if (child.connected) child.disconnect();
        if (child.exitCode === null && child.signalCode === null) await once(child, "exit");
        clearTimeout(timeout);
        rmSync(dir, { recursive: true, force: true });
    }
}

if (process.argv[2] === "--host") await host();
else await benchmark();
