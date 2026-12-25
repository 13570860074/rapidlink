using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;

namespace RapidLink.RuntimeSdk
{
    /// <summary>信封消息类型（对齐 runtime_message_type_t）。</summary>
    public enum RuntimeMessageType : ushort
    {
        /// <summary>普通请求。</summary>
        Request = 1,
        /// <summary>请求、流或事件回复。</summary>
        Response = 2,
        /// <summary>流式消息帧。</summary>
        Stream = 3,
        /// <summary>取消帧。</summary>
        Cancel = 4,
        /// <summary>事件订阅、退订或触发帧。</summary>
        Event = 5,
    }

    /// <summary>信封控制位掩码（对齐 runtime_envelope_ctrl_t）。</summary>
    [Flags]
    public enum RuntimeEnvelopeCtrl : ushort
    {
        /// <summary>无控制位。</summary>
        None = 0x0000,
        /// <summary>打开一条新流或新事件订阅。</summary>
        Open = 0x0001,
        /// <summary>结束当前流或退订事件。</summary>
        End = 0x0002,
        /// <summary>标记该帧期望对端返回 RESPONSE 回复。</summary>
        ExpectReply = 0x0004,
    }

    /// <summary>流消息阶段类型（对齐 runtime_stream_type_t）。</summary>
    public enum RuntimeStreamType : byte
    {
        /// <summary>发送普通流数据帧。</summary>
        Frame = 0,
        /// <summary>打开一条新流。</summary>
        Open = 1,
        /// <summary>结束当前流。</summary>
        End = 2,
    }

    /// <summary>主线程事件循环派发模式（对齐 runtime_dispatch_mode_t）。</summary>
    public enum RuntimeDispatchMode : uint
    {
        /// <summary>默认：接入平台原生主循环自动派发（Windows HWND_MESSAGE / macOS GCD）。</summary>
        Platform = 0,
        /// <summary>外部主循环托管：后台有任务时触发 OnWakeup，由宿主在主线程调用 Poll() 排空。</summary>
        External = 1,
        /// <summary>Runtime 自管主循环：主线程调用 Run() 阻塞运行，跨线程调用 Stop() 退出。</summary>
        Owned = 2,
    }

    /// <summary>运行时初始化配置（对齐 runtime_init_options_t）。</summary>
    public sealed class RuntimeInitOptions
    {
        /// <summary>主线程事件循环派发模式。</summary>
        public RuntimeDispatchMode DispatchMode = RuntimeDispatchMode.Platform;
        /// <summary>可选：宿主类型名（非空时在初始化阶段一并写入）。</summary>
        public string HostType;
        /// <summary>仅 External 模式使用：跨线程唤醒通知回调（须保证线程安全）。</summary>
        public Action OnWakeup;
        /// <summary>可选：初始宿主自定义元数据字节数组。</summary>
        public byte[] HostData;
    }

    /// <summary>本机在线宿主发现记录快照（对齐 runtime_host_info_t）。</summary>
    public sealed class RuntimeHostInfo
    {
        public int HostPort { get; private set; }
        public uint ProcessId { get; private set; }
        public uint EnvelopeProtoVersion { get; private set; }
        public string HostType { get; private set; }
        public byte[] HostData { get; private set; }

        public RuntimeHostInfo(
            int hostPort,
            uint processId,
            uint envelopeProtoVersion,
            string hostType,
            byte[] hostData)
        {
            HostPort = hostPort;
            ProcessId = processId;
            EnvelopeProtoVersion = envelopeProtoVersion;
            HostType = hostType ?? string.Empty;
            HostData = hostData ?? new byte[0];
        }
    }

    /// <summary>拥有 payload 的 32 字节对齐信封（单 id 模型）；线上编解码统一由底层 C Runtime 处理。</summary>
    public sealed class RuntimeEnvelope
    {
        private const uint HeaderSizeV1 = 32U;

        /// <summary>协议版本号。</summary>
        public uint Version = RuntimeHost.ProtocolVersion;
        /// <summary>消息类型（Request / Response / Stream / Cancel / Event）。</summary>
        public ushort Type = RuntimeHost.MessageRequest;
        /// <summary>控制位掩码。</summary>
        public RuntimeEnvelopeCtrl Ctrl = RuntimeEnvelopeCtrl.None;
        /// <summary>任务、流或事件订阅 ID。</summary>
        public ulong Id;
        /// <summary>流或事件帧序号（普通请求/回复填 0）。</summary>
        public ulong Seq;
        /// <summary>业务功能标识。</summary>
        public uint Flag;
        /// <summary>原始二进制业务载荷。</summary>
        public byte[] Payload = new byte[0];
        /// <summary>业务载荷字节长度。</summary>
        public uint PayloadLen { get { return Payload == null ? 0U : checked((uint)Payload.Length); } }

        /// <summary>获取头部长度（输入 0 返回当前协议版本的头部长度，不支持的版本返回 0）。</summary>
        public static uint HeaderSize(uint version = 0)
        {
            uint targetVersion = version == 0 ? RuntimeHost.ProtocolVersion : version;
            return targetVersion == RuntimeHost.ProtocolVersion ? HeaderSizeV1 : 0U;
        }
    }

    /// <summary>发送普通任务请求的参数（对齐 runtime_task_options_t）。</summary>
    public sealed class RuntimeTaskOptions
    {
        public uint ClientId { get; private set; }
        public uint Flag { get; private set; }
        public byte[] Payload { get; private set; }
        public uint PayloadLen { get { return (uint)Payload.Length; } }

        public RuntimeTaskOptions(uint clientId, uint flag, byte[] payload = null)
        {
            ClientId = clientId;
            Flag = flag;
            Payload = payload ?? new byte[0];
        }
    }

    /// <summary>发送流消息的参数（对齐 runtime_stream_options_t）。</summary>
    public sealed class RuntimeStreamOptions
    {
        public uint ClientId { get; private set; }
        public ulong TaskId { get; private set; }
        public uint Flag { get; private set; }
        public RuntimeStreamType Type { get; private set; }
        public byte[] Payload { get; private set; }
        public uint PayloadLen { get { return (uint)Payload.Length; } }

        public RuntimeStreamOptions(
            uint clientId,
            ulong taskId = 0,
            uint flag = 0,
            byte[] payload = null,
            RuntimeStreamType type = RuntimeStreamType.Frame)
        {
            ClientId = clientId;
            TaskId = taskId;
            Flag = flag;
            Type = type;
            Payload = payload ?? new byte[0];
        }
    }

