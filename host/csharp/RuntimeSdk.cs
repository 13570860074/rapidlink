using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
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
        /// <summary>事件订阅、退订或触发帧。</summary>
        Event = 4,
        /// <summary>取消帧。</summary>
        Cancel = 5,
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
        /// <summary>错误回复：仅用于 RESPONSE，表示对端处理当前请求、流帧或事件失败。</summary>
        Error = 0x0004,
        /// <summary>标记该帧期望对端返回 RESPONSE 回复。</summary>
        ExpectReply = 0x0010,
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

    /// <summary>运行时初始化配置（对齐 runtime_init_options_t）。</summary>
    public sealed class RuntimeInitOptions
    {
        /// <summary>可选：宿主类型名（UTF-8）。</summary>
        public string HostType;
        /// <summary>可选：初始宿主自定义元数据字节数组（最大 256 KB）。</summary>
        public byte[] Metadata;
    }

    /// <summary>本机在线宿主发现记录快照（对齐 runtime_host_info_t）。</summary>
    public sealed class RuntimeHostInfo
    {
        public int HostPort { get; private set; }
        public uint ProcessId { get; private set; }
        public uint EnvelopeProtoVersion { get; private set; }
        public string HostType { get; private set; }
        public byte[] Metadata { get; private set; }

        public RuntimeHostInfo(
            int hostPort,
            uint processId,
            uint envelopeProtoVersion,
            string hostType,
            byte[] metadata)
        {
            HostPort = hostPort;
            ProcessId = processId;
            EnvelopeProtoVersion = envelopeProtoVersion;
            HostType = hostType ?? string.Empty;
            Metadata = metadata ?? new byte[0];
        }
    }

    /// <summary>已连接客户端身份快照（对齐 runtime_client_info_t）。</summary>
    public sealed class RuntimeClientInfo
    {
        public uint ClientId { get; private set; }
        public uint ProcessId { get; private set; }
        public uint EnvelopeProtoVersion { get; private set; }
        public byte[] Metadata { get; private set; }

        public RuntimeClientInfo(
            uint clientId,
            uint processId,
            uint envelopeProtoVersion,
            byte[] metadata)
        {
            ClientId = clientId;
            ProcessId = processId;
            EnvelopeProtoVersion = envelopeProtoVersion;
            Metadata = metadata ?? new byte[0];
        }
    }

    /// <summary>回调或同步调用交付的业务消息，拥有独立的 Payload。</summary>
    public sealed class RuntimeEnvelope
    {
        private const uint HeaderSizeV1 = 48U;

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
        public ulong Seq { get; private set; }
        public byte[] Payload { get; private set; }
        public uint PayloadLen { get { return (uint)Payload.Length; } }

        public RuntimeCancelOptions(uint clientId, ulong taskId, byte[] payload = null, ulong seq = 0)
        {
            ClientId = clientId;
            TaskId = taskId;
            Seq = seq;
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
        public ushort Type { get; private set; }
        public RuntimeEnvelopeCtrl Ctrl { get; private set; }
        public ulong Id { get; private set; }
        public ulong Seq { get; private set; }
        public uint Flag { get; private set; }
        public byte[] Payload { get; private set; }
        public uint PayloadLen { get { return Payload == null ? 0U : checked((uint)Payload.Length); } }

        public RuntimeEventItem(
            uint clientId,
            ushort type,
            RuntimeEnvelopeCtrl ctrl,
            ulong id,
            ulong seq,
            uint flag,
            byte[] payload)
        {
            ClientId = clientId;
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
    /// RapidLink Runtime Host C# 面向对象宿主绑定（与 C++ rapidlink::RuntimeHost / TypeScript RuntimeHost / Python RuntimeHost 统一）。
    /// </summary>
    public sealed class RuntimeHost : IDisposable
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
            public ulong Seq;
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
            public IntPtr HostType;
            public uint MetadataSize;
            public IntPtr Metadata;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeHostInfo
        {
            public int HostPort;
            public uint ProcessId;
            public uint EnvelopeProtoVersion;
            public IntPtr HostType;
            public uint MetadataSize;
            public IntPtr Metadata;
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        private struct FNativeClientInfo
        {
            public uint ClientId;
            public uint ProcessId;
            public uint EnvelopeProtoVersion;
            public uint MetadataSize;
            public IntPtr Metadata;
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
        private delegate byte FInitDelegate(IntPtr options);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FInitExternalDelegate(IntPtr options, IntPtr onWakeup, IntPtr userData);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FDestroyDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FPollDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FIsInSyncWaitDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FWakeupCallbackDelegate(IntPtr userData);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate uint FGetVersionDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FHostInfoDelegate(out IntPtr outInfo);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FListHostsDelegate(out IntPtr outHosts, out uint outCount);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FClientInfoDelegate(uint clientId, out IntPtr outInfo);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FListClientsDelegate(out IntPtr outClients, out uint outCount);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte FCloseClientDelegate(uint clientId);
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
        private delegate ulong FAddTaskDelegate(ref FNativeTaskOptions options);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate ulong FAsyncTaskDelegate(ref FNativeTaskOptions options, ref IntPtr callback, IntPtr userData);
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

        // 在原生回调仍可触发期间保持实例和委托存活。同一模块只允许首个实例拥有运行时。
        private static readonly Dictionary<IntPtr, RuntimeHost> s_owners = new Dictionary<IntPtr, RuntimeHost>();
        private IntPtr m_module;
        private FAbiVersionDelegate m_abiVersion;
        private FInitDelegate m_init;
        private FInitExternalDelegate m_initExternal;
        private FDestroyDelegate m_destroy;
        private FPollDelegate m_poll;
        private FIsInSyncWaitDelegate m_isInSyncWait;
        private FWakeupCallbackDelegate m_wakeupTrampoline;
        private volatile Action m_wakeupAction;
        private FGetVersionDelegate m_envelopeVersion;
        private FHostInfoDelegate m_hostInfo;
        private FListHostsDelegate m_listHosts;
        private FClientInfoDelegate m_clientInfo;
        private FListClientsDelegate m_listClients;
        private FCloseClientDelegate m_closeClient;
        private FOnDelegate m_on;
        private FOffDelegate m_off;
        private FEventCountDelegate m_eventCount;
        private FEventEnvelopesDelegate m_eventEnvelopes;
        private FEventDelegate m_event;
        private FAsyncEventDelegate m_eventAsync;
        private FSyncEventDelegate m_eventSync;
        private FAddTaskDelegate m_task;
        private FAsyncTaskDelegate m_taskAsync;
        private FWaitTaskDelegate m_taskSync;
        private FAddStreamDelegate m_stream;
        private FAsyncStreamDelegate m_streamAsync;
        private FWaitStreamDelegate m_streamSync;
        private FFreeDelegate m_free;
        private FAddReplyDelegate m_reply;
        private FAddReplyDelegate m_replyError;
        private FCancelDelegate m_cancel;
        /// <summary>原生层只持有函数指针，保留委托的强引用直到运行库停止回调。</summary>
        private FClientCallbackDelegate m_onOpenCb;
        private FClientCallbackDelegate m_onCloseCb;
        private FTaskCallbackDelegate m_onTaskCb;
        private FTaskCallbackDelegate m_onStreamCb;
        private FTaskCallbackDelegate m_onEventCb;
        private FTaskCallbackDelegate m_onCancelCb;
        private FTaskCallbackDelegate m_onReplyCb;
        private FTaskCallbackDelegate m_asyncCallback;
        private uint m_nativeListenerId;
        /// <summary>持有尚未完成的一次性回调，提交失败或回调完成时释放对应的 GCHandle。</summary>
        private readonly List<FAsyncCallbackRegistration> m_asyncCallbacks = new List<FAsyncCallbackRegistration>();
        private bool m_initialized;
        private int m_ownerThread;
        /// <summary>追踪原生回调嵌套，防止回调尚未退栈时卸载动态库。</summary>
        private int m_callbackDepth;

        /// <summary>运行时由完成初始化的托管线程驱动，业务调用需要回到该线程。</summary>
        private void checkOwner()
        {
            if (m_ownerThread != 0 && m_ownerThread != Thread.CurrentThread.ManagedThreadId)
            {
                throw new InvalidOperationException("Use the runtime initialization thread");
            }
        }

        /// <summary>按绝对路径加载 Runtime DLL，解析公开的 C ABI 函数并校验 ABI 版本。</summary>
        public static RuntimeHost Open(string absolutePath)
        {
            return new RuntimeHost(absolutePath);
        }

        private RuntimeHost(string absolutePath)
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
                m_initExternal = load<FInitExternalDelegate>("runtime_init_external");
                m_destroy = load<FDestroyDelegate>("runtime_destroy");
                m_poll = load<FPollDelegate>("runtime_poll");
                m_isInSyncWait = load<FIsInSyncWaitDelegate>("runtime_is_in_sync_wait");
                m_envelopeVersion = load<FGetVersionDelegate>("runtime_envelope_version");
                m_hostInfo = load<FHostInfoDelegate>("runtime_host_info");
                m_listHosts = load<FListHostsDelegate>("runtime_list_hosts");
                m_clientInfo = load<FClientInfoDelegate>("runtime_client_info");
                m_listClients = load<FListClientsDelegate>("runtime_list_clients");
                m_closeClient = load<FCloseClientDelegate>("runtime_close_client");
                m_on = load<FOnDelegate>("runtime_on");
                m_off = load<FOffDelegate>("runtime_off");
                m_eventCount = load<FEventCountDelegate>("runtime_event_count");
                m_eventEnvelopes = load<FEventEnvelopesDelegate>("runtime_event_envelopes");
                m_event = load<FEventDelegate>("runtime_event");
                m_eventAsync = load<FAsyncEventDelegate>("runtime_async_event");
                m_eventSync = load<FSyncEventDelegate>("runtime_sync_event");
                m_task = load<FAddTaskDelegate>("runtime_task");
                m_taskAsync = load<FAsyncTaskDelegate>("runtime_async_task");
                m_taskSync = load<FWaitTaskDelegate>("runtime_sync_task");
                m_stream = load<FAddStreamDelegate>("runtime_stream");
                m_streamAsync = load<FAsyncStreamDelegate>("runtime_async_stream");
                m_streamSync = load<FWaitStreamDelegate>("runtime_sync_stream");
                m_free = load<FFreeDelegate>("runtime_free");
                m_reply = load<FAddReplyDelegate>("runtime_reply");
                m_replyError = load<FAddReplyDelegate>("runtime_reply_error");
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
        /// <summary>查询当前主线程是否正在执行同步阻塞等待（TaskSync / StreamSync / EventSync）。</summary>
        public bool IsInSyncWait() { return m_initialized && m_isInSyncWait() != 0; }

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

        private static RuntimeHostInfo fromNativeHostInfo(FNativeHostInfo native)
        {
            byte[] metadata = new byte[(int)native.MetadataSize];
            if (native.MetadataSize != 0U && native.Metadata != IntPtr.Zero)
            {
                Marshal.Copy(native.Metadata, metadata, 0, metadata.Length);
            }
            return new RuntimeHostInfo(
                native.HostPort,
                native.ProcessId,
                native.EnvelopeProtoVersion,
                readUtf8Z(native.HostType),
                metadata);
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
                        result.Add(fromNativeHostInfo(native));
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

        // ==================== 入站事件（Destroy 时自动清空全部订阅） ====================

        /// <summary>客户端连接已建立。</summary>
        public event RuntimeClientHandler Opened;
        /// <summary>客户端连接已断开。</summary>
        public event RuntimeClientHandler Closed;
        /// <summary>收到客户端发来的普通任务请求。</summary>
        public event RuntimeEnvelopeHandler TaskReceived;
        /// <summary>收到客户端发来的流消息帧。</summary>
        public event RuntimeEnvelopeHandler StreamReceived;
        /// <summary>收到客户端事件。按位检查 Ctrl，Open 表示订阅或更新，End 表示退订或断连，其余为触发。</summary>
        public event RuntimeEnvelopeHandler EventReceived;
        /// <summary>收到未被同步/异步等待消费的取消帧。</summary>
        public event RuntimeEnvelopeHandler CancelReceived;
        /// <summary>收到未指定专属回调的兜底回复消息。</summary>
        public event RuntimeEnvelopeHandler ReplyReceived;

        /// <summary>将托管事件汇集到一组原生回调，重复初始化时复用已登记的监听。</summary>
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

        /// <summary>注销原生监听，托管订阅列表由生命周期清理流程单独处理。</summary>
        private void unregisterNativeListener()
        {
            if (m_nativeListenerId != 0U && m_module != IntPtr.Zero && m_off != null)
            {
                m_off(m_nativeListenerId);
            }
            m_nativeListenerId = 0U;
        }

        /// <summary>清除旧宿主的业务订阅，下一次启动不会继续调用这些处理器。</summary>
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

        /// <summary>唤醒可能来自后台线程，业务方应通知宿主线程执行 Poll。</summary>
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

        /// <summary>初始化前保留监听和唤醒委托，避免原生层在启动过程中回调已被回收的函数。</summary>
        private bool initInternal(RuntimeInitOptions options, bool external, Action onWakeup)
        {
            checkOwner();
            if (m_module == IntPtr.Zero)
            {
                return false;
            }
            lock (s_owners)
            {
                RuntimeHost owner;
                if (s_owners.TryGetValue(m_module, out owner) && owner != this)
                {
                    return false;
                }
                s_owners[m_module] = this;
            }
            try
            {
                return startRuntime(options, external, onWakeup);
            }
            finally
            {
                if (!m_initialized)
                {
                    lock (s_owners) { s_owners.Remove(m_module); }
                }
            }
        }

        private bool startRuntime(RuntimeInitOptions options, bool external, Action onWakeup)
        {
            bool wasInitialized = m_initialized;
            if (!ensureNativeListener())
            {
                return false;
            }

            IntPtr hostTypePtr = IntPtr.Zero;
            IntPtr optionsPtr = IntPtr.Zero;
            GCHandle metadataHandle = default(GCHandle);
            Action prevWakeupAction = m_wakeupAction;
            try
            {
                if (options != null)
                {
                    FNativeInitOptions native = new FNativeInitOptions();
                    if (!string.IsNullOrEmpty(options.HostType))
                    {
                        hostTypePtr = allocUtf8Z(options.HostType);
                        native.HostType = hostTypePtr;
                    }
                    if (options.Metadata != null && options.Metadata.Length > 0)
                    {
                        metadataHandle = GCHandle.Alloc(options.Metadata, GCHandleType.Pinned);
                        native.Metadata = metadataHandle.AddrOfPinnedObject();
                        native.MetadataSize = (uint)options.Metadata.Length;
                    }
                    optionsPtr = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(FNativeInitOptions)));
                    Marshal.StructureToPtr(native, optionsPtr, false);
                }

                IntPtr wakeupPtr = IntPtr.Zero;
                if (external && onWakeup != null)
                {
                    if (m_wakeupTrampoline == null)
                    {
                        m_wakeupTrampoline = onNativeWakeup;
                    }
                    m_wakeupAction = onWakeup;
                    wakeupPtr = Marshal.GetFunctionPointerForDelegate(m_wakeupTrampoline);
                }

                bool ok = external
                    ? m_initExternal(optionsPtr, wakeupPtr, IntPtr.Zero) != 0
                    : m_init(optionsPtr) != 0;
                if (ok)
                {
                    m_initialized = true;
                    m_ownerThread = Thread.CurrentThread.ManagedThreadId;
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
                if (optionsPtr != IntPtr.Zero)
                {
                    Marshal.FreeHGlobal(optionsPtr);
                }
                if (metadataHandle.IsAllocated)
                {
                    metadataHandle.Free();
                }
                if (hostTypePtr != IntPtr.Zero)
                {
                    Marshal.FreeHGlobal(hostTypePtr);
                }
            }
        }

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

        /// <summary>【外部托管模式】在主线程非阻塞排空一次就绪事件，有活动返回 true。</summary>
        public bool Poll()
        {
            return m_initialized && m_poll() != 0;
        }

        /// <summary>停止并销毁运行时服务，清空全部事件订阅并释放所有已固定的 GCHandle 回调句柄。</summary>
        public void Destroy()
        {
            if (m_module == IntPtr.Zero)
            {
                return;
            }
            checkOwner();
            if (m_initialized)
            {
                m_destroy();
                m_initialized = false;
                lock (s_owners) { s_owners.Remove(m_module); }
            }
            else
            {
                unregisterNativeListener();
            }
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
            TaskCompletionSource<RuntimeEnvelope> tcs = new TaskCompletionSource<RuntimeEnvelope>(TaskCreationOptions.RunContinuationsAsynchronously);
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

        /// <summary>主动断开指定客户端连接并触发内部清理与 Closed 通知。</summary>
        public bool CloseClient(uint clientId)
        {
            return m_initialized && clientId != 0U && m_closeClient != null && m_closeClient(clientId) != 0;
        }

        /// <summary>异步发送普通任务请求，通过 callback 接收回复；成功返回非零任务 ID，失败返回 0。</summary>
        public ulong TaskAsyncId(RuntimeTaskOptions options, RuntimeEnvelopeHandler callback)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized)
            {
                return 0UL;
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
                ulong taskId = m_taskAsync(ref native, ref nativeCallback, nativeUserData);
                if (taskId == 0UL && registration != null)
                {
                    releaseAsyncRegistration(registration);
                }
                return taskId;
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

        /// <summary>异步发送普通任务请求，通过 callback 接收回复（取消或断连时 envelope 为 null）。</summary>
        public bool TaskAsync(RuntimeTaskOptions options, RuntimeEnvelopeHandler callback)
        {
            return TaskAsyncId(options, callback) != 0UL;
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
            TaskCompletionSource<RuntimeEnvelope> tcs = new TaskCompletionSource<RuntimeEnvelope>(TaskCreationOptions.RunContinuationsAsynchronously);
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
            return replyInternal(options, m_reply);
        }

        /// <summary>以 ERROR 控制位向客户端回复任务、流或事件错误消息。</summary>
        public bool ReplyError(RuntimeReplyOptions options)
        {
            return replyInternal(options, m_replyError);
        }

        private bool replyInternal(RuntimeReplyOptions options, FAddReplyDelegate fn)
        {
            if (options == null)
            {
                throw new ArgumentNullException("options");
            }
            if (!m_initialized || options.TaskId == 0 || fn == null)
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
                return fn(ref native) != 0;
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
                native.Seq = options.Seq;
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
            TaskCompletionSource<RuntimeEnvelope> tcs = new TaskCompletionSource<RuntimeEnvelope>(TaskCreationOptions.RunContinuationsAsynchronously);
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

        /// <summary>在初始化线程退出所有回调后销毁运行时并卸载动态库。</summary>
        public void Close()
        {
            if (m_module == IntPtr.Zero)
            {
                return;
            }
            checkOwner();
            if (m_callbackDepth != 0 || IsInSyncWait())
            {
                throw new InvalidOperationException("Close after all callbacks and runtime calls have returned");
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
                native.Type,
                (RuntimeEnvelopeCtrl)native.Ctrl,
                native.Id,
                native.Seq,
                native.Flag,
                payload);
        }

        /// <summary>在原生回调返回前复制消息及载荷，托管对象可以在回调结束后继续使用。</summary>
        private static RuntimeEnvelope decodeEnvelopePtr(IntPtr envelopePointer)
        {
            if (envelopePointer == IntPtr.Zero)
            {
                return null;
            }
            FNativeEnvelope native = (FNativeEnvelope)Marshal.PtrToStructure(envelopePointer, typeof(FNativeEnvelope));
            return fromNativeEnvelope(native);
        }

        /// <summary>按委托调用列表派发连接事件，单个订阅者异常不影响其余订阅者。</summary>
        private void dispatchClient(RuntimeClientHandler handler, uint clientId)
        {
            if (handler == null)
            {
                return;
            }
            Delegate[] list = handler.GetInvocationList();
            for (int i = 0; i < list.Length; ++i)
            {
                m_callbackDepth++;
                try
                {
                    ((RuntimeClientHandler)list[i])(clientId);
                }
                catch
                {
                    /* 隔离单订阅者异常，避免中断其余订阅者或穿透回本机回调边界 */
                }
                finally
                {
                    m_callbackDepth--;
                }
            }
        }

        /// <summary>向托管监听器派发业务消息，只有需要回执的请求、流和事件才能自动回复错误。</summary>
        private void dispatchEnvelope(RuntimeEnvelopeHandler handler, uint clientId, IntPtr envelopePointer, bool autoReplyError)
        {
            RuntimeEnvelope envelope = decodeEnvelopePtr(envelopePointer);
            if (envelope == null)
            {
                return;
            }
            if (handler == null)
            {
                if (autoReplyError && (envelope.Ctrl & RuntimeEnvelopeCtrl.ExpectReply) != 0 && envelope.Id != 0)
                {
                    try
                    {
                        ReplyError(new RuntimeReplyOptions(clientId, envelope.Id, Encoding.UTF8.GetBytes("No handler registered"), envelope.Seq));
                    }
                    catch
                    {
                    }
                }
                return;
            }
            Exception firstEx = null;
            Delegate[] list = handler.GetInvocationList();
            for (int i = 0; i < list.Length; ++i)
            {
                m_callbackDepth++;
                try
                {
                    ((RuntimeEnvelopeHandler)list[i])(clientId, envelope);
                }
                catch (Exception ex)
                {
                    if (firstEx == null)
                    {
                        firstEx = ex;
                    }
                }
                finally
                {
                    m_callbackDepth--;
                }
            }
            if (autoReplyError && firstEx != null && (envelope.Ctrl & RuntimeEnvelopeCtrl.ExpectReply) != 0 && envelope.Id != 0)
            {
                try
                {
                    string message = firstEx.Message ?? "Unhandled host callback exception";
                    ReplyError(new RuntimeReplyOptions(clientId, envelope.Id, Encoding.UTF8.GetBytes(message), envelope.Seq));
                }
                catch
                {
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
                dispatchEnvelope(TaskReceived, clientId, envelopePointer, true);
            }
            catch
            {
            }
        }

        private void onRuntimeStream(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(StreamReceived, clientId, envelopePointer, true);
            }
            catch
            {
            }
        }

        private void onRuntimeEvent(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(EventReceived, clientId, envelopePointer, true);
            }
            catch
            {
            }
        }

        private void onRuntimeCancel(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(CancelReceived, clientId, envelopePointer, false);
            }
            catch
            {
            }
        }

        private void onRuntimeReply(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            try
            {
                dispatchEnvelope(ReplyReceived, clientId, envelopePointer, false);
            }
            catch
            {
            }
        }

        /// <summary>为一次调用分配独立的 GCHandle 作为原生 userData，多次请求共用同一个回调函数地址。</summary>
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

        /// <summary>同时移除托管登记和句柄，避免已经完成的请求持续引用业务对象。</summary>
        private void releaseAsyncRegistration(FAsyncCallbackRegistration registration)
        {
            m_asyncCallbacks.Remove(registration);
            if (registration.Handle.IsAllocated)
            {
                registration.Handle.Free();
            }
        }

        /// <summary>在调用业务委托前释放一次性登记，处理器重入时不会再次清理同一项。</summary>
        private void onRuntimeAsyncCallback(IntPtr userData, uint clientId, IntPtr envelopePointer)
        {
            m_callbackDepth++;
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
            finally
            {
                m_callbackDepth--;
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
}
