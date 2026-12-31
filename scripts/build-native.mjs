import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";

// 根目录和两个 TypeScript 包共用构建入口。
process.chdir(fileURLToPath(new URL("../", import.meta.url)));
const { values, positionals } = parseArgs({
    options: { test: { type: "boolean" }, debug: { type: "boolean" }, addon: { type: "string" } },
    allowPositionals: true,
});
const system = { darwin: "macos", win32: "windows", linux: "linux" }[process.platform];
const currentArch = process.arch === "ia32" ? "x86" : process.arch;
const [platform = system, arch = currentArch] = positionals;
const config = values.debug ? "Debug" : "Release";
const target = `${platform}-${arch}${values.debug ? "-debug" : ""}`;
const crossLinux = platform === "linux" && (system !== "linux" || arch !== currentArch);
const linuxCpu = { x86: "x86", x64: "x86_64", arm64: "aarch64" };
const windowsPlatform = { x86: "Win32", x64: "x64", arm64: "ARM64" };
const addons = { host: "runtime_node", client: "node_native" };
if (values.addon !== undefined && !Object.hasOwn(addons, values.addon)) {
    throw new Error("--addon must be host or client.");
}
if (values.test && (crossLinux || values.addon)) {
    throw new Error("Run tests with a full native build on the target OS.");
}

const vsToolsets = {
    18: {
        generator: "Visual Studio 18 2026",
        candidates: [
            { vc: "v180", toolset: "v145", isDefault: true, versionFiles: ["Microsoft.VCToolsVersion.default.txt"], prefixes: ["14.5"] },
            { vc: "v170", toolset: "v143", isDefault: false, versionFiles: ["Microsoft.VCToolsVersion.v143.default.txt", "Microsoft.VCToolsVersion.default.txt"], prefixes: ["14.4", "14.3"] },
            { vc: "v160", toolset: "v142", isDefault: false, versionFiles: ["Microsoft.VCToolsVersion.v142.default.txt"], prefixes: ["14.2"] },
        ],
    },
    17: {
        generator: "Visual Studio 17 2022",
        candidates: [
            { vc: "v170", toolset: "v143", isDefault: true, versionFiles: ["Microsoft.VCToolsVersion.v143.default.txt", "Microsoft.VCToolsVersion.default.txt"], prefixes: ["14.4", "14.3"] },
            { vc: "v160", toolset: "v142", isDefault: false, versionFiles: ["Microsoft.VCToolsVersion.v142.default.txt"], prefixes: ["14.2"] },
        ],
    },
    16: {
        generator: "Visual Studio 16 2019",
        candidates: [
            { vc: "v160", toolset: "v142", isDefault: true, versionFiles: ["Microsoft.VCToolsVersion.v142.default.txt", "Microsoft.VCToolsVersion.default.txt"], prefixes: ["14.2"] },
        ],
    },
};

function findMsvcVersion(installPath, arch, vsArch, candidate) {
    const targets = join(installPath, "MSBuild", "Microsoft", "VC", candidate.vc, "Platforms", vsArch, "PlatformToolsets", candidate.toolset, "Toolset.targets");
    if (!existsSync(targets)) return null;
    const msvcBase = join(installPath, "VC", "Tools", "MSVC");
    if (!existsSync(msvcBase)) return null;

    let defaultVersion = "";
    for (const file of candidate.versionFiles) {
        const versionPath = join(installPath, "VC", "Auxiliary", "Build", file);
        if (existsSync(versionPath)) {
            defaultVersion = readFileSync(versionPath, "utf8").trim();
            break;
        }
    }

    const versions = [];
    if (defaultVersion) versions.push(defaultVersion);
    for (const entry of readdirSync(msvcBase).sort().reverse()) {
        if (entry !== defaultVersion && candidate.prefixes.some(prefix => entry.startsWith(prefix))) {
            versions.push(entry);
        }
    }

    const hosts = ["Hostx64", "Hostarm64", "Hostx86"];
    for (const ver of versions) {
        const hasLib = existsSync(join(msvcBase, ver, "lib", arch, "libcmt.lib"));
        const hasCompiler = hosts.some(host => existsSync(join(msvcBase, ver, "bin", host, arch, "cl.exe")));
        if (hasLib && hasCompiler) {
            return { version: ver, isDefaultVersion: ver === defaultVersion };
        }
    }
    return null;
}

