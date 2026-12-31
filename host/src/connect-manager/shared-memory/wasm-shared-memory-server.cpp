#include "wasm-shared-memory-server.h"

#ifdef __EMSCRIPTEN__

#include <emscripten.h>

// 宏体由 Emscripten 作为 JavaScript 读取。C++ 格式化会拆开 === 和 !==。
// clang-format off
namespace
{
    /**
     * 初始化并缓存 globalThis.__rapidlinkWasmSab 视图，并挂载统一的 load/store/add/notify 辅助；
     * 同时兼容 SharedArrayBuffer（Atomics）与非 COOP/COEP 环境下的普通 ArrayBuffer（Worker postMessage 桥）。
     */
    EM_JS(int32_t, jsWasmSabEnsure, (), {
        var sab = globalThis.__rapidlinkWasmSab;
        var isShared = typeof SharedArrayBuffer !== "undefined" && (sab instanceof SharedArrayBuffer);
        var isPlain = typeof ArrayBuffer !== "undefined" && (sab instanceof ArrayBuffer);
        if (!sab || (!isShared && !isPlain))
        {
            globalThis.__rapidlinkWasmSabView = null;
            return 0;
        }
        var view = globalThis.__rapidlinkWasmSabView;
        if (view && view.sab === sab)
        {
            return 1;
        }
        if (sab.byteLength < 64)
        {
            return 0;
        }
        var i32 = new Int32Array(sab);
        var load = isShared ? function(idx) { return Atomics.load(i32, idx); } : function(idx) { return i32[idx] | 0; };
        var store = isShared ? function(idx, val) { Atomics.store(i32, idx, val); } : function(idx, val) { i32[idx] = val | 0; };
        var add = isShared ? function(idx, delta) { return Atomics.add(i32, idx, delta); } : function(idx, delta)
        {
            var old = i32[idx] | 0;
            i32[idx] = (old + delta) | 0;
            return old;
        };
        var notify = isShared
            ? function(idx) { Atomics.notify(i32, idx); }
            : function(_idx)
            {
                if (typeof globalThis.__rapidlinkWasmOnNotify === "function")
                {
                    globalThis.__rapidlinkWasmOnNotify();
                }
            };
        var magic = load(0) >>> 0;
        var version = load(1) >>> 0;
        var maxClients = load(2) >>> 0;
        var chunkCapacity = load(3) >>> 0;
        if (magic !== 0x52504C57 || version !== 1 || maxClients === 0 || maxClients > 32 || chunkCapacity === 0)
        {
            return 0;
        }
        var slotStride = 32 + 2 * chunkCapacity;
        if (sab.byteLength < 64 + maxClients * slotStride)
        {
            return 0;
        }
        var slotStrideI32 = slotStride >> 2;
        globalThis.__rapidlinkWasmSabView = {
            sab: sab,
            isShared: isShared,
            i32 : i32,
            u8 : new Uint8Array(sab),
            maxClients: maxClients,
            chunkCapacity: chunkCapacity,
            slotStride: slotStride,
            slotStrideI32 : slotStrideI32,
            load: load,
            store: store,
            add: add,
            notify: notify,
            notifyReply: function(slotIdx) {
                if (slotIdx >= 0 && slotIdx < maxClients) {
                    var base = 16 + slotIdx * slotStrideI32;
                    add(base + 6, 1);
                    if (load(base + 7) !== 0) notify(base + 6);
                }
                add(7, 1);
                notify(7);
            }
        };
        return 1;
    });

    EM_JS(int32_t, jsWasmSabHeaderLoad, (int32_t idx), {
        var v = globalThis.__rapidlinkWasmSabView;
        return v ? v.load(idx) : 0;
    });

    EM_JS(int32_t, jsWasmSabSlotLoad, (int32_t slotIdx, int32_t fieldIdx), {
        var v = globalThis.__rapidlinkWasmSabView;
        if (!v || slotIdx < 0 || slotIdx >= v.maxClients)
        {
            return 0;
        }
        return v.load(16 + slotIdx * v.slotStrideI32 + fieldIdx);
    });

