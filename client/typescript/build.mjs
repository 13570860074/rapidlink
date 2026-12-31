import { execFileSync } from "node:child_process";
import { createRequire } from "node:module";
import { copyFileSync, existsSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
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

/** NodeNext 要求声明文件使用完整的相对路径，包括目录入口的 index.js。 */
function rewriteDeclarationPaths(distDir) {
    for (const file of listFiles(distDir)) {
        if (!file.endsWith(".d.ts")) continue;
        const source = readFileSync(file, "utf8");
        const updated = source.replace(/(\bfrom\s+|\bimport\s*\(\s*)(["'])((?:@|\.{1,2})\/[^"']+)\2/g, (_, prefix, quote, spec) => {
            const modulePath = spec.replace(/\.js$/, "");
            const target = modulePath.startsWith("@/") ? path.join(distDir, modulePath.slice(2)) : path.resolve(path.dirname(file), modulePath);
            const entry = existsSync(target + ".d.ts") ? target : path.join(target, "index");
            if (!existsSync(entry + ".d.ts")) throw new Error(`Unresolved declaration: ${spec} in ${file}`);
            let rel = path.relative(path.dirname(file), entry).replace(/\\/g, "/");
            if (!rel.startsWith(".")) rel = "./" + rel;
            return prefix + quote + rel + ".js" + quote;
        });
        if (updated !== source) writeFileSync(file, updated);
    }
}

const watch = process.argv.includes("--watch");
const esbuildOptions = {
    bundle: true,
    format: "esm",
    platform: "neutral",
    target: "es2020",
    minify: true,
    treeShaking: true,
    sourcemap: false,
    splitting: true,
    outdir: "dist",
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
    rewriteDeclarationPaths(path.resolve("dist"));
    copyFileSync("../../LICENSE", "dist/LICENSE");
    copyFileSync("../../THIRD-PARTY-NOTICES.txt", "dist/THIRD-PARTY-NOTICES.txt");
};

// 同一环境的主入口与高级入口共享类和原生绑定，Node 和浏览器各自持有默认连接服务。
// 共享模块保留在 dist 根目录，原生扩展相对于 import.meta.url 定位。
const targets = [
    { entryPoints: ["src/index.ts", "src/advanced.ts"], chunkNames: "node-[hash]" },
    { entryPoints: ["src/browser.ts", "src/advanced.browser.ts"], chunkNames: "browser-[hash]" },
];
rmSync("dist", { recursive: true, force: true });
for (const target of targets) {
    const options = { ...esbuildOptions, ...target };
    if (watch) {
        const ctx = await esbuild.context(options);
        await ctx.watch();
    } else {
        await esbuild.build(options);
    }
}
emitDts();
