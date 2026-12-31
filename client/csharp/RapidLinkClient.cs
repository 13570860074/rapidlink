using System;
using System.Collections.Generic;
using System.Threading;
using System.Runtime.InteropServices;

namespace RapidLink.RuntimeSdk
{
    /// <summary>绑定一条到 Host 的连接，提供宿主查询和事件订阅。</summary>
    public sealed class ClientAdapter : RuntimeAdapter
    {
        private readonly RuntimeClient client;
        internal ClientAdapter(RuntimeClient owner, uint id) : base(owner, id) { client = owner; }

        /// <summary>读取当前连接的宿主信息快照，连接失效时返回 null。</summary>
        public RuntimeHostInfo HostInfo() { return client.HostInfo(ClientId); }

        private sealed class Listener
        {
            internal ulong Handle;
            internal ulong EventId;
            internal Delegate Handler;
        }

        // 原生事件 ID 为奇数，偶数只作本地句柄。仅使用回调式订阅时才创建索引。
        private static long nextHandle;
        private Dictionary<ulong, Listener> handles;
        private Dictionary<ulong, Listener[]> groups;

        /// <summary>相同 flag 和过滤字节共享原始事件 ID，每次登记对应一次退订。</summary>
        public ulong Subscribe(uint flag, byte[] data = null)
        {
            return client.Subscribe(new RuntimeTaskOptions(ClientId, flag, data));
        }

        public ulong Subscribe(uint flag, Action<RuntimeEnvelope> handler) { return register(flag, null, handler); }
        public ulong Subscribe(uint flag, Func<RuntimeEnvelope, byte[]> handler) { return register(flag, null, handler); }
        public ulong Subscribe(uint flag, byte[] data, Action<RuntimeEnvelope> handler) { return register(flag, data, handler); }
        public ulong Subscribe(uint flag, byte[] data, Func<RuntimeEnvelope, byte[]> handler) { return register(flag, data, handler); }

        private ulong register(uint flag, byte[] data, Delegate handler)
        {
            if (handler == null) return 0;
            ulong id = Subscribe(flag, data);
            if (id == 0) return 0;
            if (handles == null)
            {
                handles = new Dictionary<ulong, Listener>();
                groups = new Dictionary<ulong, Listener[]>();
            }
            var entry = new Listener {
                Handle = (ulong)Interlocked.Add(ref nextHandle, 2), EventId = id, Handler = handler
            };
            Listener[] previous;
            groups.TryGetValue(id, out previous);
            var snapshot = new Listener[previous == null ? 1 : previous.Length + 1];
            if (previous != null) previous.CopyTo(snapshot, 0);
            snapshot[snapshot.Length - 1] = entry;
            groups[id] = snapshot;
            handles.Add(entry.Handle, entry);
            return entry.Handle;
        }

        /// <summary>释放一个句柄或一份原始订阅引用。最后一次才向宿主发送 End。</summary>
        public bool Unsubscribe(ulong eventId, byte[] data = null)
        {
            if ((eventId & 1) != 0) return client.Unsubscribe(new RuntimeEventOptions(ClientId, eventId, data));
            Listener entry;
            if (handles == null || !handles.TryGetValue(eventId, out entry)) return false;
            if (!client.Unsubscribe(new RuntimeEventOptions(ClientId, entry.EventId, data))) return false;
            handles.Remove(eventId);
            Listener[] previous = groups[entry.EventId];
            if (previous.Length == 1) groups.Remove(entry.EventId);
            else groups[entry.EventId] = Array.FindAll(previous, item => item != entry);
            return true;
        }

        public bool Unsubscribe(Action<RuntimeEnvelope> handler) { return remove(handler); }
        public bool Unsubscribe(Func<RuntimeEnvelope, byte[]> handler) { return remove(handler); }

        private bool remove(Delegate handler)
        {
            if (handles == null || handler == null) return false;
            var matches = new List<ulong>();
            foreach (var entry in handles.Values)
                if (entry.Handler.Equals(handler)) matches.Add(entry.Handle);
            bool removed = false;
            foreach (var handle in matches) removed |= Unsubscribe(handle);
            return removed;
        }

        internal override void Detach()
        {
            handles = null;
            groups = null;
        }

        internal override bool DispatchSubscription(RuntimeEnvelope message)
        {
            Listener[] snapshot;
            if (groups == null || !groups.TryGetValue(message.Id, out snapshot)) return false;
            // 消息对象可由业务代码修改，回复必须沿用原帧 ID 和序号。
            ulong id = message.Id, seq = message.Seq;
            bool reply = (message.Ctrl & RuntimeEnvelopeCtrl.ExpectReply) != 0;
            byte[] result = null;
            if ((message.Ctrl & RuntimeEnvelopeCtrl.End) != 0)
            {
                groups.Remove(id);
                foreach (var entry in snapshot) handles.Remove(entry.Handle);
            }
            else
            {
                foreach (var entry in snapshot)
                {
                    try
                    {
                        var fn = entry.Handler as Func<RuntimeEnvelope, byte[]>;
                        if (fn != null) result = fn(message) ?? result;
                        else ((Action<RuntimeEnvelope>)entry.Handler)(message);
                    }
                    catch (Exception error) { client.ReportSubscriptionError(error); }
                }
            }
            if (reply) Reply(id, result, seq);
            return true;
        }
    }

