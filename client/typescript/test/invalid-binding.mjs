/** 在独立进程模拟不兼容的扩展，验证损坏或版本不一致时不会静默降级。 */
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readdirSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { envelopeProtoVersion } from "@rapidlink/envelope";
import { ChannelClient } from "@rapidlink/client/advanced";

const require = createRequire(import.meta.url);
const dir = new URL("../prebuilds/", import.meta.resolve("@rapidlink/client"));
const addons = readdirSync(dir).filter(name => name.endsWith(".node"))
    .map(name => require.resolve(fileURLToPath(new URL(name, dir))));
const runtime = new ChannelClient();
const versions = { abiVersion: () => 1, envelopeVersion: envelopeProtoVersion };
for (const [connection, expected] of [
    [{}, /Missing native version exports/],
    [{ ...versions, abiVersion: () => 0 }, /Incompatible node_native: ABI 0/],
    [{ ...versions, envelopeVersion: () => -1 }, /Envelope -1/],
    [versions, /connection.init is missing/],
]) {
    for (const path of addons) {
        require.cache[path] = { loaded: true, exports: { connection } };
    }
    await assert.rejects(runtime.init(), expected);
}
for (const path of addons) delete require.cache[path];
await runtime.init();
assert.notEqual(runtime.connectManager().readHostRegistryJson(), null);
runtime.destroy();