    EM_JS(int32_t, jsWasmSabTryOpenSlot, (int32_t slotIdx, uint32_t clientId), {
        var v = globalThis.__rapidlinkWasmSabView;
        if (!v || slotIdx < 0 || slotIdx >= v.maxClients) return 0;
        var base = 16 + slotIdx * v.slotStrideI32;
        if ((v.load(base + 1) >>> 0) !== (clientId >>> 0)) return 0;
        if (v.isShared) {
            if (Atomics.compareExchange(v.i32, base, 1, 2) !== 1) return 0;
        } else {
            if (v.load(base) !== 1) return 0;
            v.store(base, 2);
        }
        v.notifyReply(slotIdx);
        return 1;
    });

    EM_JS(void, jsWasmSabResetSlotToFree, (int32_t slotIdx), {
        var v = globalThis.__rapidlinkWasmSabView;
        if (!v || slotIdx < 0 || slotIdx >= v.maxClients)
        {
            return;
        }
        var base = 16 + slotIdx * v.slotStrideI32;
        v.store(base + 2, 0);
        v.store(base + 3, 0);
        v.store(base + 4, 0);
        v.store(base + 5, 0);
        v.store(base + 1, 0);
        v.store(base + 0, 0);
        v.notify(base + 4);
        v.notifyReply(slotIdx);
    });

    /**
     * 非阻塞读取请求槽：直接拷贝到对齐目标缓冲后立即归还 reqSequence=0 并唤醒等待写入分片的客户端。
     * 返回值：>0 为实际字节数，0 为空槽，-1 为非法长度。
     */
    EM_JS(int32_t, jsWasmSabReadRequest, (int32_t slotIdx, uint8_t *dstPtr, uint32_t maxLen), {
        var v = globalThis.__rapidlinkWasmSabView;
        if (!v || slotIdx < 0 || slotIdx >= v.maxClients)
        {
            return 0;
        }
        var base = 16 + slotIdx * v.slotStrideI32;
        if (v.load(base + 2) === 0)
        {
            return 0;
        }
        var len = v.load(base + 3) >>> 0;
        if (len === 0 || len > v.chunkCapacity || len > (maxLen >>> 0))
        {
            v.store(base + 2, 0);
            v.notify(base + 2);
            return -1;
        }
        var reqByteOff = 64 + slotIdx * v.slotStride + 32;
        HEAPU8.set(v.u8.subarray(reqByteOff, reqByteOff + len), dstPtr >>> 0);
        v.store(base + 2, 0);
        v.notify(base + 2);
        v.notifyReply(slotIdx);
        return len | 0;
    });

    /** 非阻塞写入回复槽：成功返回 1，槽忙或已关闭返回 0 */
    EM_JS(int32_t, jsWasmSabWriteReply,
          (int32_t slotIdx, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen), {
        var v = globalThis.__rapidlinkWasmSabView;
        if (!v || slotIdx < 0 || slotIdx >= v.maxClients)
        {
            return 0;
        }
        var n = (headLen + bodyLen) >>> 0;
        if (n === 0 || n > v.chunkCapacity)
        {
            return 0;
        }
        var base = 16 + slotIdx * v.slotStrideI32;
        if (v.load(base + 0) !== 2)
        {
            return 0;
        }
        if (v.load(base + 4) !== 0)
        {
            return 0;
        }
        var repByteOff = 64 + slotIdx * v.slotStride + 32 + v.chunkCapacity;
        var ptr = head >>> 0;
        v.u8.set(HEAPU8.subarray(ptr, ptr + headLen), repByteOff);
        if (bodyLen > 0) {
            ptr = body >>> 0;
            v.u8.set(HEAPU8.subarray(ptr, ptr + bodyLen), repByteOff + headLen);
        }
        v.store(base + 5, n | 0);
        v.store(base + 4, 1);
        v.notifyReply(slotIdx);
        return 1;
    });

