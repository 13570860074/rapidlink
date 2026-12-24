import assert from "node:assert/strict";
import test from "node:test";
import { loadNativeConnectionBinding } from "../dist/index.js";

test("loads the ConnectManager-aligned native connection binding from the addon", async () => {
    try {
        const binding = loadNativeConnectionBinding();
        assert.strictEqual(loadNativeConnectionBinding(), binding);
        for (const name of [
            "init",
            "destroy",
            "bindChannel",
            "closeChannel",
            "sendMsg",
            "sendSync",
            "onClose",
            "onMsg",
            "onFastChannelState",
            "runHostAppsString",
        ]) {
            assert.equal(typeof binding[name], "function", name);
        }
        binding.init();
        assert.equal(binding.sendMsg(1, new Uint8Array([1, 2, 3])), false);
        assert.equal(binding.sendSync(1, new Uint8Array([1, 2, 3])), null);
        for (const name of [
            "sendHoststreamWait",
            "openSharedMemoryChannel",
            "closeSharedMemoryChannel",
            "onOpenSharedMemoryChannel",
            "onCloseSharedMemoryChannel",
            "hostTransport",
        ]) {
            assert.equal(binding[name], undefined, `${name} must remain internal or removed`);
        }

        for (const name of ["onMsg", "onClose"]) {
            const listenerId = binding[name](1, () => {});
            assert.equal(typeof listenerId, "number", `${name} should return a listener id`);
            assert.equal(binding[name](1, () => {}), listenerId, `${name} should replace only the JS callback`);
            assert.notEqual(binding[name](2, () => {}), listenerId, `${name} should isolate client subscriptions`);
            binding[name](1, null);
            binding[name](2, null);
        }

        binding.onFastChannelState(() => {});
        binding.onFastChannelState(null);

        // 绑定一个未监听的端口应快速返回 (0, null)
        const result = await new Promise((resolve) => {
            binding.bindChannel(19999, (clientId, app) => {
                resolve({ clientId, app });
            }, true);
            setTimeout(() => resolve({ clientId: 0, app: null }), 1500);
        });
        assert.deepEqual(result, { clientId: 0, app: null });

        binding.destroy();
    } catch (error) {
        assert.match(String(error), /Native module not found: .*node_native_/);
    }
});
