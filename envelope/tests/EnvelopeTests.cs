using System;
using System.IO;
using RapidLink.Envelope;

static class EnvelopeTests
{
    static void Check(bool condition, string name)
    {
        if (!condition) throw new Exception("Envelope test failed: " + name);
    }

    // .NET Framework 4.8 没有 Convert.FromHexString，两套运行时使用同一份样本。
    static byte[] FromHex(string text)
    {
        Check(text.Length % 2 == 0, "odd-length hex");
        var bytes = new byte[text.Length / 2];
        for (int i = 0; i < bytes.Length; ++i)
            bytes[i] = Convert.ToByte(text.Substring(i * 2, 2), 16);
        return bytes;
    }

    static void CheckVector(string row)
    {
        string[] values = row.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
        string name = values[0];
        byte[] frame = FromHex(values[values.Length - 1]);
        bool ok = EnvelopeCodec.TryDecode(frame, out var decoded, out var body);
        if (name.StartsWith("!"))
        {
            Check(!ok && body.IsEmpty && decoded.Version == 0, name);
            return;
        }

        var header = new EnvelopeHeader((EnvelopeType)ushort.Parse(values[1]), ulong.Parse(values[3]),
            uint.Parse(values[7]), (EnvelopeCtrl)ushort.Parse(values[2]), ulong.Parse(values[4]),
            ulong.Parse(values[5]), ulong.Parse(values[6]));
        byte[] payload = values[8] == "-" ? Array.Empty<byte>() : FromHex(values[8]);
        Check(ok && decoded.Equals(header) && body.SequenceEqual(payload), name);
        Check(EnvelopeCodec.Encode(header, payload).AsSpan().SequenceEqual(frame), name);
        var exact = new byte[frame.Length];
        var encoded = EnvelopeCodec.Encode(header, payload, exact);
        Check(encoded.Array == exact && encoded.AsSpan().SequenceEqual(frame), name);
        Span<byte> prefix = stackalloc byte[48];
        Check(EnvelopeCodec.TryWriteHeader(header, (uint)payload.Length, prefix), name);
        Check(prefix.SequenceEqual(frame.AsSpan(0, 48)), name);
        Check(EnvelopeCodec.TryReadHeader(prefix, out var fields, out var length)
            && fields.Equals(header) && length == payload.Length, name);
    }

    static void CheckBuffers()
    {
        Check(EnvelopeCodec.HeaderSize() == 48 && EnvelopeCodec.HeaderSize(1) == 48
            && EnvelopeCodec.HeaderSize(2) == 0, "version");
        var header = new EnvelopeHeader(EnvelopeType.Request, 7, ctrl: EnvelopeCtrl.Sync | EnvelopeCtrl.ExpectReply);
        var storage = new byte[150];
        for (int i = 0; i < storage.Length; ++i) storage[i] = (byte)i;
        var snapshot = (byte[])storage.Clone();
        var expected = EnvelopeCodec.Encode(header, snapshot.AsSpan(0, 96));
        var small = snapshot.AsSpan(0, 96).ToArray();
        var grown = EnvelopeCodec.Encode(header, small, small);
        Check(grown.Array != small && grown.AsSpan().SequenceEqual(expected), "growth");
        Check(small.AsSpan().SequenceEqual(snapshot.AsSpan(0, 96)), "growth preserves input");
        try
        {
            EnvelopeCodec.Encode(default, small, storage);
            throw new Exception("Invalid header accepted");
        }
        catch (ArgumentException)
        {
            Check(storage.AsSpan().SequenceEqual(snapshot), "invalid header preserves buffer");
        }
        var frame = EnvelopeCodec.Encode(header, storage.AsSpan(0, 96), storage);
        Check(frame.Array == storage && frame.AsSpan().SequenceEqual(expected), "reuse with overlap");
        Check(storage.AsSpan(frame.Count).SequenceEqual(snapshot.AsSpan(frame.Count)), "unused array capacity");

        Span<byte> bytes = stackalloc byte[150];
        for (int i = 0; i < bytes.Length; ++i) bytes[i] = (byte)i;
        var original = bytes.ToArray();
        Span<byte> target = bytes.Slice(2);
        var payload = target.Slice(0, 96);
        Check(!EnvelopeCodec.Encode(header, payload, target.Slice(0, 143), out int written)
            && written == 0, "short buffer");
        Check(!EnvelopeCodec.Encode(default, payload, target, out written) && written == 0, "invalid fields");
        Check(!EnvelopeCodec.TryWriteHeader(header, uint.MaxValue - 47, target), "overflow");
        Check(!EnvelopeCodec.TryWriteHeader(default, 0, target), "invalid version");
        Check(!EnvelopeCodec.TryWriteHeader(header, 0, target.Slice(0, 47)), "short prefix");
        Check(bytes.SequenceEqual(original), "validation before write");
        Check(EnvelopeCodec.Encode(header, payload, target, out written) && written == 144, "overlap");
        Check(target.Slice(144).SequenceEqual(original.AsSpan(146)), "unused capacity");
        Check(!EnvelopeCodec.TryDecode(target, out _, out _), "trailing bytes");
        Check(EnvelopeCodec.TryDecode(target.Slice(0, written), out var decoded, out var view)
            && decoded.Equals(header) && view.SequenceEqual(original.AsSpan(2, 96)), "offset");
        target[48] = 123;
        Check(view[0] == 123, "borrowed payload");
    }

    public static void Main(string[] args)
    {
        int count = 0;
        foreach (string row in File.ReadLines(args[0]))
        {
            if (row.Length == 0 || row.StartsWith("#")) continue;
            CheckVector(row);
            ++count;
        }
        Check(count > 0, "missing vectors");
        CheckBuffers();
        Console.WriteLine($"Passed {count} wire vectors and buffer checks.");
    }
}
