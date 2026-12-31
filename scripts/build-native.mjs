import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readdirSync } from "node:fs";
import { parseArgs } from "node:util";

const { values, positionals } = parseArgs({
    options: { test: { type: "boolean" }, debug: { type: "boolean" } },
    allowPositionals: true,
});
const system = { darwin: "macos", win32: "windows", linux: "linux" }[process.platform];
const currentArch = process.arch === "ia32" ? "x86" : process.arch;
const [platform = system, arch = currentArch] = positionals;
const config = values.debug ? "Debug" : "Release";
const target = `${platform}-${arch}${values.debug ? "-debug" : ""}`;

// 使用顶层 CMake 一次构建两端。平台参数与 host/、client/ 的独立预设保持一致。
const options = [];
if (!system || platform !== system || positionals.length > 2) {
    throw new Error(`Cannot build ${target} on ${process.platform}. Run the platform script on its target OS.`);
}
if (platform === "macos" && (arch === "arm64" || arch === "x64")) {
    options.push(`-DCMAKE_OSX_ARCHITECTURES=${arch === "x64" ? "x86_64" : "arm64"}`, "-DCMAKE_OSX_DEPLOYMENT_TARGET=10.15");
} else if (platform === "windows" && (arch === "x64" || arch === "x86")) {
    options.push("-G", "Visual Studio 17 2022", "-A", arch === "x86" ? "Win32" : "x64");
} else if (platform !== "linux" || arch !== currentArch) {
    throw new Error(`Unsupported native target ${target} on ${system}-${currentArch}.`);
}
if (process.env.NODE_HEADER_ROOT) options.push(`-DNODE_HEADER_ROOT:PATH=${process.env.NODE_HEADER_ROOT}`);

function run(command, ...args) {
    const result = spawnSync(command, args, { stdio: "inherit" });
    if (result.error) throw result.error;
    if (result.status !== 0) process.exit(result.status ?? 1);
}

// 每个架构和配置有独立的 CMake 缓存。
const dir = `build/rapidlink/${target}`;
run("cmake", "-S", ".", "-B", dir, ...options,
    `-DCMAKE_BUILD_TYPE=${config}`, `-DBUILD_TESTING=${values.test ? "ON" : "OFF"}`,
    "-DRAPIDLINK_BUILD_HOST=ON", "-DRAPIDLINK_BUILD_HOST_NODE=ON", "-DRAPIDLINK_BUILD_CLIENT_NODE=ON");
// 限制默认并发，避免 Makefiles 在不带数量的 --parallel 下同时编译全部源文件。
run("cmake", "--build", dir, "--config", config, "--parallel", process.env.CMAKE_BUILD_PARALLEL_LEVEL || "4");
if (!values.debug) {
    // 增量编译如果没有重新链接，CMake 的 POST_BUILD 不会执行。补齐被清空或替换的扩展。
    for (const name of ["host", "client"]) {
        const base = `${dir}/${name}`;
        const output = existsSync(`${base}/Release`) ? `${base}/Release` : base;
        const addons = readdirSync(output).filter(file => file.endsWith(".node"));
        if (addons.length !== 1) throw new Error(`Expected one .node in ${output}, found ${addons.length}. Check the build directory.`);
        const prebuilds = `${name}/typescript/prebuilds`;
        mkdirSync(prebuilds, { recursive: true });
        run("cmake", "-E", "copy_if_different", `${output}/${addons[0]}`, prebuilds);
    }
}
if (values.test) {
    run("ctest", "--test-dir", dir, "-C", config, "--output-on-failure", "--no-tests=error");
} else {
    // macOS 安装脚本会重写调试宿主的 RPATH，必须从未修改的可执行文件开始。
    if (platform === "macos") process.env.CMAKE_INSTALL_ALWAYS = "1";
    run("cmake", "--install", dir, "--config", config, "--prefix", `dist/${target}`);
}