    /** 阻塞等待回复槽空闲（repSequence 从 1 变为 0），用于大包 >chunkCapacity 分片零空转发送 */
    EM_JS(int32_t, jsWasmSabWaitReplyWritable, (int32_t slotIdx, uint32_t timeoutMs), {
        var v = globalThis.__rapidlinkWasmSabView;
        if (!v || slotIdx < 0 || slotIdx >= v.maxClients)
        {
            return 0;
        }
        var base = 16 + slotIdx * v.slotStrideI32;
        if (v.load(base + 0) !== 2)
        {
            return 1;
        }
        if (v.load(base + 4) === 0)
        {
            return 1;
        }
        if (v.isShared && typeof Atomics.wait === "function")
        {
            try
            {
                Atomics.wait(v.i32, base + 4, 1, timeoutMs >>> 0);
                return 1;
            }
            catch (e)
            {
                return 0;
            }
        }
        return 0;
    });

    /**
     * Dekker 无丢失唤醒阻塞等待：监听所有槽位连接/断开/请求到达、待发回复槽变空闲及宿主关闭事件。
     * 返回 1 表示有活动且宿主存活；返回 0 表示宿主已关闭或不支持同步等待。
     */
    EM_JS(int32_t, jsWasmSabWaitForWake, (uint32_t pendingMask), {
        var v = globalThis.__rapidlinkWasmSabView;
        if (!v || v.load(6) !== 0)
        {
            return 0;
        }

        function hasAnyActivity()
        {
            if (v.load(6) !== 0)
            {
                return true;
            }
            for (var i = 0; i < v.maxClients; ++i)
            {
                var base = 16 + i * v.slotStrideI32;
                var st = v.load(base + 0);
                if ((st === 1 && v.load(base + 1) !== 0) || st === 3)
                {
                    return true;
                }
                if (st === 2)
                {
                    if (v.load(base + 2) !== 0)
                    {
                        return true;
                    }
                    if (((pendingMask >>> i) & 1) !== 0 && v.load(base + 4) === 0)
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        if (hasAnyActivity())
        {
            return v.load(6) === 0 ? 1 : 0;
        }

        if (!v.isShared || typeof Atomics === "undefined" || typeof Atomics.wait !== "function")
        {
            return 0;
        }

        v.store(5, 1);
        var seenSeq = v.load(4);
        if (hasAnyActivity())
        {
            v.store(5, 0);
            return v.load(6) === 0 ? 1 : 0;
        }

        try
        {
            Atomics.wait(v.i32, 4, seenSeq);
        }
        catch (e)
        {
            v.store(5, 0);
            return 0;
        }
        v.store(5, 0);
        return v.load(6) === 0 ? 1 : 0;
    });

    EM_JS(int32_t, jsWasmSabSupportsSyncWait, (), {
        var v = globalThis.__rapidlinkWasmSabView;
        if (!v && !jsWasmSabEnsure())
        {
            return 0;
        }
        v = globalThis.__rapidlinkWasmSabView;
        return (v && v.isShared === true && typeof Atomics === "object" && typeof Atomics.wait === "function") ? 1 : 0;
    });
} // namespace
// clang-format on

namespace rapidlink
{
    bool FWasmSabHub::ensureAttached()
    {
        return jsWasmSabEnsure() != 0;
    }

    bool FWasmSabHub::supportsSyncWait()
    {
        return FWasmSabHub::ensureAttached() && jsWasmSabSupportsSyncWait() != 0;
    }

    int FWasmSabHub::virtualPort()
    {
        return ensureAttached() ? static_cast<int>(jsWasmSabHeaderLoad(9)) : 0;
    }

    uint32_t FWasmSabHub::maxClients()
    {
        return static_cast<uint32_t>(jsWasmSabHeaderLoad(2));
    }

    uint32_t FWasmSabHub::chunkCapacity()
    {
        const uint32_t cap = static_cast<uint32_t>(jsWasmSabHeaderLoad(3));
        return cap > kSharedMemoryChunkBytes ? kSharedMemoryChunkBytes : cap;
    }

    uint32_t FWasmSabHub::slotState(uint32_t slotIndex)
    {
        return static_cast<uint32_t>(jsWasmSabSlotLoad(static_cast<int32_t>(slotIndex), 0));
    }

    uint32_t FWasmSabHub::slotClientId(uint32_t slotIndex)
    {
        return static_cast<uint32_t>(jsWasmSabSlotLoad(static_cast<int32_t>(slotIndex), 1));
    }

    bool FWasmSabHub::tryOpenSlot(uint32_t slotIndex, uint32_t clientId)
    {
        return jsWasmSabTryOpenSlot(static_cast<int32_t>(slotIndex), clientId) != 0;
    }

    void FWasmSabHub::resetSlotToFree(uint32_t slotIndex)
    {
        jsWasmSabResetSlotToFree(static_cast<int32_t>(slotIndex));
    }

    bool FWasmSabHub::waitForWake(uint32_t pendingOutboundMask)
    {
        if (!ensureAttached())
        {
            return false;
        }
        return jsWasmSabWaitForWake(pendingOutboundMask) != 0;
    }

    FWasmSharedMemoryServer::FWasmSharedMemoryServer(uint32_t slotIndex)
        : m_slotIndex(slotIndex), m_chunkCapacity(0U), m_open(false)
    {
    }

    FWasmSharedMemoryServer::~FWasmSharedMemoryServer()
    {
        this->close();
    }

    bool FWasmSharedMemoryServer::listen(const uint32_t &clientId)
    {
        if (this->m_open || !FWasmSabHub::ensureAttached())
        {
            return false;
        }
        if (this->m_slotIndex >= FWasmSabHub::maxClients())
        {
            return false;
        }
        const uint32_t cap = FWasmSabHub::chunkCapacity();
        if (cap == 0U)
        {
            return false;
        }
        this->m_clientId = clientId;
        this->m_chunkCapacity = cap;
        this->m_dataBuffer.clear();
        this->m_open = true;
        return true;
    }

    bool FWasmSharedMemoryServer::hasReadableData() const
    {
        return this->isOpen() && jsWasmSabSlotLoad(static_cast<int32_t>(this->m_slotIndex), 2) != 0;
    }

    bool FWasmSharedMemoryServer::poll()
    {
        if (!this->hasReadableData())
        {
            return false;
        }
        const int32_t slot = static_cast<int32_t>(this->m_slotIndex);
        return this->consumeChunkInPlace(this->m_chunkCapacity, [slot](uint8_t *dst, uint32_t maxLen) -> int32_t {
            // 版本前缀也可能跨分片，由共享拆帧逻辑统一验证。
            return jsWasmSabReadRequest(slot, dst, maxLen);
        });
    }

    bool FWasmSharedMemoryServer::isOpen() const
    {
        return this->m_open && !this->m_faulted.load(std::memory_order_acquire) &&
               FWasmSabHub::slotState(this->m_slotIndex) == FWasmSabHub::kSlotStateOpen &&
               FWasmSabHub::slotClientId(this->m_slotIndex) == this->m_clientId;
    }

    void FWasmSharedMemoryServer::close()
    {
        if (!this->m_open)
        {
            return;
        }
        this->m_open = false;
        this->m_dataBuffer.clear();
        if (FWasmSabHub::ensureAttached() && FWasmSabHub::slotClientId(this->m_slotIndex) == this->m_clientId)
        {
            FWasmSabHub::resetSlotToFree(this->m_slotIndex);
        }
    }

    bool FWasmSharedMemoryServer::sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body,
                                                  uint32_t bodyLen)
    {
        if (!this->isOpen() || !head || !headLen || (bodyLen && !body) || headLen > this->m_chunkCapacity ||
            bodyLen > this->m_chunkCapacity - headLen)
        {
            return false;
        }
        return jsWasmSabWriteReply(static_cast<int32_t>(this->m_slotIndex), head, headLen, body, bodyLen) != 0;
    }

    uint32_t FWasmSharedMemoryServer::maxChunkBytes() const
    {
        return this->m_chunkCapacity > 0U ? this->m_chunkCapacity : kSharedMemoryChunkBytes;
    }

    bool FWasmSharedMemoryServer::waitForReplyWritable(uint32_t timeoutMs)
    {
        return this->m_open && jsWasmSabWaitReplyWritable(static_cast<int32_t>(this->m_slotIndex), timeoutMs) != 0;
    }
} // namespace rapidlink

#endif
