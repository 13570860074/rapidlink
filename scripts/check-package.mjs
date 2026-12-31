/** 按 npm 实际选入的文件做检查，避免开发目录中多余的文件掩盖漏包。 */
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync, rmSync, writeFileSync } from "node:fs";
import { isAbsolute, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

export function requireTargets() {
    assert.ok(process.env.RAPIDLINK_PACKAGE_TARGETS?.trim(),
        "Set RAPIDLINK_PACKAGE_TARGETS to the platforms included in this release.");
}

// 校验产物自身的架构标识，避免只改文件名就能通过跨平台打包检查。
function nativeTarget(path) {
    const data = readFileSync(path);
    if (data.readUInt32LE(0) === 0xfeedfacf) {
        const cpu = data.readUInt32LE(4);
        return { 0x01000007: "macos-x64", 0x0100000c: "macos-arm64" }[cpu];
    }
    if (data.readUInt32BE(0) === 0x7f454c46 && data[5] === 1) {
        return { 3: "linux-x86", 62: "linux-x64", 183: "linux-arm64" }[data.readUInt16LE(18)];
    }
    if (data.readUInt16LE(0) === 0x5a4d) {
        const offset = data.readUInt32LE(0x3c);
        if (data.readUInt32LE(offset) === 0x4550) {
            return { 0x14c: "win-x86", 0x8664: "win-x64", 0xaa64: "win-arm64" }[data.readUInt16LE(offset + 4)];
        }
    }
    throw new Error("Unrecognized native binary: " + path);
}

function checkNativeFiles(role, files) {
    // npm 版本和原生接口版本分别演进，按加载器使用的名称验收扩展。
    const loader = readFileSync("src/native-binding.ts", "utf8");
    const version = /const (?:RUNTIME|NATIVE)_VERSION = "(v\d+\.\d+\.\d+)"/.exec(loader)?.[1];
    assert.ok(version, "Cannot determine the native loader version");
    const targets = new Set();
    for (const path of files) {
        if (!path.startsWith("prebuilds/")) continue;
        const match = /^prebuilds\/node_(host|client)_(win|macos|linux)_(arm64|x64|x86)_(v\d+\.\d+\.\d+)\.node$/.exec(path);
        assert.ok(match && match[1] === role && match[4] === version, "Unexpected native file: " + path);
        const target = match[2] + "-" + match[3];
        assert.equal(nativeTarget(path), target, "Native target does not match filename: " + path);
        targets.add(target);
    }

    // 开发时只要求本机可用。显式声明发布清单时，也要拦截遗留的其他平台扩展。
    const platform = { darwin: "macos", win32: "win" }[process.platform] ?? process.platform;
    const arch = process.arch === "ia32" ? "x86" : process.arch;
    const requested = process.env.RAPIDLINK_PACKAGE_TARGETS;
    const expected = new Set(requested ? requested.split(",").map(item => item.trim()) : [platform + "-" + arch]);
    const missing = [...expected].filter(item => !targets.has(item));
    assert.equal(missing.length, 0, role + " missing native targets: " + missing.join(", "));
    if (requested) {
        const extra = [...targets].filter(item => !expected.has(item));
        assert.equal(extra.length, 0, role + " unexpected native targets: " + extra.join(", "));
    }
    console.log(role + " native targets: " + [...targets].sort().join(", "));
}

export function packAndCheck(destination) {
    const pkg = JSON.parse(readFileSync("package.json", "utf8"));
    const lock = JSON.parse(readFileSync("package-lock.json", "utf8"));
    assert.equal(lock.version, pkg.version);
    assert.equal(lock.packages[""].version, pkg.version);
    assert.equal(pkg.private, false);
    for (const [name, spec] of Object.entries(pkg.dependencies ?? {})) {
        assert.doesNotMatch(spec, /^(file:|link:|workspace:|[./])/, "Local dependency: " + name);
    }
    const options = destination ? ["--pack-destination", destination] : ["--dry-run"];
    const output = execFileSync(process.execPath, [process.env.npm_execpath, "pack", "--silent", "--json", ...options],
        { encoding: "utf8", stdio: ["ignore", "pipe", "inherit"] });
    const [archive] = JSON.parse(output);
    const files = new Set(archive.files.map(file => file.path));
    assert.equal(archive.name, pkg.name);
    assert.equal(archive.version, pkg.version);
    const entrypoints = Object.values(pkg.exports).flatMap(entry => Object.values(entry));
    const required = ["package.json", "README.md", "LICENSE", pkg.main, pkg.types, ...entrypoints];
    if (pkg.name === "@rapidlink/envelope") {
        required.push("README.zh-CN.md");
    } else {
        required.push("THIRD-PARTY-NOTICES.txt");
        for (const file of files) {
            if (file.endsWith(".js")) required.push(file + ".map");
        }
        checkNativeFiles(pkg.name.split("/")[1], files);
    }
    for (const entry of required) {
        assert.ok(files.has(entry.replace(/^\.\//, "")), pkg.name + " missing " + entry);
    }
    for (const file of files) {
        assert.match(file, /^(?:package\.json|LICENSE|README(?:\.zh-CN)?\.md|THIRD-PARTY-NOTICES\.txt|dist\/.+\.(?:js(?:\.map)?|d\.ts)|prebuilds\/[^/]+\.node)$/,
            "Unexpected package content: " + file);
    }
    console.log(pkg.name + "@" + pkg.version + " verified, " + files.size + " files");
    if (destination) return join(destination, archive.filename);
}

/** 只检查消费方显式导入的类型，避免临时目录上层的 @types 影响结果。 */
export function checkConsumerTypes(cwd, tsc, files, emit = false) {
    const config = join(cwd, ".tsconfig.sdk-types.json");
    try {
        for (const [module, moduleResolution] of [["NodeNext", "NodeNext"], ["ESNext", "Bundler"]]) {
            writeFileSync(config, JSON.stringify({
                compilerOptions: {
                    strict: true, types: [], target: "ES2022", module, moduleResolution,
                    noEmit: !emit || moduleResolution === "Bundler",
                },
                files,
            }));
            execFileSync(process.execPath, [tsc, "--project", config], { cwd, stdio: "inherit" });
        }
    } finally {
        rmSync(config, { force: true });
    }
}

/** 验收最终归档时直接使用传入的包，禁止重新从运行器工作区打包。 */
export function testTarball(destination, role) {
    const dir = process.env.RAPIDLINK_TEST_PACKAGES;
    if (!dir) return packAndCheck(destination);
    assert.ok(isAbsolute(dir), "RAPIDLINK_TEST_PACKAGES must be an absolute directory");
    const pkg = JSON.parse(readFileSync(new URL("../" + role + "/typescript/package.json", import.meta.url), "utf8"));
    return join(dir, "rapidlink-" + role + "-" + pkg.version + ".tgz");
}

if (fileURLToPath(import.meta.url) === resolve(process.argv[1])) {
    if (process.argv.includes("--release")) {
        if (JSON.parse(readFileSync("package.json", "utf8")).name !== "@rapidlink/envelope") requireTargets();
        assert.ok(!process.env.RAPIDLINK_TEST_PACKAGES, "Do not override the package during npm publish");
    }
    packAndCheck();
}
