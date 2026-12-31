/** 从独立的消费项目验证 npm 公共入口、声明和实际安装的编解码器。 */
import { execFileSync } from "node:child_process";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { testTarball } from "../../../scripts/check-package.mjs";

const dir = mkdtempSync(join(tmpdir(), "rapidlink-envelope-pack-"));
function run(...args) {
    execFileSync(process.execPath, args, { cwd: dir, stdio: "inherit" });
}
try {
    const tarball = testTarball(dir, "envelope");
    // npm 会向上查找项目。显式声明独立包，避免将测试依赖写回源码仓库。
    writeFileSync(join(dir, "package.json"), '{"private":true,"type":"module"}');
    run(process.env.npm_execpath, "install", "--offline", "--ignore-scripts", "--no-audit", "--no-fund", tarball);
    writeFileSync(join(dir, "consumer.mts"), `
        import { EnvelopeType, encodeEnvelope, decodeEnvelope } from "@rapidlink/envelope";
        const storage = new Uint8Array(64);
        const frame = encodeEnvelope({
            type: EnvelopeType.Request, id: 7, flag: 1, payload: Uint8Array.of(0, 255),
        }, storage);
        if (frame?.byteLength !== 50 || frame.buffer !== storage.buffer) throw Error("Invalid frame view");
        const message = decodeEnvelope(frame);
        if (message?.id !== 7 || message.payload[1] !== 255) throw Error("Invalid wire frame");
    `);
    const tsc = createRequire(import.meta.url).resolve("typescript/bin/tsc");
    run(tsc, "--strict", "--target", "ES2022", "--module", "NodeNext", "consumer.mts");
    run("consumer.mjs");
} finally {
    rmSync(dir, { recursive: true, force: true });
}
