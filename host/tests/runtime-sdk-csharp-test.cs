using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;
using System.Threading.Tasks;
using RapidLink.RuntimeSdk;

/// <summary>Runtime Host C# SDK 独立加载器、原生 event 接口与向后兼容别名自测。</summary>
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
        FieldInfo field = typeof(RuntimeHost).GetField(eventName, BindingFlags.Instance | BindingFlags.NonPublic);
        Check(field != null);
        return field.GetValue(host);
    }

    static int Main(string[] args)
    {
        Check(RuntimeEnvelope.HeaderSize() == 32U);
        Check(RuntimeEnvelope.HeaderSize(RuntimeHost.ProtocolVersion) == 32U);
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

        using (RuntimeSdkLibrary runtime = RuntimeSdkLibrary.Open(args[0]))
        {
            RuntimeHost hostView = runtime;
            Check(hostView.IsLoaded);
            Check(runtime.GetAbiVersion() == RuntimeHost.AbiVersion);
            Check(runtime.EnvelopeVersion() == RuntimeHost.ProtocolVersion);
            Check(runtime.BoundPort() == 0);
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

            /** 验证 External 模式重复调用 Init(options) + Domain + HostData + GC 回收安全 */
            Check(runtime.Init(new RuntimeInitOptions
            {
                DispatchMode = RuntimeDispatchMode.External,
                HostType = "csharp-runtime-test",
                Domain = "csharp-domain",
                HostData = Encoding.UTF8.GetBytes("{\"project\":\"demo\"}"),
                OnWakeup = delegate() { },
            }));
            Check(runtime.BoundPort() > 0);
            Check(runtime.SetHostData("{\"project\":\"demo-v2\"}"));
            List<RuntimeHostInfo> liveHosts = runtime.ListHosts();
            Check(liveHosts.Count >= 1);

            Check(runtime.Init(new RuntimeInitOptions
            {
                DispatchMode = RuntimeDispatchMode.External,
                HostType = "csharp-runtime-test-updated",
                OnWakeup = delegate() { },
            }));
            GC.Collect();
            GC.WaitForPendingFinalizers();
            Check(!runtime.Poll());

            ulong firstTaskId = runtime.NextTaskId();
            Check(firstTaskId != 0 && (firstTaskId % 2UL) == 0UL && runtime.NextTaskId() == firstTaskId + 2UL);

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
            Check(runtime.BoundPort() == 0);
            Check(GetEventBackingField(runtime, "Opened") == null);
            Check(GetEventBackingField(runtime, "Closed") == null);
            Check(GetEventBackingField(runtime, "TaskReceived") == null);
            Check(GetEventBackingField(runtime, "StreamReceived") == null);
            Check(GetEventBackingField(runtime, "EventReceived") == null);
            Check(GetEventBackingField(runtime, "CancelReceived") == null);
            Check(GetEventBackingField(runtime, "ReplyReceived") == null);

            runtime.TaskReceived += secondHandler;
            Check(runtime.SetDomain(null));
            Check(runtime.Init());
            Check(runtime.NextTaskId() != 0);
            Check(runtime.Task(new RuntimeTaskOptions(1, 0)) == 0);
            Check(callbacks == 0 && firstCount == 0 && secondCount == 0);
        }
        Console.WriteLine("Runtime C# SDK checks passed");
        return 0;
    }
}