    /// <summary>回复任务、流或事件消息的参数（对齐 runtime_reply_options_t）。</summary>
    public sealed class RuntimeReplyOptions
    {
        public uint ClientId { get; private set; }
        public ulong TaskId { get; private set; }
        public ulong Seq { get; private set; }
        public byte[] Payload { get; private set; }
        public uint PayloadLen { get { return (uint)Payload.Length; } }

        public RuntimeReplyOptions(uint clientId, ulong taskId, byte[] payload = null, ulong seq = 0)
        {
            ClientId = clientId;
            TaskId = taskId;
            Seq = seq;
            Payload = payload ?? new byte[0];
        }
    }

    /// <summary>取消任务或流的参数（对齐 runtime_cancel_options_t）。</summary>
    public sealed class RuntimeCancelOptions
    {
        public uint ClientId { get; private set; }
        public ulong TaskId { get; private set; }
        public byte[] Payload { get; private set; }
        public uint PayloadLen { get { return (uint)Payload.Length; } }

        public RuntimeCancelOptions(uint clientId, ulong taskId, byte[] payload = null)
        {
            ClientId = clientId;
            TaskId = taskId;
            Payload = payload ?? new byte[0];
        }
    }

    /// <summary>触发指定事件订阅的参数（对齐 runtime_event_options_t）。</summary>
    public sealed class RuntimeEventOptions
    {
        public uint ClientId { get; private set; }
        public ulong EventId { get; private set; }
        public byte[] Payload { get; private set; }
        public uint PayloadLen { get { return (uint)Payload.Length; } }

        public RuntimeEventOptions(uint clientId, ulong eventId, byte[] payload = null)
        {
            ClientId = clientId;
            EventId = eventId;
            Payload = payload ?? new byte[0];
        }
    }

    /// <summary>查询到的单个活跃事件订阅快照（对齐 runtime_event_item_t）。</summary>
    public sealed class RuntimeEventItem
    {
        public uint ClientId { get; private set; }
        public uint Version { get; private set; }
        public ushort Type { get; private set; }
        public RuntimeEnvelopeCtrl Ctrl { get; private set; }
        public ulong Id { get; private set; }
        public ulong Seq { get; private set; }
        public uint Flag { get; private set; }
        public byte[] Payload { get; private set; }
        public uint PayloadLen { get { return Payload == null ? 0U : checked((uint)Payload.Length); } }

        public RuntimeEventItem(
            uint clientId,
            uint version,
            ushort type,
            RuntimeEnvelopeCtrl ctrl,
            ulong id,
            ulong seq,
            uint flag,
            byte[] payload)
        {
            ClientId = clientId;
            Version = version;
            Type = type;
            Ctrl = ctrl;
            Id = id;
            Seq = seq;
            Flag = flag;
            Payload = payload ?? new byte[0];
        }
    }

    /// <summary>客户端连接打开或断开事件处理委托。</summary>
    public delegate void RuntimeClientHandler(uint clientId);

    /// <summary>客户端消息信封事件与单次异步回复处理委托。</summary>
    public delegate void RuntimeEnvelopeHandler(uint clientId, RuntimeEnvelope envelope);

    /// <summary>
    /// RapidLink Runtime Host C# 面向对象宿主绑定（与 C++ runtime::RuntimeHost / TypeScript RuntimeHost / Python RuntimeHost 统一）。
    /// </summary>
    public class RuntimeHost : IDisposable
    {
        public const uint AbiVersion = 1;
        public const uint ProtocolVersion = 1;
        public const ushort MessageRequest = (ushort)RuntimeMessageType.Request;
        public const ushort MessageResponse = (ushort)RuntimeMessageType.Response;
        public const ushort MessageStream = (ushort)RuntimeMessageType.Stream;
        public const ushort MessageCancel = (ushort)RuntimeMessageType.Cancel;
        public const ushort MessageEvent = (ushort)RuntimeMessageType.Event;

