import { execFileSync } from "node:child_process";
import { createRequire } from "node:module";
import { readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import path from "node:path";
import * as esbuild from "esbuild";

/** 递归列出目录下的所有文件路径 */
function listFiles(dir) {
    const out = [];
    for (const name of readdirSync(dir)) {
        const full = path.join(dir, name);
        if (statSync(full).isDirectory()) out.push(...listFiles(full));
        else out.push(full);
    }
    return out;
}

/** 将生成的 .d.ts 声明文件中的 @/ 路径别名重写为相对路径 */
function rewriteDtsAlias(distDir) {
    for (const file of listFiles(distDir)) {
        if (!file.endsWith(".d.ts")) continue;
        const source = readFileSync(file, "utf8");
        const updated = source.replace(/(["'])@\/([^"']+)\1/g, (_, quote, spec) => {
            let rel = path.relative(path.dirname(file), path.join(distDir, spec)).replace(/\\/g, "/");
            if (!rel.startsWith(".")) rel = "./" + rel;
            return quote + rel + quote;
        });
        if (updated !== source) writeFileSync(file, updated);
    }
}

const watch = process.argv.includes("--watch");
const esbuildOptions = {
    entryPoints: {
        index: "src/index.ts",
        browser: "src/browser.ts",
    },
    bundle: true,
    format: "esm",
    platform: "neutral",
    target: "es2020",
    minify: true,
    treeShaking: true,
    sourcemap: false,
    splitting: true,
    outdir: "dist",
    chunkNames: "chunks/[name]-[hash]",
    external: ["@rapidlink/envelope", "node:*"],
    logLevel: "info",
};

/** 调用 tsc 生成类型声明文件并修正路径别名 */
const emitDts = () => {
    const require = createRequire(path.resolve("package.json"));
    const tscBin = path.resolve(path.dirname(require.resolve("typescript")), "..", "bin", "tsc");
    execFileSync(
        process.execPath,
        [tscBin, "-p", "tsconfig.json", "--declaration", "--emitDeclarationOnly", "--noEmit", "false", "--outDir", "dist"],
        { stdio: "inherit" },
    );
    rewriteDtsAlias(path.resolve("dist"));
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
