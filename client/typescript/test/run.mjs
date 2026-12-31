import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { cpSync, mkdtempSync, readdirSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { build } from "esbuild";
import { pathToFileURL } from "node:url";
import { hostUrl as localHostUrl } from "./support.mjs";
import { testTarball } from "../../../scripts/check-package.mjs";

const tsc = createRequire(import.meta.url).resolve("typescript/bin/tsc");
const npm = process.env.npm_execpath;
let hostUrl = localHostUrl;
const pack = process.argv.includes("--pack");
const strict = pack || process.argv.includes("--strict");

function run(cwd, ...args) {
    execFileSync(process.execPath, args, {
        cwd, stdio: "inherit",
        env: { ...process.env, RAPIDLINK_TEST_HOST_URL: hostUrl.href, RAPIDLINK_STRICT_TESTS: strict ? "1" : "0" },
    });
}

function suite(cwd, extraTypeTests = []) {
    if (strict) {
        run(cwd, "--input-type=module", "-e", `
            import { loadNativeConnectionBinding } from "@rapidlink/client/advanced";
            import { loadNativeRuntimeBinding } from ${JSON.stringify(hostUrl.href)};
            loadNativeConnectionBinding();
            loadNativeRuntimeBinding();
        `);
    }
    const typecheckConfig = join(cwd, ".tsconfig.sdk-types.json");
    try {
        for (const [mode, resolution] of [["NodeNext", "NodeNext"], ["ESNext", "Bundler"]]) {
            writeFileSync(typecheckConfig, JSON.stringify({
                compilerOptions: {
                    strict: true,
                    noEmit: true,
                    target: "ES2022",
                    module: mode,
                    moduleResolution: resolution,
                    types: [],
                },
                files: ["test/sdk-types.mts", ...extraTypeTests],
            }));
            run(cwd, tsc, "--project", typecheckConfig);
        }
    } finally {
        rmSync(typecheckConfig, { force: true });
    }
    const tests = readdirSync(join(cwd, "test")).filter(name => name.endsWith(".test.mjs"));
    run(cwd, "--test", "--test-concurrency=1", ...tests.map(name => join("test", name)));
}

/** 在仓库外安装实际 tarball，避免源码、开发依赖或工作区的原生文件掩盖漏包。 */
async function testPackage() {
    const dir = mkdtempSync(join(tmpdir(), "rapidlink-client-pack-"));
    try {
        const tarball = testTarball(dir, "client");
        writeFileSync(join(dir, "package.json"), '{"private":true,"type":"module"}');
        const packages = [tarball];
        if (process.env.RAPIDLINK_TEST_PACKAGES) {
            // 最终包必须与随批次交付的 Host 和 Envelope 互通。
            packages.push(testTarball(dir, "host"), testTarball(dir, "envelope"));
            hostUrl = pathToFileURL(join(dir, "node_modules", "@rapidlink", "host", "dist", "index.js"));
        }
        run(dir, npm, "install", "--prefer-offline", "--ignore-scripts", "--no-audit", "--no-fund", ...packages);
        const installed = join(dir, "node_modules", "@rapidlink", "client");
        assert.deepEqual(readFileSync(join(installed, "dist", "LICENSE")), readFileSync("../../LICENSE"));
        await build({
            absWorkingDir: dir, platform: "browser", bundle: true, write: false, format: "esm",
            stdin: { contents: 'export * from "@rapidlink/client"; export * from "@rapidlink/client/advanced";', resolveDir: dir },
        });
        cpSync("test", join(dir, "test"), { recursive: true });
        // 模拟业务包把 SDK 声明打进自身产物。两个副本的 protected 方法来自不同声明。
        cpSync(join(installed, "dist"), join(dir, "bundled-sdk"), { recursive: true });
        writeFileSync(join(dir, "bundled-adapter.mts"), `
            import { RuntimeClient } from "@rapidlink/client";
            import { RuntimeAdapter } from "./bundled-sdk/index.js";
            class ArxAdapter extends RuntimeAdapter {
                query() { return this.sendRequestSync(1, new Uint8Array()); }
            }
            const client = new RuntimeClient();
            client.registerAdapter(12500, new ArxAdapter(), () => {});
            await client.registerAdapterAsync(12501, new ArxAdapter());
        `);
        suite(dir, ["bundled-adapter.mts"]);
        run(dir, "test/invalid-binding.mjs");
        renameSync(join(installed, "prebuilds"), join(dir, "disabled-prebuilds"));
        run(dir, "--input-type=module", "-e", `
            import assert from "node:assert/strict";
            import { ChannelClient, loadNativeConnectionBinding } from "@rapidlink/client/advanced";
            assert.throws(loadNativeConnectionBinding, /Native module not found/);
            const client = new ChannelClient();
            await client.init();
            assert.equal(client.connectManager().readHostRegistryJson(), null);
            client.destroy();
        `);
    } finally {
        rmSync(dir, { recursive: true, force: true });
    }
}

if (pack) {
    await testPackage();
} else {
    suite(process.cwd());
}