        // ==================== 本机 C ABI 互操作结构体（8 字节对齐） ====================

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeEnvelope
        {
            public uint Version;
            public ushort Type;
            public ushort Ctrl;
            public ulong Id;
            public ulong Seq;
            public uint Flag;
            public uint PayloadLen;
            public IntPtr Payload;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeTaskOptions
        {
            public uint ClientId;
            public uint Flag;
            public uint PayloadLen;
            public IntPtr Payload;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeStreamOptions
        {
            public uint ClientId;
            public ulong TaskId;
            public uint Flag;
            public byte Type;
            public uint PayloadLen;
            public IntPtr Payload;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeReplyOptions
        {
            public uint ClientId;
            public ulong TaskId;
            public ulong Seq;
            public uint PayloadLen;
            public IntPtr Payload;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeCancelOptions
        {
            public uint ClientId;
            public ulong TaskId;
            public uint PayloadLen;
            public IntPtr Payload;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeEventOptions
        {
            public uint ClientId;
            public ulong EventId;
            public uint PayloadLen;
            public IntPtr Payload;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeEventItem
        {
            public uint ClientId;
            public uint Version;
            public ushort Type;
            public ushort Ctrl;
            public ulong Id;
            public ulong Seq;
            public uint Flag;
            public uint PayloadLen;
            public IntPtr Payload;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeInitOptions
        {
            public uint Size;
            public uint DispatchMode;
            public IntPtr HostType;
            public IntPtr OnWakeup;
            public IntPtr WakeupUserData;
            public IntPtr HostData;
            public uint HostDataLen;
            public uint Reserved;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeHostInfo
        {
            public int HostPort;
            public uint ProcessId;
            public uint EnvelopeProtoVersion;
            public uint HostDataLen;
            public IntPtr HostType;
            public IntPtr HostData;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeCallbacks
        {
            public uint Size;
            public IntPtr UserData;
            public IntPtr OnOpen;
            public IntPtr OnClose;
            public IntPtr OnTask;
            public IntPtr OnStream;
            public IntPtr OnEvent;
            public IntPtr OnCancel;
            public IntPtr OnReply;
            public IntPtr OnDispose;
        }

        // ==================== 本机导出函数与非托管回调委托声明 ====================

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate uint FAbiVersionDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FInitDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FInitExDelegate(ref FNativeInitOptions options);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FDestroyDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FPollDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FRunDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FStopDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FIsInSyncWaitDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FWakeupCallbackDelegate(IntPtr userData);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate uint FGetVersionDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FSetHostTypeDelegate(IntPtr hostType);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FSetHostDataDelegate(IntPtr data, uint dataLen);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int FGetBoundPortDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FListHostsDelegate(out IntPtr outHosts, out uint outCount);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate uint FOnDelegate(ref FNativeCallbacks callbacks);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FOffDelegate(uint listenerId);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate uint FEventCountDelegate(uint flag);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FEventEnvelopesDelegate(uint flag, out IntPtr outItems, out uint outCount);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FEventDelegate(ref FNativeEventOptions options);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FAsyncEventDelegate(ref FNativeEventOptions options, ref IntPtr callback, IntPtr userData);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FSyncEventDelegate(ref FNativeEventOptions options, out IntPtr outReply);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FClientCallbackDelegate(IntPtr userData, uint clientId);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate ulong FNextIdDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate ulong FAddTaskDelegate(ref FNativeTaskOptions options);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FAsyncTaskDelegate(ref FNativeTaskOptions options, ref IntPtr callback, IntPtr userData);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FWaitTaskDelegate(ref FNativeTaskOptions options, out IntPtr outReply);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate ulong FAddStreamDelegate(ref FNativeStreamOptions options);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FAsyncStreamDelegate(ref FNativeStreamOptions options, ref IntPtr callback, IntPtr userData);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FWaitStreamDelegate(ref FNativeStreamOptions options, out IntPtr outReply);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FFreeDelegate(IntPtr ptr);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FAddReplyDelegate(ref FNativeReplyOptions options);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FCancelDelegate(ref FNativeCancelOptions options);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FTaskCallbackDelegate(IntPtr userData, uint clientId, IntPtr envelope);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr LoadLibraryW(string fileName);
        [DllImport("kernel32.dll", CharSet = CharSet.Ansi, SetLastError = true)]
        private static extern IntPtr GetProcAddress(IntPtr module, string name);
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool FreeLibrary(IntPtr module);

        /// <summary>单次异步请求回调持有项（收到回复或取消后立即释放 GCHandle）。</summary>
        private sealed class FAsyncCallbackRegistration
        {
            public RuntimeEnvelopeHandler Callback;
            public GCHandle Handle;
        }

        private IntPtr m_module;
        private FAbiVersionDelegate m_abiVersion;
        private FInitDelegate m_init;
        private FInitExDelegate m_initEx;
        private FDestroyDelegate m_destroy;
        private FPollDelegate m_poll;
        private FRunDelegate m_run;
        private FStopDelegate m_stop;
        private FIsInSyncWaitDelegate m_isInSyncWait;
        private FWakeupCallbackDelegate m_wakeupTrampoline;
        private volatile Action m_wakeupAction;
        private FGetVersionDelegate m_envelopeVersion;
        private FSetHostTypeDelegate m_setHostType;
        private FSetHostDataDelegate m_setHostData;
        private FGetBoundPortDelegate m_getBoundPort;
        private FListHostsDelegate m_listHosts;
        private FOnDelegate m_on;
        private FOffDelegate m_off;
        private FEventCountDelegate m_eventCount;
        private FEventEnvelopesDelegate m_eventEnvelopes;
        private FEventDelegate m_event;
        private FAsyncEventDelegate m_eventAsync;
        private FSyncEventDelegate m_eventSync;
        private FNextIdDelegate m_nextTaskId;
        private FAddTaskDelegate m_task;
        private FAsyncTaskDelegate m_taskAsync;
        private FWaitTaskDelegate m_taskSync;
        private FAddStreamDelegate m_stream;
        private FAsyncStreamDelegate m_streamAsync;
        private FWaitStreamDelegate m_streamSync;
        private FFreeDelegate m_free;
        private FAddReplyDelegate m_reply;
        private FCancelDelegate m_cancel;
        private FClientCallbackDelegate m_onOpenCb;
        private FClientCallbackDelegate m_onCloseCb;
        private FTaskCallbackDelegate m_onTaskCb;
        private FTaskCallbackDelegate m_onStreamCb;
        private FTaskCallbackDelegate m_onEventCb;
        private FTaskCallbackDelegate m_onCancelCb;
        private FTaskCallbackDelegate m_onReplyCb;
        private FTaskCallbackDelegate m_asyncCallback;
        private uint m_nativeListenerId;
        private readonly List<FAsyncCallbackRegistration> m_asyncCallbacks = new List<FAsyncCallbackRegistration>();
        private bool m_initialized;

        protected RuntimeHost() { }

        /// <summary>按绝对路径加载 Runtime DLL，解析全部 30 个 C ABI 导出符号并校验 ABI 版本。</summary>
        public static RuntimeHost Open(string absolutePath)
        {
            RuntimeHost host = new RuntimeHost();
            host.loadModule(absolutePath);
            return host;
        }

        internal void loadModule(string absolutePath)
        {
            if (string.IsNullOrEmpty(absolutePath))
            {
                throw new ArgumentNullException("absolutePath");
            }
            m_module = LoadLibraryW(absolutePath);
            if (m_module == IntPtr.Zero)
            {
                throw new InvalidOperationException("Cannot load Runtime: " + absolutePath);
            }
            try
            {
                m_abiVersion = load<FAbiVersionDelegate>("runtime_abi_version");
                if (m_abiVersion() != AbiVersion)
                {
                    throw new InvalidOperationException("Runtime ABI version mismatch");
                }
                m_init = load<FInitDelegate>("runtime_init");
                m_initEx = load<FInitExDelegate>("runtime_init_ex");
                m_destroy = load<FDestroyDelegate>("runtime_destroy");
                m_poll = load<FPollDelegate>("runtime_poll");
                m_run = load<FRunDelegate>("runtime_run");
                m_stop = load<FStopDelegate>("runtime_stop");
                m_isInSyncWait = load<FIsInSyncWaitDelegate>("runtime_is_in_sync_wait");
                m_envelopeVersion = load<FGetVersionDelegate>("runtime_envelope_version");
                m_setHostType = load<FSetHostTypeDelegate>("runtime_set_host_type");
                m_setHostData = load<FSetHostDataDelegate>("runtime_set_host_data");
                m_getBoundPort = load<FGetBoundPortDelegate>("runtime_get_bound_port");
                m_listHosts = load<FListHostsDelegate>("runtime_list_hosts");
                m_on = load<FOnDelegate>("runtime_on");
                m_off = load<FOffDelegate>("runtime_off");
                m_eventCount = load<FEventCountDelegate>("runtime_event_count");
                m_eventEnvelopes = load<FEventEnvelopesDelegate>("runtime_event_envelopes");
                m_event = load<FEventDelegate>("runtime_event");
                m_eventAsync = load<FAsyncEventDelegate>("runtime_async_event");
                m_eventSync = load<FSyncEventDelegate>("runtime_sync_event");
                m_nextTaskId = load<FNextIdDelegate>("runtime_next_task_id");
                m_task = load<FAddTaskDelegate>("runtime_task");
                m_taskAsync = load<FAsyncTaskDelegate>("runtime_async_task");
                m_taskSync = load<FWaitTaskDelegate>("runtime_sync_task");
                m_stream = load<FAddStreamDelegate>("runtime_stream");
                m_streamAsync = load<FAsyncStreamDelegate>("runtime_async_stream");
                m_streamSync = load<FWaitStreamDelegate>("runtime_sync_stream");
                m_free = load<FFreeDelegate>("runtime_free");
                m_reply = load<FAddReplyDelegate>("runtime_reply");
                m_cancel = load<FCancelDelegate>("runtime_cancel");
            }
            catch
            {
                FreeLibrary(m_module);
                m_module = IntPtr.Zero;
                throw;
            }
        }

        /// <summary>当前 Runtime 动态库是否已成功加载。</summary>
        public bool IsLoaded { get { return m_module != IntPtr.Zero; } }
        /// <summary>获取动态库导出的 C ABI 版本号。</summary>
        public uint GetAbiVersion() { return m_abiVersion(); }
        /// <summary>获取通信协议版本号。</summary>
        public uint EnvelopeVersion() { return m_envelopeVersion(); }
        /// <summary>查询当前宿主已绑定的业务监听端口（未启动时返回 0）。</summary>
        public int BoundPort() { return m_module != IntPtr.Zero ? m_getBoundPort() : 0; }
        /// <summary>查询当前主线程是否正在执行同步阻塞等待（TaskSync / StreamSync / EventSync）。</summary>
        public bool IsInSyncWait() { return m_initialized && m_isInSyncWait() != 0; }
        /// <summary>分配下一个偶数任务或流 ID。</summary>
        public ulong NextTaskId() { return m_nextTaskId(); }

        private static IntPtr allocUtf8Z(string value)
        {
            if (value == null)
            {
                return IntPtr.Zero;
            }
            byte[] bytes = Encoding.UTF8.GetBytes(value + "\0");
            IntPtr ptr = Marshal.AllocHGlobal(bytes.Length);
            Marshal.Copy(bytes, 0, ptr, bytes.Length);
            return ptr;
        }

        private static string readUtf8Z(IntPtr ptr)
        {
            if (ptr == IntPtr.Zero)
            {
                return string.Empty;
            }
            int len = 0;
            while (Marshal.ReadByte(ptr, len) != 0)
            {
                ++len;
            }
            if (len == 0)
            {
                return string.Empty;
            }
            byte[] bytes = new byte[len];
            Marshal.Copy(ptr, bytes, 0, len);
            return Encoding.UTF8.GetString(bytes);
        }

        /// <summary>设置宿主类型标识名称（UTF-8）。</summary>
        public bool SetHostType(string hostType)
        {
            if (string.IsNullOrEmpty(hostType))
            {
                return false;
            }
            IntPtr value = allocUtf8Z(hostType);
            try
            {
                return m_setHostType(value) != 0;
            }
            finally
            {
                Marshal.FreeHGlobal(value);
            }
        }

        /// <summary>设置或更新宿主自定义元数据（null 或空数组清空，最大 256 KB）。</summary>
        public bool SetHostData(byte[] hostData)
        {
            if (hostData == null || hostData.Length == 0)
            {
                return m_setHostData(IntPtr.Zero, 0U) != 0;
            }
            GCHandle handle = GCHandle.Alloc(hostData, GCHandleType.Pinned);
            try
            {
                return m_setHostData(handle.AddrOfPinnedObject(), (uint)hostData.Length) != 0;
            }
            finally
            {
                handle.Free();
            }
        }

        /// <summary>按 UTF-8 字符串设置或更新宿主自定义元数据。</summary>
        public bool SetHostData(string utf8Text)
        {
            if (string.IsNullOrEmpty(utf8Text))
            {
                return m_setHostData(IntPtr.Zero, 0U) != 0;
            }
            return SetHostData(Encoding.UTF8.GetBytes(utf8Text));
        }

        /// <summary>枚举本机所有在线宿主列表。</summary>
        public List<RuntimeHostInfo> ListHosts()
        {
            List<RuntimeHostInfo> result = new List<RuntimeHostInfo>();
            if (m_module == IntPtr.Zero)
            {
                return result;
            }
            IntPtr itemsPtr = IntPtr.Zero;
            uint count = 0U;
            if (m_listHosts(out itemsPtr, out count) == 0)
            {
                return result;
            }
            try
            {
                if (itemsPtr != IntPtr.Zero && count != 0U)
                {
                    int itemSize = Marshal.SizeOf(typeof(FNativeHostInfo));
                    for (uint i = 0; i < count; ++i)
                    {
                        IntPtr itemPtr = new IntPtr(itemsPtr.ToInt64() + (long)i * itemSize);
                        FNativeHostInfo native = (FNativeHostInfo)Marshal.PtrToStructure(itemPtr, typeof(FNativeHostInfo));
                        byte[] hostData = new byte[(int)native.HostDataLen];
                        if (native.HostDataLen != 0U && native.HostData != IntPtr.Zero)
                        {
                            Marshal.Copy(native.HostData, hostData, 0, hostData.Length);
                        }
                        result.Add(new RuntimeHostInfo(
                            native.HostPort,
                            native.ProcessId,
                            native.EnvelopeProtoVersion,
                            readUtf8Z(native.HostType),
                            hostData));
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

        // ==================== 入站事件（Destroy 时自动清空全部订阅） ====================

        /// <summary>客户端连接已建立。</summary>
        public event RuntimeClientHandler Opened;
        /// <summary>客户端连接已断开。</summary>
        public event RuntimeClientHandler Closed;
        /// <summary>收到客户端发来的普通任务请求。</summary>
        public event RuntimeEnvelopeHandler TaskReceived;
        /// <summary>收到客户端发来的流消息帧。</summary>
        public event RuntimeEnvelopeHandler StreamReceived;
        /// <summary>收到客户端事件订阅/退订/断连消息（Ctrl=Open 为订阅，Ctrl=End 为退订或断连）。</summary>
        public event RuntimeEnvelopeHandler EventReceived;
        /// <summary>收到未被同步/异步等待消费的取消帧。</summary>
        public event RuntimeEnvelopeHandler CancelReceived;
        /// <summary>收到未指定专属回调的兜底回复消息。</summary>
        public event RuntimeEnvelopeHandler ReplyReceived;

        private bool ensureNativeListener()
        {
            if (m_module == IntPtr.Zero)
            {
                return false;
            }
            if (m_nativeListenerId != 0U)
            {
                return true;
            }
            if (m_onOpenCb == null)
            {
                m_onOpenCb = onRuntimeOpen;
            }
            if (m_onCloseCb == null)
            {
                m_onCloseCb = onRuntimeClose;
            }
            if (m_onTaskCb == null)
            {
                m_onTaskCb = onRuntimeTask;
            }
            if (m_onStreamCb == null)
            {
                m_onStreamCb = onRuntimeStream;
            }
            if (m_onEventCb == null)
            {
                m_onEventCb = onRuntimeEvent;
            }
            if (m_onCancelCb == null)
            {
                m_onCancelCb = onRuntimeCancel;
            }
            if (m_onReplyCb == null)
            {
                m_onReplyCb = onRuntimeReply;
            }

            FNativeCallbacks native = new FNativeCallbacks();
            native.Size = (uint)Marshal.SizeOf(typeof(FNativeCallbacks));
            native.UserData = IntPtr.Zero;
            native.OnOpen = Marshal.GetFunctionPointerForDelegate(m_onOpenCb);
            native.OnClose = Marshal.GetFunctionPointerForDelegate(m_onCloseCb);
            native.OnTask = Marshal.GetFunctionPointerForDelegate(m_onTaskCb);
            native.OnStream = Marshal.GetFunctionPointerForDelegate(m_onStreamCb);
            native.OnEvent = Marshal.GetFunctionPointerForDelegate(m_onEventCb);
            native.OnCancel = Marshal.GetFunctionPointerForDelegate(m_onCancelCb);
            native.OnReply = Marshal.GetFunctionPointerForDelegate(m_onReplyCb);
            native.OnDispose = IntPtr.Zero;

            m_nativeListenerId = m_on(ref native);
            return m_nativeListenerId != 0U;
        }

        private void unregisterNativeListener()
        {
            if (m_nativeListenerId != 0U && m_module != IntPtr.Zero && m_off != null)
            {
                m_off(m_nativeListenerId);
            }
            m_nativeListenerId = 0U;
        }

        private void clearEventSubscribers()
        {
            Opened = null;
            Closed = null;
            TaskReceived = null;
            StreamReceived = null;
            EventReceived = null;
            CancelReceived = null;
            ReplyReceived = null;
        }

        // ==================== 生命周期与事件循环 ====================

        private void onNativeWakeup(IntPtr _)
        {
            Action cb = m_wakeupAction;
            if (cb != null)
            {
                try
                {
                    cb();
                }
                catch
                {
                }
            }
        }

        /// <summary>启动运行时服务（options 为 null 时默认使用 Platform 派发模式）。</summary>
        public bool Init(RuntimeInitOptions options = null)
        {
            bool wasInitialized = m_initialized;
            if (!ensureNativeListener())
            {
                return false;
            }
            if (options == null)
            {
                try
                {
                    bool ok = m_init() != 0;
                    if (ok)
                    {
                        m_initialized = true;
                    }
                    else if (!wasInitialized)
                    {
                        unregisterNativeListener();
                    }
                    return ok;
                }
                catch
                {
                    if (!wasInitialized)
                    {
                        unregisterNativeListener();
                    }
                    throw;
                }
            }

            IntPtr hostTypePtr = IntPtr.Zero;
            GCHandle hostDataHandle = default(GCHandle);
            Action prevWakeupAction = m_wakeupAction;
            try
            {
                FNativeInitOptions native = new FNativeInitOptions();
                native.Size = (uint)Marshal.SizeOf(typeof(FNativeInitOptions));
                native.DispatchMode = (uint)options.DispatchMode;
                if (!string.IsNullOrEmpty(options.HostType))
                {
                    hostTypePtr = allocUtf8Z(options.HostType);
                    native.HostType = hostTypePtr;
                }
                if (options.HostData != null && options.HostData.Length > 0)
                {
                    hostDataHandle = GCHandle.Alloc(options.HostData, GCHandleType.Pinned);
                    native.HostData = hostDataHandle.AddrOfPinnedObject();
                    native.HostDataLen = (uint)options.HostData.Length;
                }
                if (options.DispatchMode == RuntimeDispatchMode.External && options.OnWakeup != null)
                {
                    /** 始终复用与实例同生命周期的固定非托管跳板，杜绝重复 Init 时旧委托被 GC 回收导致本机悬空调用 */
                    if (m_wakeupTrampoline == null)
                    {
                        m_wakeupTrampoline = onNativeWakeup;
                    }
                    m_wakeupAction = options.OnWakeup;
                    native.OnWakeup = Marshal.GetFunctionPointerForDelegate(m_wakeupTrampoline);
                }
                bool ok = m_initEx(ref native) != 0;
                if (ok)
                {
                    m_initialized = true;
                }
                else
                {
                    m_wakeupAction = prevWakeupAction;
                    if (!wasInitialized)
                    {
                        unregisterNativeListener();
                    }
                }
                return ok;
            }
            catch
            {
                m_wakeupAction = prevWakeupAction;
                if (!wasInitialized)
                {
                    unregisterNativeListener();
                }
                throw;
            }
            finally
            {
                if (hostDataHandle.IsAllocated)
                {
                    hostDataHandle.Free();
                }
                if (hostTypePtr != IntPtr.Zero)
                {
                    Marshal.FreeHGlobal(hostTypePtr);
                }
            }
        }

        /// <summary>按指定配置启动运行时服务（等价于 Init(options)，保留向后兼容）。</summary>
        public bool InitEx(RuntimeInitOptions options)
        {
            return Init(options);
        }

        /// <summary>【External 模式】在主线程非阻塞排空一次就绪事件，有活动返回 true。</summary>
        public bool Poll()
        {
            return m_initialized && m_poll() != 0;
        }

        /// <summary>【Owned 模式】在主线程运行阻塞事件循环，直至调用 Stop() 或 Destroy()。</summary>
        public bool Run()
        {
            return m_initialized && m_run() != 0;
        }

        /// <summary>【Owned 模式】跨线程请求退出 Run() 并立即唤醒主线程。</summary>
        public void Stop()
        {
            if (m_module != IntPtr.Zero && m_stop != null)
            {
                m_stop();
            }
        }

        /// <summary>停止并销毁运行时服务，清空全部事件订阅并释放所有已固定的 GCHandle 回调句柄。</summary>
        public void Destroy()
        {
            if (m_module == IntPtr.Zero)
            {
                return;
            }
            m_destroy();
            m_initialized = false;
            m_wakeupAction = null;
            clearEventSubscribers();
            m_nativeListenerId = 0U;
            foreach (FAsyncCallbackRegistration registration in m_asyncCallbacks)
            {
                if (registration.Handle.IsAllocated)
                {
                    registration.Handle.Free();
                }
            }
            m_asyncCallbacks.Clear();
        }

        // ==================== Task（普通请求） ====================

        /// <summary>发送单向普通任务请求（不等待回复），成功返回非零任务 ID。</summary>
        public ulong Task(RuntimeTaskOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized)
            {
                return 0;
            }
            GCHandle handle = default(GCHandle);
            try
            {
                FNativeTaskOptions native = new FNativeTaskOptions();
                native.ClientId = options.ClientId;
                native.Flag = options.Flag;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    handle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = handle.AddrOfPinnedObject();
                }
                return m_task(ref native);
            }
            finally
            {
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
            }
        }

        /// <summary>异步发送普通任务请求并返回可 await 的 Task（失败、取消或断连时解析为 null，对齐 TS taskAsync）。</summary>
        public Task<RuntimeEnvelope> TaskAsync(RuntimeTaskOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            TaskCompletionSource<RuntimeEnvelope> tcs = new TaskCompletionSource<RuntimeEnvelope>();
            bool submitted = TaskAsync(options, delegate(uint _, RuntimeEnvelope reply)
            {
                tcs.TrySetResult(reply);
            });
            if (!submitted)
            {
                tcs.TrySetResult(null);
            }
            return tcs.Task;
        }

        /// <summary>异步发送普通任务请求，通过 callback 接收回复（取消或断连时 envelope 为 null）。</summary>
        public bool TaskAsync(RuntimeTaskOptions options, RuntimeEnvelopeHandler callback)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized)
            {
                return false;
            }
            GCHandle payloadHandle = default(GCHandle);
            FAsyncCallbackRegistration registration = null;
            try
            {
                FNativeTaskOptions native = new FNativeTaskOptions();
                native.ClientId = options.ClientId;
                native.Flag = options.Flag;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    payloadHandle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = payloadHandle.AddrOfPinnedObject();
                }
                IntPtr nativeCallback = IntPtr.Zero;
                IntPtr nativeUserData = IntPtr.Zero;
                if (callback != null)
                {
                    registration = allocateAsyncRegistration(callback, out nativeCallback);
                    nativeUserData = GCHandle.ToIntPtr(registration.Handle);
                }
                bool success = m_taskAsync(ref native, ref nativeCallback, nativeUserData) != 0;
                if (!success && registration != null)
                {
                    releaseAsyncRegistration(registration);
                }
                return success;
            }
            catch
            {
                if (registration != null)
                {
                    releaseAsyncRegistration(registration);
                }
                throw;
            }
            finally
            {
                if (payloadHandle.IsAllocated)
                {
                    payloadHandle.Free();
                }
            }
        }

        /// <summary>同步阻塞发送普通任务请求并等待回复（仅主线程调用，自动释放非托管回复内存）。</summary>
        public RuntimeEnvelope TaskSync(RuntimeTaskOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized)
            {
                return null;
            }
            GCHandle handle = default(GCHandle);
            IntPtr replyPtr = IntPtr.Zero;
            try
            {
                FNativeTaskOptions native = new FNativeTaskOptions();
                native.ClientId = options.ClientId;
                native.Flag = options.Flag;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    handle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = handle.AddrOfPinnedObject();
                }
                if (m_taskSync(ref native, out replyPtr) == 0 || replyPtr == IntPtr.Zero)
                {
                    return null;
                }
                return decodeEnvelopePtr(replyPtr);
            }
            finally
            {
                if (replyPtr != IntPtr.Zero)
                {
                    m_free(replyPtr);
                }
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
            }
        }

        // ==================== Stream（流式消息） ====================

        /// <summary>发送单向流消息帧（不等待回复），成功返回非零流 ID。</summary>
        public ulong Stream(RuntimeStreamOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized)
            {
                return 0;
            }
            GCHandle handle = default(GCHandle);
            try
            {
                FNativeStreamOptions native = new FNativeStreamOptions();
                native.ClientId = options.ClientId;
                native.TaskId = options.TaskId;
                native.Flag = options.Flag;
                native.Type = (byte)options.Type;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    handle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = handle.AddrOfPinnedObject();
                }
                return m_stream(ref native);
            }
            finally
            {
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
            }
        }

        /// <summary>异步发送流消息帧并返回可 await 的 Task（失败、取消或断连时解析为 null，对齐 TS streamAsync）。</summary>
        public Task<RuntimeEnvelope> StreamAsync(RuntimeStreamOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            TaskCompletionSource<RuntimeEnvelope> tcs = new TaskCompletionSource<RuntimeEnvelope>();
            bool submitted = StreamAsync(options, delegate(uint _, RuntimeEnvelope reply)
            {
                tcs.TrySetResult(reply);
            });
            if (!submitted)
            {
                tcs.TrySetResult(null);
            }
            return tcs.Task;
        }

        /// <summary>异步发送流消息帧，通过 callback 接收该帧回复。</summary>
        public bool StreamAsync(RuntimeStreamOptions options, RuntimeEnvelopeHandler callback)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized)
            {
                return false;
            }
            GCHandle payloadHandle = default(GCHandle);
            FAsyncCallbackRegistration registration = null;
            try
            {
                FNativeStreamOptions native = new FNativeStreamOptions();
                native.ClientId = options.ClientId;
                native.TaskId = options.TaskId;
                native.Flag = options.Flag;
                native.Type = (byte)options.Type;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    payloadHandle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = payloadHandle.AddrOfPinnedObject();
                }
                IntPtr nativeCallback = IntPtr.Zero;
                IntPtr nativeUserData = IntPtr.Zero;
                if (callback != null)
                {
                    registration = allocateAsyncRegistration(callback, out nativeCallback);
                    nativeUserData = GCHandle.ToIntPtr(registration.Handle);
                }
                bool success = m_streamAsync(ref native, ref nativeCallback, nativeUserData) != 0;
                if (!success && registration != null)
                {
                    releaseAsyncRegistration(registration);
                }
                return success;
            }
            catch
            {
                if (registration != null)
                {
                    releaseAsyncRegistration(registration);
                }
                throw;
            }
            finally
            {
                if (payloadHandle.IsAllocated)
                {
                    payloadHandle.Free();
                }
            }
        }

        /// <summary>同步阻塞发送流消息帧并等待回复（仅主线程调用，自动释放非托管回复内存）。</summary>
        public RuntimeEnvelope StreamSync(RuntimeStreamOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized)
            {
                return null;
            }
            GCHandle handle = default(GCHandle);
            IntPtr replyPtr = IntPtr.Zero;
            try
            {
                FNativeStreamOptions native = new FNativeStreamOptions();
                native.ClientId = options.ClientId;
                native.TaskId = options.TaskId;
                native.Flag = options.Flag;
                native.Type = (byte)options.Type;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    handle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = handle.AddrOfPinnedObject();
                }
                if (m_streamSync(ref native, out replyPtr) == 0 || replyPtr == IntPtr.Zero)
                {
                    return null;
                }
                return decodeEnvelopePtr(replyPtr);
            }
            finally
            {
                if (replyPtr != IntPtr.Zero)
                {
                    m_free(replyPtr);
                }
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
            }
        }

