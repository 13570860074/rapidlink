import { once } from "node:events";
import { createInterface } from "node:readline";
import { Worker } from "node:worker_threads";

export const hostUrl = process.env.RAPIDLINK_TEST_HOST_URL
    ? new URL(process.env.RAPIDLINK_TEST_HOST_URL)
    : new URL("../../../host/typescript/dist/index.js", import.meta.url);
export const advancedBrowserUrl = new URL("advanced.browser.js", import.meta.resolve("@rapidlink/client/advanced"));
export const browserUrl = new URL("browser.js", import.meta.resolve("@rapidlink/client"));

/** 本地按需跳过未构建的依赖，集成与安装包测试必须真正执行。 */
export function skipMissing(t, reason) {
    if (process.env.RAPIDLINK_STRICT_TESTS === "1") {
        throw new Error(reason);
    }
    t.skip(reason);
}

/** 宿主加载失败会直接结束 stdout，此时应立即报告，不要一直等启动消息。 */
export async function readHostInfo(child) {
    const lines = createInterface({ input: child.stdout });
    child.once("error", error => lines.emit("error", error));
    for await (const line of lines) {
        return JSON.parse(line);
    }
    throw new Error("Host exited before reporting its port. Check the native Host build.");
}

/** hold 保持环境存活，用于模拟多个 Worker 竞争和被外部强制终止。 */
export function createClientWorker(hold = false) {
    return new Worker(`
        const { parentPort, workerData } = require("node:worker_threads");
        (async () => {
            const { ChannelClient } = await import(workerData.url);
            const runtime = new ChannelClient();
            try {
                await runtime.init();
                parentPort.postMessage(runtime.connectManager().readHostRegistryJson() === null ? "fallback" : "native");
            } catch (error) {
                parentPort.postMessage(error.code ?? error.message);
            } finally {
                if (workerData.hold) parentPort.on("message", () => {});
                else runtime.destroy();
            }
        })();
    `, { eval: true, workerData: { url: import.meta.resolve("@rapidlink/client/advanced"), hold } });
}

/** 等到 Worker 退出，确保原生环境清理钩子已执行。 */
export async function startWorkerClient() {
    const worker = createClientWorker();
    let result;
    worker.once("message", value => { result = value; });
    const [code] = await once(worker, "exit");
    if (code !== 0) throw new Error(`Worker exited with code ${code}`);
    return result;
}