function resolveWindowsToolchain(arch, vsArch) {
    if (process.env.CMAKE_GENERATOR) {
        const generator = process.env.CMAKE_GENERATOR;
        const isVs = generator.startsWith("Visual Studio ");
        const toolset = isVs ? (process.env.CMAKE_GENERATOR_TOOLSET || "") : "";
        const instance = isVs && process.env.CMAKE_GENERATOR_INSTANCE
            ? process.env.CMAKE_GENERATOR_INSTANCE.replaceAll("\\", "/")
            : "";
        const args = ["-G", generator];
        if (isVs) {
            args.push("-A", vsArch);
            if (toolset) args.push("-T", toolset);
            if (instance) args.push(`-DCMAKE_GENERATOR_INSTANCE=${instance}`);
        }
        return { args, cache: { generator, platform: isVs ? vsArch : "", toolset, instance } };
    }

    const help = spawnSync("cmake", ["--help"], { encoding: "utf8" });
    if (help.error) throw help.error;
    const supportedGenerators = new Set();
    for (const match of (help.stdout || "").matchAll(/^\*?\s*(Visual Studio \d+ \d{4})\b/gm)) {
        supportedGenerators.add(match[1]);
    }

    const vswherePath = [process.env["ProgramFiles(x86)"], process.env.ProgramFiles, "C:\\Program Files (x86)"]
        .filter(Boolean)
        .map(root => join(root, "Microsoft Visual Studio", "Installer", "vswhere.exe"))
        .find(existsSync);
    if (!vswherePath) {
        return {
            args: ["-G", "Visual Studio 17 2022", "-A", vsArch],
            cache: { generator: "Visual Studio 17 2022", platform: vsArch, toolset: "", instance: "" },
        };
    }

    const query = spawnSync(vswherePath, ["-products", "*", "-prerelease", "-requiresAny", "-format", "json"], { encoding: "utf8" });
    if (query.error) throw query.error;
    if (query.status !== 0) {
        throw new Error(`Failed to query Visual Studio installations via ${vswherePath}: ${(query.stderr || query.stdout || "").trim()}`);
    }
    const instances = JSON.parse(query.stdout || "[]");
    const supported = [];
    const unsupported = [];
    for (const inst of instances) {
        const major = Number.parseInt(String(inst.installationVersion || "").split(".")[0], 10);
        const spec = vsToolsets[major];
        if (!spec || !inst.installationPath) continue;
        for (const candidate of spec.candidates) {
            const ver = findMsvcVersion(inst.installationPath, arch, vsArch, candidate);
            if (!ver) continue;
            const toolset = !ver.isDefaultVersion
                ? `${candidate.toolset},version=${ver.version}`
                : (candidate.isDefault ? "" : candidate.toolset);
            const match = {
                major,
                isPrerelease: Boolean(inst.isPrerelease),
                generator: spec.generator,
                platform: vsArch,
                toolset,
                instance: inst.installationPath.replaceAll("\\", "/"),
            };
            if (supportedGenerators.has(spec.generator)) supported.push(match);
            else unsupported.push(match);
            break;
        }
    }

    supported.sort((a, b) =>
        Number(b.major === 17) - Number(a.major === 17) ||
        Number(a.isPrerelease) - Number(b.isPrerelease) ||
        b.major - a.major);

    if (supported.length === 0) {
        if (unsupported.length > 0) {
            const found = unsupported.map(item => `${item.generator} (${item.instance})`).join(", ");
            throw new Error(`Found ${vsArch} C++ tools in ${found}, but this CMake does not support that generator. Upgrade CMake or install the toolset in Visual Studio 2022.`);
        }
        const component = arch === "arm64"
            ? "Microsoft.VisualStudio.Component.VC.Tools.ARM64"
            : "Microsoft.VisualStudio.Component.VC.Tools.x86.x64";
        throw new Error(`No Visual Studio installation provides C++ build tools for ${vsArch}. Install ${component} via Visual Studio Installer.`);
    }

    const selected = supported[0];
    const args = ["-G", selected.generator, "-A", selected.platform];
    if (selected.toolset) args.push("-T", selected.toolset);
    args.push(`-DCMAKE_GENERATOR_INSTANCE=${selected.instance}`);
    return { args, cache: selected };
}

function resetStaleCMakeCache(dir, expectedCache) {
    const cacheFile = join(dir, "CMakeCache.txt");
    if (!existsSync(cacheFile)) return;
    const incomplete = !existsSync(join(dir, "cmake_install.cmake"));
    let mismatch = false;
    if (expectedCache) {
        const content = readFileSync(cacheFile, "utf8");
        const getValue = key => {
            const match = new RegExp(`^${key}:[^=]+=(.*)$`, "m").exec(content);
            return match ? match[1].trim() : "";
        };
        mismatch =
            getValue("CMAKE_GENERATOR") !== expectedCache.generator ||
            getValue("CMAKE_GENERATOR_PLATFORM") !== expectedCache.platform ||
            getValue("CMAKE_GENERATOR_TOOLSET") !== expectedCache.toolset ||
            (Boolean(expectedCache.instance) && getValue("CMAKE_GENERATOR_INSTANCE") !== expectedCache.instance);
    }
    if (incomplete || mismatch) {
        console.log(`Clearing stale CMake cache in ${dir}.`);
        rmSync(cacheFile, { force: true });
        rmSync(join(dir, "CMakeFiles"), { recursive: true, force: true });
    }
}

