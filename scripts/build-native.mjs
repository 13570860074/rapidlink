import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readdirSync } from "node:fs";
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

// 使用顶层 CMake 一次构建两端。平台参数与 host/、client/ 的独立预设保持一致。
const options = [];
if (!system || (platform !== system && !crossLinux) || positionals.length > 2) {
    throw new Error(`Cannot build ${target} on ${process.platform}. Run the platform script on its target OS.`);
}
if (platform === "macos" && (arch === "arm64" || arch === "x64")) {
    options.push(`-DCMAKE_OSX_ARCHITECTURES=${arch === "x64" ? "x86_64" : "arm64"}`, "-DCMAKE_OSX_DEPLOYMENT_TARGET=10.15");
} else if (platform === "windows" && Object.hasOwn(windowsPlatform, arch)) {
    options.push("-G", "Visual Studio 17 2022", "-A", windowsPlatform[arch]);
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
