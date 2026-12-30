/** 在项目之外安装实际 npm 压缩包，检查导出、类型和原生调用。 */
import { execFileSync } from "node:child_process";
import { copyFileSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";

const dir = mkdtempSync(join(tmpdir(), "rapidlink-host-pack-"));
const npm = process.env.npm_execpath;
const tsc = createRequire(import.meta.url).resolve("typescript/bin/tsc");
function run(args, cwd = dir) {
    execFileSync(process.execPath, args, { cwd, stdio: "inherit" });
}

try {
    run([npm, "pack", "--pack-destination", dir], process.cwd());
    const tarball = readdirSync(dir).find((name) => name.endsWith(".tgz"));
    writeFileSync(join(dir, "package.json"), '{"private":true,"type":"module"}');
    run([npm, "install", "--offline", "--no-audit", "--no-fund", "--ignore-scripts", join(dir, tarball)]);
    writeFileSync(join(dir, "main.mts"), `
        import { RuntimeHost, runtimeHost, RuntimeEnvelopeCtrl } from "@rapidlink/host";
        import { buildWasmHostWorkerScript } from "@rapidlink/host/wasm";
        const host: RuntimeHost = runtimeHost;
        host.init({ hostType: "consumer", metadata: new Uint8Array([1]) });
        void [RuntimeEnvelopeCtrl.ExpectReply, buildWasmHostWorkerScript];
    `);
    for (const [mode, resolution] of [["NodeNext", "NodeNext"], ["ESNext", "Bundler"]]) {
        run([tsc, "--strict", "--noEmit", "--target", "ES2022", "--module", mode,
            "--moduleResolution", resolution, "main.mts"]);
    }
    copyFileSync("test/runtime-host.test.mjs", join(dir, "runtime-host.test.mjs"));
    run(["--test", "runtime-host.test.mjs"]);
} finally {
    rmSync(dir, { recursive: true, force: true });
}