// 使用顶层 CMake 一次构建两端。平台参数与 host/、client/ 的独立预设保持一致。
const options = [];
let windowsCache = null;
if (!system || (platform !== system && !crossLinux) || positionals.length > 2) {
    throw new Error(`Cannot build ${target} on ${process.platform}. Run the platform script on its target OS.`);
}
if (platform === "macos" && (arch === "arm64" || arch === "x64")) {
    options.push(`-DCMAKE_OSX_ARCHITECTURES=${arch === "x64" ? "x86_64" : "arm64"}`, "-DCMAKE_OSX_DEPLOYMENT_TARGET=10.15");
} else if (platform === "windows" && Object.hasOwn(windowsPlatform, arch)) {
    const toolchain = resolveWindowsToolchain(arch, windowsPlatform[arch]);
    options.push(...toolchain.args);
    windowsCache = toolchain.cache;
    console.log(`Using ${windowsCache.generator} (${windowsCache.platform}${windowsCache.toolset ? `, ${windowsCache.toolset}` : ""}) at ${windowsCache.instance || "default"}`);
} else if (platform === "linux" && Object.hasOwn(linuxCpu, arch)) {
    // 同架构 Linux 沿用本机编译器。跨系统或架构时由 Zig 提供目标头文件和链接器。
    if (crossLinux) {
        process.env.CMAKE_TOOLCHAIN_FILE = fileURLToPath(new URL("./linux-zig.cmake", import.meta.url));
        options.push("-G", system === "windows" ? "Ninja" : "Unix Makefiles", `-DRAPIDLINK_LINUX_CPU=${linuxCpu[arch]}`);
        if (process.env.ZIG) options.push(`-DRAPIDLINK_ZIG:FILEPATH=${process.env.ZIG}`);
    }
} else {
    throw new Error(`Unsupported native target ${target} on ${system}-${currentArch}.`);
}
if (process.env.NODE_HEADER_ROOT) options.push(`-DNODE_HEADER_ROOT:PATH=${process.env.NODE_HEADER_ROOT}`);

function run(command, ...args) {
    const result = spawnSync(command, args, { stdio: "inherit" });
    if (result.error) throw result.error;
    if (result.status !== 0) process.exit(result.status ?? 1);
}

// 每个架构和配置有独立的 CMake 缓存。
const dir = `build/rapidlink/${target}${crossLinux ? "-zig" : ""}`;
resetStaleCMakeCache(dir, windowsCache);
run("cmake", "-S", ".", "-B", dir, ...options,
    `-DCMAKE_BUILD_TYPE=${config}`, `-DBUILD_TESTING=${values.test ? "ON" : "OFF"}`,
    "-DRAPIDLINK_BUILD_HOST=ON", "-DRAPIDLINK_BUILD_HOST_NODE=ON", "-DRAPIDLINK_BUILD_CLIENT=ON", "-DRAPIDLINK_BUILD_CLIENT_NODE=ON");
// 限制默认并发，避免 Makefiles 在不带数量的 --parallel 下同时编译全部源文件。
const targets = values.addon ? ["--target", addons[values.addon]] : [];
run("cmake", "--build", dir, "--config", config, ...targets, "--parallel", process.env.CMAKE_BUILD_PARALLEL_LEVEL || "4");
if (!values.debug) {
    // 增量编译如果没有重新链接，CMake 的 POST_BUILD 不会执行。补齐被清空或替换的扩展。
    for (const name of values.addon ? [values.addon] : Object.keys(addons)) {
        const base = `${dir}/${name}`;
        const output = existsSync(`${base}/Release`) ? `${base}/Release` : base;
        const prefix = `node_${name}_${platform === "windows" ? "win" : platform}_${arch}_v`;
        const files = readdirSync(output).filter(file => file.startsWith(prefix) && file.endsWith(".node"));
        if (files.length !== 1) throw new Error(`Expected one ${prefix}*.node in ${output}, found ${files.length}.`);
        const prebuilds = `${name}/typescript/prebuilds`;
        mkdirSync(prebuilds, { recursive: true });
        run("cmake", "-E", "copy_if_different", `${output}/${files[0]}`, prebuilds);
    }
}
if (values.test) {
    run("ctest", "--test-dir", dir, "-C", config, "--output-on-failure", "--no-tests=error");
} else if (!values.addon) {
    // macOS 安装脚本会重写调试宿主的 RPATH，必须从未修改的可执行文件开始。
    if (platform === "macos") process.env.CMAKE_INSTALL_ALWAYS = "1";
    run("cmake", "--install", dir, "--config", config, "--prefix", `dist/${target}`);
}
