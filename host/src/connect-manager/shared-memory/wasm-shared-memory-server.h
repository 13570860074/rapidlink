#ifndef FWASM_SHARED_MEMORY_SERVER_H
#define FWASM_SHARED_MEMORY_SERVER_H

#ifdef __EMSCRIPTEN__

#include "shared-memory-server.h"
#include <cstdint>

namespace rapidlink
{

    /**
     * WebAssembly SharedArrayBuffer 多槽共享内存协调器。
     *
     * 与前端 `@rapidlink/client` 的 `WasmSabHub` 共享完全一致的二进制布局：
     * - Header (64 bytes, 16 x Int32):
     *   [0] magic (0x52504C57 "RPLW")
     *   [1] version (1)
     *   [2] maxClients (1..32)
     *   [3] chunkCapacity (<= kSharedMemoryChunkBytes)
     *   [4] wakeSeq (全局唤醒计数，Worker 在此 Atomics.wait)
     *   [5] wakeWaiting (0=活跃, 1=休眠门控)
     *   [6] hostClosed (0=运行中, 1=宿主已关闭)
     *   [7] replyWakeSeq (全局回复/槽位释放计数，主线程 Atomics.waitAsync)
     *   [8] lastClientId (客户端跨 Worker 原子分配，高水位)
     *   [9] virtualPort (宿主分配的虚拟端口，如 100001)
     * - Per-Client Slot[slotIdx]:
     *   slotCtrl (32 bytes, 8 x Int32):
     *     [0] state (0=Free, 1=Connecting, 2=Open, 3=Closing)
     *     [1] clientId
     *     [2] reqSequence (0=可写, 1=客户端已发布)
     *     [3] reqSize
     *     [4] repSequence (0=可写, 1=服务端已发布)
     *     [5] repSize
     *     [6] repNotifySeq (单槽回复计数，供 Worker 客户端 sendSync Atomics.wait)
     *     [7] repWaiting (0=未同步等待, 1=sendSync 休眠门控)
     *   reqData[chunkCapacity]
     *   repData[chunkCapacity]
     */
    class FWasmSabHub
    {
      public:
        static constexpr uint32_t kMagic = 0x52504C57U;
        static constexpr uint32_t kVersion = 1U;
        static constexpr uint32_t kMaxSupportedClients = 32U;
        static constexpr uint32_t kSlotStateFree = 0U;
        static constexpr uint32_t kSlotStateConnecting = 1U;
        static constexpr uint32_t kSlotStateOpen = 2U;
        static constexpr uint32_t kSlotStateClosing = 3U;

        /** 确保并检查是否已挂载有效的 SharedArrayBuffer（globalThis.__rapidlinkWasmSab） */
        static bool ensureAttached();

        /** 是否支持基于 SharedArrayBuffer + Atomics.wait 的同步阻塞等待 */
        static bool supportsSyncWait();

        /** 宿主分配的虚拟端口号 */
        static int virtualPort();

        /** 支持的最大并发客户端槽位数（1..32） */
        static uint32_t maxClients();

        /** 单槽最大分片字节数 */
        static uint32_t chunkCapacity();

        /** 读取指定槽位状态（Free/Connecting/Open/Closing） */
        static uint32_t slotState(uint32_t slotIndex);

        /** 读取指定槽位关联的 clientId */
        static uint32_t slotClientId(uint32_t slotIndex);

        /** 仅在槽位仍属于当前连接且处于 Connecting 时切换到 Open */
        static bool tryOpenSlot(uint32_t slotIndex, uint32_t clientId);

        /** 清理槽位为 Free 并重置序列位 */
        static void resetSlotToFree(uint32_t slotIndex);

        /**
         * 阻塞等待任意客户端连接、断开、请求到达或有待发消息的回复槽变为可写；
         * pendingOutboundMask 第 i 位为 1 表示槽位 i 存在待发消息；宿主关闭或不支持同步等待返回 false。
         */
        static bool waitForWake(uint32_t pendingOutboundMask = 0U);
    };

    /** Emscripten 单线程 WASM 共享内存服务端：直接读写独立 SharedArrayBuffer 槽位 */
    class FWasmSharedMemoryServer : public FSharedMemoryServer
    {
      public:
        explicit FWasmSharedMemoryServer(uint32_t slotIndex);
        ~FWasmSharedMemoryServer() override;

        FWasmSharedMemoryServer(const FWasmSharedMemoryServer &) = delete;
        FWasmSharedMemoryServer &operator=(const FWasmSharedMemoryServer &) = delete;

        bool listen(const uint32_t &clientId) override;
        bool poll() override;
        bool hasReadableData() const override;
        void setRequestWaiting(bool /*waiting*/) override {}
        bool waitForRequest() override { return false; }
        void wakeRequestWaiter() override {}
        bool isOpen() const override;
        void close() override;
        bool sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen) override;
        uint32_t maxChunkBytes() const override;
        bool waitForReplyWritable(uint32_t timeoutMs) override;

      private:
        uint32_t m_slotIndex;
        uint32_t m_clientId = 0U;
        uint32_t m_chunkCapacity;
        bool m_open;
    };
} // namespace rapidlink

#endif
#endif
