using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace RapidLink.RuntimeSdk
{
    public sealed class RuntimeHost : RuntimeEndpoint
    {
        protected override bool IsConnected(uint id) { return ClientInfo(id) != null; }
        private RuntimeHost(string path) : base(path, false) {}
        public static RuntimeHost Open(string path) { return new RuntimeHost(path); }

        /// <summary>启动运行时服务，通过 Windows 消息窗口接入初始化线程的消息循环。</summary>
        public bool Init(RuntimeInitOptions options = null)
        {
            return initInternal(options, false, null);
        }

        /// <summary>以【外部主循环托管模式】启动运行时服务（由宿主主线程调用 Poll() 排空）。</summary>
        public bool InitExternal(RuntimeInitOptions options = null, Action onWakeup = null)
        {
            return initInternal(options, true, onWakeup);
        }

        /// <summary>查询当前宿主的运行信息快照（未启动时返回 null）。</summary>
        public RuntimeHostInfo HostInfo()
        {
            if (m_module == IntPtr.Zero)
            {
                return null;
            }
            IntPtr infoPtr = IntPtr.Zero;
            if (m_hostInfo(out infoPtr) == 0 || infoPtr == IntPtr.Zero)
            {
                if (infoPtr != IntPtr.Zero)
                {
                    m_free(infoPtr);
                }
                return null;
            }
            try
            {
                FNativeHostInfo native = (FNativeHostInfo)Marshal.PtrToStructure(infoPtr, typeof(FNativeHostInfo));
                return fromNativeHostInfo(native);
            }
            finally
            {
                m_free(infoPtr);
            }
        }

        private static RuntimeClientInfo fromNativeClientInfo(FNativeClientInfo native)
        {
            byte[] metadata = new byte[(int)native.MetadataSize];
            if (native.MetadataSize != 0U && native.Metadata != IntPtr.Zero)
            {
                Marshal.Copy(native.Metadata, metadata, 0, metadata.Length);
            }
            return new RuntimeClientInfo(
                native.ClientId,
                native.ProcessId,
                native.EnvelopeProtoVersion,
                metadata);
        }

        /// <summary>查询指定客户端的身份快照（Opened 与 Closed 事件回调内均有效）。</summary>
        public RuntimeClientInfo ClientInfo(uint clientId)
        {
            if (m_module == IntPtr.Zero || clientId == 0U)
            {
                return null;
            }
            IntPtr infoPtr = IntPtr.Zero;
            if (m_clientInfo(clientId, out infoPtr) == 0 || infoPtr == IntPtr.Zero)
            {
                if (infoPtr != IntPtr.Zero)
                {
                    m_free(infoPtr);
                }
                return null;
            }
            try
            {
                FNativeClientInfo native = (FNativeClientInfo)Marshal.PtrToStructure(infoPtr, typeof(FNativeClientInfo));
                return fromNativeClientInfo(native);
            }
            finally
            {
                m_free(infoPtr);
            }
        }

        /// <summary>枚举当前所有在线已握手客户端身份列表。</summary>
        public List<RuntimeClientInfo> ListClients()
        {
            List<RuntimeClientInfo> result = new List<RuntimeClientInfo>();
            if (m_module == IntPtr.Zero)
            {
                return result;
            }
            IntPtr itemsPtr = IntPtr.Zero;
            uint count = 0U;
            if (m_listClients(out itemsPtr, out count) == 0)
            {
                return result;
            }
            try
            {
                if (itemsPtr != IntPtr.Zero && count != 0U)
                {
                    int itemSize = Marshal.SizeOf(typeof(FNativeClientInfo));
                    for (uint i = 0; i < count; ++i)
                    {
                        IntPtr itemPtr = new IntPtr(itemsPtr.ToInt64() + (long)i * itemSize);
                        FNativeClientInfo native = (FNativeClientInfo)Marshal.PtrToStructure(itemPtr, typeof(FNativeClientInfo));
                        result.Add(fromNativeClientInfo(native));
                    }
                }
                return result;
            }
            finally
            {
                if (itemsPtr != IntPtr.Zero)
                {
                    m_free(itemsPtr);
                }
            }
        }

        /// <summary>查询指定事件 flag 的当前活跃订阅数（flag=0 返回全部事件总数）。</summary>
        public uint EventCount(uint flag = 0)
        {
            return m_initialized ? m_eventCount(flag) : 0U;
        }

        /// <summary>查询指定事件 flag 的全部活跃事件订阅快照列表（flag=0 返回全部订阅）。</summary>
        public List<RuntimeEventItem> EventEnvelopes(uint flag = 0)
        {
            List<RuntimeEventItem> result = new List<RuntimeEventItem>();
            if (!m_initialized)
            {
                return result;
            }
            IntPtr itemsPtr = IntPtr.Zero;
            uint count = 0U;
            if (m_eventEnvelopes(flag, out itemsPtr, out count) == 0)
            {
                return result;
            }
            try
            {
                if (itemsPtr != IntPtr.Zero && count != 0U)
                {
                    int itemSize = Marshal.SizeOf(typeof(FNativeEventItem));
                    for (uint i = 0; i < count; ++i)
                    {
                        IntPtr itemPtr = new IntPtr(itemsPtr.ToInt64() + (long)i * itemSize);
                        FNativeEventItem nativeItem = (FNativeEventItem)Marshal.PtrToStructure(itemPtr, typeof(FNativeEventItem));
                        RuntimeEventItem managedItem = fromNativeEventItem(nativeItem);
                        if (managedItem != null)
                        {
                            result.Add(managedItem);
                        }
                    }
                }
                return result;
            }
            finally
            {
                if (itemsPtr != IntPtr.Zero)
                {
                    m_free(itemsPtr);
                }
            }
        }

    }
}
