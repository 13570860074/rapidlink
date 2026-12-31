using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;
using RapidLink.RuntimeSdk;

/// <summary>Runtime Host C# SDK 独立加载器和原生 event 接口自测。</summary>
class RuntimeSdkTest
{
    static void Check(bool condition, [CallerLineNumber] int line = 0)
    {
        if (!condition)
        {
            throw new Exception("Runtime C# SDK check failed at line " + line);
        }
    }

    static object GetEventBackingField(RuntimeHost host, string eventName)
    {
        FieldInfo field = typeof(RuntimeEndpoint).GetField(eventName, BindingFlags.Instance | BindingFlags.NonPublic);
        Check(field != null);
        return field.GetValue(host);
    }

    static int Main(string[] args)
    {
        Check((ushort)RuntimeMessageType.Event == 4 && (ushort)RuntimeMessageType.Cancel == 5);
        Check(!Enum.IsDefined(typeof(RuntimeEnvelopeCtrl), "Sync"));
        Check(typeof(RuntimeEnvelope).GetField("Version") == null);
        foreach (string name in new[] { "FNativeEnvelope", "FNativeEventItem" })
        {
            Type native = typeof(RuntimeEndpoint).GetNestedType(name, BindingFlags.NonPublic);
            Check(Marshal.OffsetOf(native, "Type").ToInt32() == (name == "FNativeEnvelope" ? 0 : 4));
            Check(Marshal.OffsetOf(native, "Id").ToInt32() == 8);
            Check(Marshal.OffsetOf(native, "Payload").ToInt32() == 32);
            Check(Marshal.SizeOf(native) == 40);
        }
        Check((ushort)RuntimeEnvelopeCtrl.Error == 0x0004 &&
              (ushort)RuntimeEnvelopeCtrl.ExpectReply == 0x0010);
        Check(RuntimeEnvelope.HeaderSize() == 48U);
        Check(RuntimeEnvelope.HeaderSize(RuntimeHost.ProtocolVersion) == 48U);
        Check(RuntimeEnvelope.HeaderSize(99U) == 0U);

        RuntimeEnvelope envelope = new RuntimeEnvelope
        {
            Id = 0x78563412,
            Seq = 7,
            Flag = 0xfedcba98,
            Type = RuntimeHost.MessageRequest,
            Ctrl = RuntimeEnvelopeCtrl.ExpectReply,
            Payload = new byte[] { 0, 255, 128 },
        };
        Check(envelope.PayloadLen == 3U);

        using (RuntimeHost runtime = RuntimeHost.Open(args[0]))
        {
            Check(runtime.IsLoaded);
            Check(runtime.GetAbiVersion() == RuntimeHost.AbiVersion);
            Check(runtime.EnvelopeVersion() == RuntimeHost.ProtocolVersion);
            Check(!runtime.IsInSyncWait());

            int callbacks = 0;
            int firstCount = 0;
            int secondCount = 0;
            RuntimeEnvelope saved = null;
            uint savedClient = 0;

            RuntimeClientHandler clientHandler = delegate(uint clientId)
            {
            };
            RuntimeEnvelopeHandler firstHandler = delegate(uint clientId, RuntimeEnvelope message)
            {
                ++callbacks;
                ++firstCount;
                savedClient = clientId;
                saved = message;
            };
            RuntimeEnvelopeHandler secondHandler = delegate(uint clientId, RuntimeEnvelope message)
            {
                ++secondCount;
            };

            runtime.Opened += clientHandler;
            runtime.Closed += clientHandler;
            runtime.TaskReceived += firstHandler;
            runtime.TaskReceived += secondHandler;
            runtime.StreamReceived += secondHandler;
            runtime.EventReceived += secondHandler;
            runtime.CancelReceived += secondHandler;
            runtime.ReplyReceived += secondHandler;

            runtime.TaskReceived -= firstHandler;
            Check(GetEventBackingField(runtime, "TaskReceived") != null);
            runtime.TaskReceived += firstHandler;

            /** 验证 InitExternal + HostInfo + Metadata + GC 回收安全 */
            Check(runtime.HostInfo() == null);
            Check(runtime.InitExternal(
                new RuntimeInitOptions
                {
                    HostType = "csharp-runtime-test",
                    Metadata = Encoding.UTF8.GetBytes("{\"project\":\"demo\"}"),
                },
                delegate() { }));
            using (RuntimeHost other = RuntimeHost.Open(args[0]))
            {
                Check(!other.InitExternal(null, delegate() { }));
                other.Destroy();
                Check(runtime.HostInfo() != null);
            }
            Check(runtime.HostInfo() != null);
            bool rejected = false;
            System.Threading.Thread worker = new System.Threading.Thread(delegate()
            {
                try
                {
                    runtime.Close();
                }
                catch (InvalidOperationException)
                {
                    rejected = true;
                }
            });
            worker.Start();
            worker.Join();
            Check(rejected);
            RuntimeHostInfo selfInfo = runtime.HostInfo();
            Check(selfInfo != null && selfInfo.HostPort > 0 && selfInfo.HostType == "csharp-runtime-test");
            Check(Encoding.UTF8.GetString(selfInfo.Metadata) == "{\"project\":\"demo\"}");
            List<RuntimeHostInfo> liveHosts = runtime.ListHosts();
            Check(liveHosts.Exists(item => item.HostPort == selfInfo.HostPort &&
                Encoding.UTF8.GetString(item.Metadata) == "{\"project\":\"demo\"}"));

            Check(runtime.InitExternal(
                new RuntimeInitOptions
                {
                    HostType = "csharp-runtime-test",
                },
                delegate() { }));
            GC.Collect();
            GC.WaitForPendingFinalizers();
            Check(!runtime.Poll());

            /** 无外部客户端连接时，单向/异步 Task 应安全返回 0、false 或 null，绝不挂起 */
            Check(runtime.Task(new RuntimeTaskOptions(7, envelope.Flag, envelope.Payload)) == 0);
            Task<RuntimeEnvelope> pendingTask = runtime.TaskAsync(new RuntimeTaskOptions(7, envelope.Flag, envelope.Payload));
            Check(pendingTask.IsCompleted && pendingTask.Result == null);
            Check(!runtime.TaskAsync(new RuntimeTaskOptions(7, envelope.Flag, envelope.Payload), secondHandler));
            Check(callbacks == 0 && firstCount == 0 && secondCount == 0 && saved == null && savedClient == 0);
            Check(!runtime.Reply(new RuntimeReplyOptions(1, 0)));
            Check(runtime.EventCount() == 0 && runtime.EventEnvelopes().Count == 0);

            Check(GetEventBackingField(runtime, "TaskReceived") != null);
            runtime.Destroy();
            Check(runtime.HostInfo() == null);
            Check(GetEventBackingField(runtime, "Opened") == null);
            Check(GetEventBackingField(runtime, "Closed") == null);
            Check(GetEventBackingField(runtime, "TaskReceived") == null);
            Check(GetEventBackingField(runtime, "StreamReceived") == null);
            Check(GetEventBackingField(runtime, "EventReceived") == null);
            Check(GetEventBackingField(runtime, "CancelReceived") == null);
            Check(GetEventBackingField(runtime, "ReplyReceived") == null);

            runtime.TaskReceived += secondHandler;
            Check(runtime.Init());
            Check(runtime.HostInfo() != null && runtime.HostInfo().HostPort > 0);
            Check(runtime.Task(new RuntimeTaskOptions(1, 0)) == 0);
            Check(callbacks == 0 && firstCount == 0 && secondCount == 0);
        }
        Console.WriteLine("Runtime C# SDK checks passed");
        return 0;
    }
}