    /// <summary>独立 Client C ABI。握手完成和业务回调均在驱动 Poll 的线程执行。</summary>
    public sealed class RuntimeClient : RuntimeEndpoint
    {
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate byte ConnectFn(uint port, IntPtr metadata, uint size, IntPtr callback, IntPtr user);
        private readonly ConnectFn connect;
        private readonly FClientInfoDelegate hostInfo;
        private readonly FClientCallbackDelegate connected;
        private readonly FAddTaskDelegate subscribe;
        private readonly FEventDelegate unsubscribe;

        public static RuntimeClient Open(string path) { return new RuntimeClient(path); }
        private RuntimeClient(string path) : base(path, true)
        {
            try
            {
                connect = load<ConnectFn>("runtime_connect");
                hostInfo = load<FClientInfoDelegate>("runtime_host_info");
                subscribe = load<FAddTaskDelegate>("runtime_subscribe");
                unsubscribe = load<FEventDelegate>("runtime_unsubscribe");
                connected = OnConnected;
            }
            catch { Close(); throw; }
        }

        /// <summary>唤醒回调可能在后台线程执行，只负责通知初始化线程调用 Poll。</summary>
        public bool InitExternal(Action onWakeup = null)
        {
            return !m_initialized && initInternal(null, true, onWakeup);
        }

        internal void ReportSubscriptionError(Exception error) { reportCallbackError(error); }

        private void OnConnected(IntPtr user, uint id)
        {
            m_callbackDepth++;
            try
            {
                GCHandle handle = GCHandle.FromIntPtr(user);
                Action<ClientAdapter> callback = (Action<ClientAdapter>)handle.Target;
                // 局部变量已持有委托。在调用用户代码前释放这次握手的登记。
                handle.Free();
                callback(Adapter(id));
            }
            catch (Exception error) { reportCallbackError(error); }
            finally { m_callbackDepth--; }
        }

        /// <summary>返回 false 时不回调。受理后回调一次，握手失败或销毁时传入 null。</summary>
        public bool Connect(uint port, Action<ClientAdapter> callback, byte[] metadata = null)
        {
            checkOwner();
            if (!m_initialized || callback == null || port == 0 || port > 65535) return false;
            GCHandle registration = GCHandle.Alloc(callback);
            GCHandle pin = default(GCHandle);
            bool accepted = false;
            try
            {
                if (metadata != null) pin = GCHandle.Alloc(metadata, GCHandleType.Pinned);
                accepted = connect(port, pin.IsAllocated ? pin.AddrOfPinnedObject() : IntPtr.Zero,
                    metadata == null ? 0U : (uint)metadata.Length,
                    Marshal.GetFunctionPointerForDelegate(connected), GCHandle.ToIntPtr(registration)) != 0;
                return accepted;
            }
            finally
            {
                // 元数据只在提交期间借用。受理后的回调句柄由 OnConnected 释放。
                if (pin.IsAllocated) pin.Free();
                if (!accepted) registration.Free();
            }
        }

        protected override RuntimeAdapter CreateAdapter(uint id) { return new ClientAdapter(this, id); }
        public new ClientAdapter Adapter(uint id) { return (ClientAdapter)base.Adapter(id); }
        protected override bool IsConnected(uint id) { return HostInfo(id) != null; }
        public RuntimeHostInfo HostInfo(uint id)
        {
            IntPtr ptr;
            if (!m_initialized || hostInfo(id, out ptr) == 0) return null;
            try { return fromNativeHostInfo((FNativeHostInfo)Marshal.PtrToStructure(ptr, typeof(FNativeHostInfo))); }
            finally { m_free(ptr); }
        }

        public ulong Subscribe(RuntimeTaskOptions options)
        {
            if (!m_initialized || options == null) return 0;
            GCHandle data = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
            try
            {
                FNativeTaskOptions native = new FNativeTaskOptions {
                    ClientId = options.ClientId, Flag = options.Flag, PayloadLen = options.PayloadLen,
                    Payload = data.AddrOfPinnedObject()
                };
                return subscribe(ref native);
            }
            finally { data.Free(); }
        }

        public bool Unsubscribe(RuntimeEventOptions options)
        {
            if (!m_initialized || options == null) return false;
            GCHandle data = GCHandle.Alloc(options.Payload, GCHandleType.Pinned);
            try
            {
                FNativeEventOptions native = new FNativeEventOptions {
                    ClientId = options.ClientId, EventId = options.EventId, PayloadLen = options.PayloadLen,
                    Payload = data.AddrOfPinnedObject()
                };
                return unsubscribe(ref native) != 0;
            }
            finally { data.Free(); }
        }
    }
}
