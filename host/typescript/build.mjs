import { execFileSync } from "node:child_process";
import { createRequire } from "node:module";
import { copyFileSync, rmSync } from "node:fs";
import path from "node:path";
import * as esbuild from "esbuild";

const watch = process.argv.includes("--watch");
const esbuildOptions = {
    entryPoints: {
        index: "src/index.ts",
        wasm: "src/wasm.ts",
    },
    bundle: true,
    format: "esm",
    platform: "neutral",
    target: "es2020",
    minify: true,
    treeShaking: true,
    sourcemap: false,
    splitting: false,
    outdir: "dist",
    external: ["node:*"],
    logLevel: "info",
};

/** 调用 tsc 生成类型声明文件 */
const emitDts = () => {
    const require = createRequire(path.resolve("package.json"));
    const tscBin = path.resolve(path.dirname(require.resolve("typescript")), "..", "bin", "tsc");
    execFileSync(
        process.execPath,
        [tscBin, "-p", "tsconfig.json", "--declaration", "--emitDeclarationOnly", "--noEmit", "false", "--outDir", "dist"],
        { stdio: "inherit" },
    );
    copyFileSync("../../LICENSE", "dist/LICENSE");
    copyFileSync("../../THIRD-PARTY-NOTICES.txt", "dist/THIRD-PARTY-NOTICES.txt");
};

rmSync("dist", { recursive: true, force: true });
if (watch) {
    const ctx = await esbuild.context(esbuildOptions);
    await ctx.watch();
    emitDts();
} else {
    await esbuild.build(esbuildOptions);
    emitDts();
}
