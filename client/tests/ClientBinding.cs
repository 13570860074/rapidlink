using System;
using System.Threading;
using RapidLink.RuntimeSdk;

class ClientBinding
{
    static void Check(bool ok)
    {
        if (!ok) throw new Exception("RapidLink C# binding check failed");
    }

    static void Main(string[] args)
    {
        if (args.Length > 2)
        {
            string[] reasons = { "runtime_sync_task", "Runtime ABI version mismatch", "Envelope version mismatch" };
            for (int i = 0; i < reasons.Length; ++i)
            {
                try
                {
                    RuntimeHost.Open(args[i + 2]).Dispose();
                    throw new Exception("Accepted incompatible library");
                }
                catch (Exception error) when (error is InvalidOperationException || error is MissingMethodException)
                {
                    Check(error.Message.Contains(reasons[i]));
                }
            }
        }
        // Dispose 后只读缓存的版本信息，不再进入 native。
        foreach (var endpoint in new RuntimeEndpoint[] { RuntimeHost.Open(args[0]), RuntimeClient.Open(args[1]) })
        {
            Check(endpoint.GetAbiVersion() == 1 && endpoint.EnvelopeVersion() == 1);
            endpoint.Dispose();
            endpoint.Dispose();
            Check(endpoint.GetAbiVersion() == 1 && endpoint.EnvelopeVersion() == 1);
        }
        using var hostWake = new AutoResetEvent(false);
        using var clientWake = new AutoResetEvent(false);
        using var ready = new ManualResetEventSlim();
        using var stop = new ManualResetEventSlim();
        uint port = 0;
        var server = new Thread(() =>
        {
            using var host = RuntimeHost.Open(args[0]);
            Check(host.InitExternal(null, () => hostWake.Set()));
            host.TaskReceived += (id, message) =>
            {
                var peer = host.Adapter(id);
                var bytes = message.Flag == 2 ? peer.TaskSync(3, message.Payload).Payload : message.Payload;
                if (message.Flag == 31)
                {
                    var entries = host.EventEnvelopes(30);
                    bytes = new byte[] { (byte)entries.Count, 0 };
                    if (entries.Count == 1) bytes[1] = peer.EventSync(entries[0].Id, new byte[] { 3 }).Payload[0];
                }
                peer.Reply(message.Id, bytes);
            };
            port = (uint)host.HostInfo().HostPort;
            ready.Set();
            while (!stop.IsSet)
            {
                hostWake.WaitOne(100);
                host.Poll();
            }
        });
        server.IsBackground = true;
        server.Start();
        try
        {
            Check(ready.Wait(5000));
            using var client = RuntimeClient.Open(args[1]);
            Check(client.InitExternal(() => clientWake.Set()));
            void PumpUntil(Func<bool> done)
            {
                var deadline = Environment.TickCount64 + 5000;
                while (!done())
                {
                    Check(Environment.TickCount64 < deadline);
                    clientWake.WaitOne(100);
                    client.Poll();
                }
            }

            ClientAdapter peer = null;
            bool completed = false;
            Exception callbackError = null;
            client.CallbackError = error => { callbackError = error; throw new Exception("diagnostic error"); };
            Check(client.Connect(port, value => {
                peer = value;
                completed = true;
                throw new Exception("connection callback");
            }));
            PumpUntil(() => completed);
            Check(callbackError?.Message == "connection callback");
            client.CallbackError = null;
            Check(peer != null && peer.IsFastChannel() && client.Adapter(peer.ClientId) == peer);
            client.TaskReceived += (id, message) => client.Adapter(id).Reply(message.Id, message.Payload);
            byte[] input = { 1, 2, 3 }, target = new byte[8];
            var small = peer.TaskSync(2, input, target, out var ctrl);
            Check(small.Value.Array == target && small.Value.Count == 3 && target[2] == 3);
            Check((ctrl & RuntimeEnvelopeCtrl.Error) == 0);
            byte[] shortBuffer = { 9 };
            var overflow = peer.TaskSync(1, input, shortBuffer, out ctrl);
            Check(overflow.Value.Count == 3 && overflow.Value.Array[1] == 2 && shortBuffer[0] == 9);
            var reused = peer.TaskSync(1, input, overflow.Value.Array, out ctrl);
            Check(reused.Value.Array == overflow.Value.Array && reused.Value.Count == input.Length);
            Check(peer.TaskSync(1, null, target, out ctrl).Value.Count == 0);
            Check(peer.TaskSync(1).Payload.Length == 0);

            Check(peer.HostInfo().HostPort == port);
            ulong subscription = peer.Subscribe(7);
            Check(subscription != 0 && peer.Unsubscribe(subscription));
            int calls = 0;
            Func<RuntimeEnvelope, byte[]> first = message => {
                calls++;
                return message.Payload;
            };
            Func<RuntimeEnvelope, byte[]> second = message => {
                calls++;
                return new byte[] { 4 };
            };
            byte[] filter = { 2, 0 };
            ulong h1 = peer.Subscribe(30, filter, first);
            filter[0] = 1;
            ulong h2 = peer.Subscribe(30, new byte[] { 2, 0 }, second);
            Check(h1 != 0 && h2 != 0 && h1 != h2);
            byte[] result = peer.TaskSync(31).Payload;
            Check(result[0] == 1 && result[1] == 4 && calls == 2);
            Check(peer.Unsubscribe(h2) && !peer.Unsubscribe(h2));
            result = peer.TaskSync(31).Payload;
            Check(result[0] == 1 && result[1] == 3 && calls == 3);
            Check(peer.Subscribe(30, filter, first) != 0 && peer.TaskSync(31).Payload[0] == 2);
            Check(peer.Unsubscribe(first) && !peer.Unsubscribe(h1) && peer.TaskSync(31).Payload[0] == 0);
            Check(peer.Subscribe(30, first) != 0);
            var task = peer.TaskAsync(1, input);
            PumpUntil(() => task.IsCompleted);
            Check(task.Result.Payload[0] == 1);
            Check(peer.Close());
            PumpUntil(() => peer.ClientId == 0);
            Check(!peer.Unsubscribe(first));
        }
        finally
        {
            stop.Set();
            hostWake.Set();
            Check(server.Join(5000));
        }
    }
}
