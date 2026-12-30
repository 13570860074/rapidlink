/** 跨环境（Browser / Worker / Node）纯 JS Base64 解码为 Uint8Array */
export function decodeBase64Bytes(b64: string): Uint8Array {
    if (!b64) {
        return new Uint8Array(0);
    }
    if (typeof atob === "function") {
        const bin = atob(b64);
        const out = new Uint8Array(bin.length);
        for (let i = 0; i < bin.length; i++) {
            out[i] = bin.charCodeAt(i) & 0xff;
        }
        return out;
    }
    const clean = b64.replace(/[\r\n\s]/g, "");
    const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const bytes: number[] = [];
    let buffer = 0;
    let bits = 0;
    for (let i = 0; i < clean.length; i++) {
        const ch = clean[i];
        if (ch === "=") {
            break;
        }
        const val = alphabet.indexOf(ch);
        if (val < 0) {
            continue;
        }
        buffer = (buffer << 6) | val;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes.push((buffer >> bits) & 0xff);
        }
    }
    return new Uint8Array(bytes);
}

/** 跨环境（Browser / Worker / Node）纯 JS Base64 编码 */
export function encodeBase64Bytes(bytes: Uint8Array): string {
    if (!bytes || bytes.byteLength === 0) {
        return "";
    }
    if (typeof btoa === "function") {
        let bin = "";
        for (let i = 0; i < bytes.byteLength; i++) {
            bin += String.fromCharCode(bytes[i]);
        }
        return btoa(bin);
    }
    const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let out = "";
    const len = bytes.byteLength;
    for (let i = 0; i < len; i += 3) {
        const a = bytes[i];
        const b = i + 1 < len ? bytes[i + 1] : 0;
        const c = i + 2 < len ? bytes[i + 2] : 0;
        const triple = (a << 16) | (b << 8) | c;
        out += alphabet[(triple >> 18) & 0x3f];
        out += alphabet[(triple >> 12) & 0x3f];
        out += i + 1 < len ? alphabet[(triple >> 6) & 0x3f] : "=";
        out += i + 2 < len ? alphabet[triple & 0x3f] : "=";
    }
    return out;
}