        // ==================== Reply & Cancel ====================

        /// <summary>向客户端回复任务、流或事件消息。</summary>
        public bool Reply(RuntimeReplyOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized || options.TaskId == 0)
            {
                return false;
            }
            GCHandle handle = default(GCHandle);
            try
            {
                FNativeReplyOptions native = new FNativeReplyOptions();
                native.ClientId = options.ClientId;
                native.TaskId = options.TaskId;
                native.Seq = options.Seq;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    handle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = handle.AddrOfPinnedObject();
                }
                return m_reply(ref native) != 0;
            }
            finally
            {
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
            }
        }

        /// <summary>取消指定客户端正在进行的任务或流。</summary>
        public bool Cancel(RuntimeCancelOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized || options.TaskId == 0)
            {
                return false;
            }
            GCHandle handle = default(GCHandle);
            try
            {
                FNativeCancelOptions native = new FNativeCancelOptions();
                native.ClientId = options.ClientId;
                native.TaskId = options.TaskId;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    handle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = handle.AddrOfPinnedObject();
                }
                return m_cancel(ref native) != 0;
            }
            finally
            {
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
            }
        }

        // ==================== Event（事件订阅与触发） ====================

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

        /// <summary>单向触发指定事件订阅（不等待回复）。</summary>
        public bool Event(RuntimeEventOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized || options.ClientId == 0 || options.EventId == 0)
            {
                return false;
            }
            GCHandle handle = default(GCHandle);
            try
            {
                FNativeEventOptions native = new FNativeEventOptions();
                native.ClientId = options.ClientId;
                native.EventId = options.EventId;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    handle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = handle.AddrOfPinnedObject();
                }
                return m_event(ref native) != 0;
            }
            finally
            {
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
            }
        }

        /// <summary>异步触发指定事件订阅并返回可 await 的 Task（失败、取消或断连时解析为 null，对齐 TS eventAsync）。</summary>
        public Task<RuntimeEnvelope> EventAsync(RuntimeEventOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            TaskCompletionSource<RuntimeEnvelope> tcs = new TaskCompletionSource<RuntimeEnvelope>();
            bool submitted = EventAsync(options, delegate(uint _, RuntimeEnvelope reply)
            {
                tcs.TrySetResult(reply);
            });
            if (!submitted)
            {
                tcs.TrySetResult(null);
            }
            return tcs.Task;
        }

        /// <summary>异步触发指定事件订阅，通过 callback 接收回复。</summary>
        public bool EventAsync(RuntimeEventOptions options, RuntimeEnvelopeHandler callback)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized || options.ClientId == 0 || options.EventId == 0)
            {
                return false;
            }
            GCHandle payloadHandle = default(GCHandle);
            FAsyncCallbackRegistration registration = null;
            try
            {
                FNativeEventOptions native = new FNativeEventOptions();
                native.ClientId = options.ClientId;
                native.EventId = options.EventId;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    payloadHandle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = payloadHandle.AddrOfPinnedObject();
                }
                IntPtr nativeCallback = IntPtr.Zero;
                IntPtr nativeUserData = IntPtr.Zero;
                if (callback != null)
                {
                    registration = allocateAsyncRegistration(callback, out nativeCallback);
                    nativeUserData = GCHandle.ToIntPtr(registration.Handle);
                }
                bool success = m_eventAsync(ref native, ref nativeCallback, nativeUserData) != 0;
                if (!success && registration != null)
                {
                    releaseAsyncRegistration(registration);
                }
                return success;
            }
            catch
            {
                if (registration != null)
                {
                    releaseAsyncRegistration(registration);
                }
                throw;
            }
            finally
            {
                if (payloadHandle.IsAllocated)
                {
                    payloadHandle.Free();
                }
            }
        }

        /// <summary>同步触发指定事件订阅并在主线程阻塞等待回复（自动释放非托管回复内存）。</summary>
        public RuntimeEnvelope EventSync(RuntimeEventOptions options)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized || options.ClientId == 0 || options.EventId == 0)
            {
                return null;
            }
            GCHandle handle = default(GCHandle);
            IntPtr replyPtr = IntPtr.Zero;
            try
            {
                FNativeEventOptions native = new FNativeEventOptions();
                native.ClientId = options.ClientId;
                native.EventId = options.EventId;
                native.PayloadLen = options.PayloadLen;
                if (native.PayloadLen != 0)
                {
                    handle = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
                    native.Payload = handle.AddrOfPinnedObject();
                }
                if (m_eventSync(ref native, out replyPtr) == 0 || replyPtr == IntPtr.Zero)
                {
                    return null;
                }
                return decodeEnvelopePtr(replyPtr);
            }
            finally
            {
                if (replyPtr != IntPtr.Zero)
                {
                    m_free(replyPtr);
                }
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
            }
        }

        /// <summary>销毁运行时并卸载动态库。</summary>
        public void Close()
        {
            if (m_module == IntPtr.Zero)
            {
                return;
            }
            Destroy();
            m_wakeupTrampoline = null;
            m_onOpenCb = null;
            m_onCloseCb = null;
            m_onTaskCb = null;
            m_onStreamCb = null;
            m_onEventCb = null;
            m_onCancelCb = null;
            m_onReplyCb = null;
            m_asyncCallback = null;
            FreeLibrary(m_module);
            m_module = IntPtr.Zero;
        }

        /// <summary>释放资源（等价于 Close）。</summary>
        public void Dispose()
        {
            Close();
        }

        // ==================== 非托管封送与本机回调跳板 ====================

        private static RuntimeEnvelope fromNativeEnvelope(FNativeEnvelope native)
        {
            if (native.PayloadLen > int.MaxValue)
            {
                return null;
            }
            RuntimeEnvelope envelope = new RuntimeEnvelope();
            envelope.Version = native.Version;
            envelope.Type = native.Type;
            envelope.Ctrl = (RuntimeEnvelopeCtrl)native.Ctrl;
            envelope.Seq = native.Seq;
            envelope.Id = native.Id;
            envelope.Flag = native.Flag;
            envelope.Payload = new byte[(int)native.PayloadLen];
            if (native.PayloadLen != 0 && native.Payload != IntPtr.Zero)
            {
                Marshal.Copy(native.Payload, envelope.Payload, 0, envelope.Payload.Length);
            }
            return envelope;
        }

        private static RuntimeEventItem fromNativeEventItem(FNativeEventItem native)
        {
            if (native.PayloadLen > int.MaxValue)
            {
                return null;
            }
            byte[] payload = new byte[(int)native.PayloadLen];
            if (native.PayloadLen != 0 && native.Payload != IntPtr.Zero)
            {
                Marshal.Copy(native.Payload, payload, 0, payload.Length);
            }
            return new RuntimeEventItem(
                native.ClientId,
                native.Version,
                native.Type,
                (RuntimeEnvelopeCtrl)native.Ctrl,
                native.Id,
                native.Seq,
                native.Flag,
                payload);
        }

        private static RuntimeEnvelope decodeEnvelopePtr(IntPtr envelopePointer)
        {
            if (envelopePointer == IntPtr.Zero)
            {
                return null;
            }
            FNativeEnvelope native = (FNativeEnvelope)Marshal.PtrToStructure(envelopePointer, typeof(FNativeEnvelope));
            return fromNativeEnvelope(native);
        }

        private static void dispatchClient(RuntimeClientHandler handler, uint clientId)
        {
            if (handler == null)
            {
                return;
            }
            Delegate[] list = handler.GetInvocationList();
            for (int i = 0; i < list.Length; ++i)
            {
                try
                {
                    ((RuntimeClientHandler)list[i])(clientId);
                }
                catch
                {
                    /* 隔离单订阅者异常，避免中断其余订阅者或穿透回本机回调边界 */
                }
            }
        }

        private static void dispatchEnvelope(RuntimeEnvelopeHandler handler, uint clientId, IntPtr envelopePointer)
        {
            if (handler == null)
            {
                return;
            }
            RuntimeEnvelope envelope = decodeEnvelopePtr(envelopePointer);
            if (envelope == null)
            {
                return;
            }
            Delegate[] list = handler.GetInvocationList();
            for (int i = 0; i < list.Length; ++i)
            {
                try
                {
                    ((RuntimeEnvelopeHandler)list[i])(clientId, envelope);
                }
                catch
                {
                    /* 隔离单订阅者异常，避免中断其余订阅者或穿透回本机回调边界 */
                }
            }
        }

        private void onRuntimeOpen(IntPtr userData, uint clientId)
        {
            try
            {
                dispatchClient(Opened, clientId);
            }
            catch
            {
            }
        }

        private void onRuntimeClose(IntPtr userData, uint clientId)
        {
            try
            {
                dispatchClient(Closed, clientId);
            }
            catch
            {
            }
        }

        private void onRuntimeTask(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(TaskReceived, clientId, envelopePointer);
            }
            catch
            {
            }
        }

        private void onRuntimeStream(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(StreamReceived, clientId, envelopePointer);
            }
            catch
            {
            }
        }

        private void onRuntimeEvent(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(EventReceived, clientId, envelopePointer);
            }
            catch
            {
            }
        }

        private void onRuntimeCancel(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(CancelReceived, clientId, envelopePointer);
            }
            catch
            {
            }
        }

        private void onRuntimeReply(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(ReplyReceived, clientId, envelopePointer);
            }
            catch
            {
            }
        }

        private FAsyncCallbackRegistration allocateAsyncRegistration(
            RuntimeEnvelopeHandler callback, out IntPtr nativeCallback)
        {
            if (m_asyncCallback == null)
            {
                m_asyncCallback = onRuntimeAsyncCallback;
            }
            FAsyncCallbackRegistration registration = new FAsyncCallbackRegistration();
            registration.Callback = callback;
            registration.Handle = GCHandle.Alloc(registration);
            m_asyncCallbacks.Add(registration);
            nativeCallback = Marshal.GetFunctionPointerForDelegate(m_asyncCallback);
            return registration;
        }

        private void releaseAsyncRegistration(FAsyncCallbackRegistration registration)
        {
            m_asyncCallbacks.Remove(registration);
            if (registration.Handle.IsAllocated)
            {
                registration.Handle.Free();
            }
        }

        private void onRuntimeAsyncCallback(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                if (userData == IntPtr.Zero)
                {
                    return;
                }
                GCHandle handle = GCHandle.FromIntPtr(userData);
                FAsyncCallbackRegistration registration = handle.Target as FAsyncCallbackRegistration;
                if (registration == null)
                {
                    return;
                }
                releaseAsyncRegistration(registration);
                RuntimeEnvelope envelope = null;
                if (envelopePointer != IntPtr.Zero)
                {
                    FNativeEnvelope native = (FNativeEnvelope)Marshal.PtrToStructure(envelopePointer, typeof(FNativeEnvelope));
                    envelope = fromNativeEnvelope(native);
                }
                registration.Callback(clientId, envelope);
            }
            catch
            {
                /* 异常不能越过本机回调边界 */
            }
        }

        private T load<T>(string name) where T : class
        {
            IntPtr address = GetProcAddress(m_module, name);
            if (address == IntPtr.Zero)
            {
                throw new MissingMethodException("Missing Runtime export: " + name);
            }
            return Marshal.GetDelegateForFunctionPointer(address, typeof(T)) as T;
        }
    }

    /// <summary>向后兼容的动态库包装别名（完整继承 RuntimeHost 全部能力）。</summary>
    public sealed class RuntimeSdkLibrary : RuntimeHost
    {
        private RuntimeSdkLibrary() { }

        /// <summary>按绝对路径加载 Runtime DLL 并返回 RuntimeSdkLibrary 实例。</summary>
        public static new RuntimeSdkLibrary Open(string absolutePath)
        {
            RuntimeSdkLibrary library = new RuntimeSdkLibrary();
            library.loadModule(absolutePath);
            return library;
        }
    }
}
