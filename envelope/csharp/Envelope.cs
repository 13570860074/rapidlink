using System;
using System.Buffers.Binary;

namespace RapidLink.Envelope
{
    public enum EnvelopeType : ushort
    {
        Request = 1,
        Response = 2,
        Stream = 3,
        Event = 4,
        Cancel = 5
    }

    [Flags]
    public enum EnvelopeCtrl : ushort
    {
        None = 0,
        Open = 0x01,
        End = 0x02,
        Error = 0x04,
        Sync = 0x08,
        ExpectReply = 0x10
    }

    /// <summary>独立的 v1 线格式字段。完整编码时，载荷长度直接取自传入的字节区间。</summary>
    public readonly struct EnvelopeHeader
    {
        public uint Version { get; }
        public EnvelopeType Type { get; }
        public EnvelopeCtrl Ctrl { get; }
        public ulong Id { get; }
        public ulong Seq { get; }
        public ulong CausalityId { get; }
        public ulong Reserved { get; }
        public uint Flag { get; }

        public EnvelopeHeader(EnvelopeType type, ulong id, uint flag = 0, EnvelopeCtrl ctrl = EnvelopeCtrl.None,
            ulong seq = 0, ulong causalityId = 0, ulong reserved = 0, uint version = EnvelopeCodec.ProtoVersion)
        {
            Version = version;
            Type = type;
            Ctrl = ctrl;
            Id = id;
            Seq = seq;
            CausalityId = causalityId;
            Reserved = reserved;
            Flag = flag;
        }
    }

    /// <summary>按小端序读写，不依赖动态库。Try 方法不分配帧缓冲区。</summary>
    public static class EnvelopeCodec
    {
        public const uint ProtoVersion = 1;
        public const int HeaderSizeV1 = 48;
        private const uint MaxPayload = uint.MaxValue - HeaderSizeV1;
        private const EnvelopeCtrl Allowed = EnvelopeCtrl.Open | EnvelopeCtrl.End | EnvelopeCtrl.Error
            | EnvelopeCtrl.Sync | EnvelopeCtrl.ExpectReply;

        /// <summary>0 表示查询默认版本。在线上写入或读取版本 0 均会失败。</summary>
        public static int HeaderSize(uint version = 0)
        {
            return version == 0 || version == ProtoVersion ? HeaderSizeV1 : 0;
        }

        private static bool Valid(in EnvelopeHeader header, uint size)
        {
            var ctrl = header.Ctrl;
            if (header.Version != ProtoVersion || size > MaxPayload || (ctrl & ~Allowed) != 0 ||
                ((ctrl & EnvelopeCtrl.Sync) != 0 && (ctrl & EnvelopeCtrl.ExpectReply) == 0))
                return false;

            switch (header.Type)
            {
                case EnvelopeType.Request:
                    return (ctrl & (EnvelopeCtrl.Open | EnvelopeCtrl.End | EnvelopeCtrl.Error)) == 0
                        && (header.Id != 0 || (ctrl & EnvelopeCtrl.ExpectReply) == 0);
                case EnvelopeType.Response:
                    return header.Id != 0 && (ctrl & ~EnvelopeCtrl.Error) == 0;
                case EnvelopeType.Stream:
                case EnvelopeType.Event:
                    const EnvelopeCtrl both = EnvelopeCtrl.Open | EnvelopeCtrl.End;
                    return header.Id != 0 && (ctrl & EnvelopeCtrl.Error) == 0 && (ctrl & both) != both;
                case EnvelopeType.Cancel:
                    return header.Id != 0 && ctrl == EnvelopeCtrl.None;
                default:
                    return false;
            }
        }

        // 不直接映射托管结构体，避免结构体填充和平台字节序影响固定的 48 字节布局。
        private static void Write(Span<byte> target, in EnvelopeHeader header, uint size)
        {
            BinaryPrimitives.WriteUInt32LittleEndian(target, header.Version);
            BinaryPrimitives.WriteUInt16LittleEndian(target.Slice(4), (ushort)header.Type);
            BinaryPrimitives.WriteUInt16LittleEndian(target.Slice(6), (ushort)header.Ctrl);
            BinaryPrimitives.WriteUInt64LittleEndian(target.Slice(8), header.Id);
            BinaryPrimitives.WriteUInt64LittleEndian(target.Slice(16), header.Seq);
            BinaryPrimitives.WriteUInt64LittleEndian(target.Slice(24), header.CausalityId);
            BinaryPrimitives.WriteUInt64LittleEndian(target.Slice(32), header.Reserved);
            BinaryPrimitives.WriteUInt32LittleEndian(target.Slice(40), header.Flag);
            BinaryPrimitives.WriteUInt32LittleEndian(target.Slice(44), size);
        }

        /// <summary>仅写包头，供包头和载荷分开发送。失败时不修改目标。</summary>
        public static bool TryWriteHeader(in EnvelopeHeader header, uint payloadLength, Span<byte> destination)
        {
            if (destination.Length < HeaderSizeV1 || !Valid(header, payloadLength))
                return false;
            Write(destination, header, payloadLength);
            return true;
        }

        /// <summary>只校验包头，不要求载荷已经到齐。读取不可信数据时，分配缓冲区前还需检查业务长度上限。</summary>
        public static bool TryReadHeader(ReadOnlySpan<byte> data, out EnvelopeHeader header, out uint payloadLength)
        {
            header = default;
            payloadLength = 0;
            if (data.Length < HeaderSizeV1)
                return false;

            var candidate = new EnvelopeHeader(
                (EnvelopeType)BinaryPrimitives.ReadUInt16LittleEndian(data.Slice(4)),
                BinaryPrimitives.ReadUInt64LittleEndian(data.Slice(8)),
                BinaryPrimitives.ReadUInt32LittleEndian(data.Slice(40)),
                (EnvelopeCtrl)BinaryPrimitives.ReadUInt16LittleEndian(data.Slice(6)),
                BinaryPrimitives.ReadUInt64LittleEndian(data.Slice(16)),
                BinaryPrimitives.ReadUInt64LittleEndian(data.Slice(24)),
                BinaryPrimitives.ReadUInt64LittleEndian(data.Slice(32)),
                BinaryPrimitives.ReadUInt32LittleEndian(data));
            uint size = BinaryPrimitives.ReadUInt32LittleEndian(data.Slice(44));
            if (!Valid(candidate, size))
                return false;
            header = candidate;
            payloadLength = size;
            return true;
        }

        private static void WriteFrame(in EnvelopeHeader header, ReadOnlySpan<byte> payload, Span<byte> destination)
        {
            // 输入可能就在目标缓冲区开头。CopyTo 支持重叠，先移动载荷再写包头。
            payload.CopyTo(destination.Slice(HeaderSizeV1));
            Write(destination, header, (uint)payload.Length);
        }

        /// <summary>返回独立的完整帧。</summary>
        public static byte[] Encode(in EnvelopeHeader header, ReadOnlySpan<byte> payload = default)
        {
            return Encode(header, payload, null).Array;
        }

        /// <summary>返回整帧的有效区间。数组为空或容量不足时分配新数组，原数组保持不变。</summary>
        public static ArraySegment<byte> Encode(in EnvelopeHeader header, ReadOnlySpan<byte> payload, byte[] buffer)
        {
            if (!Valid(header, (uint)payload.Length))
                throw new ArgumentException("Invalid Envelope v1 header.", nameof(header));
            int size = checked(HeaderSizeV1 + payload.Length);
            if (buffer == null || buffer.Length < size)
                buffer = new byte[size];
            WriteFrame(header, payload, buffer);
            return new ArraySegment<byte>(buffer, 0, size);
        }

        /// <summary>写入固定的 Span。字段无效或容量不足时返回 false，written 为 0，目标不变。</summary>
        public static bool Encode(in EnvelopeHeader header, ReadOnlySpan<byte> payload,
            Span<byte> buffer, out int written)
        {
            written = 0;
            if (payload.Length > buffer.Length - HeaderSizeV1 || !Valid(header, (uint)payload.Length))
                return false;
            WriteFrame(header, payload, buffer);
            written = HeaderSizeV1 + payload.Length;
            return true;
        }

        /// <summary>只接受恰好一帧。返回的载荷借用输入，复用输入前可调用 ToArray 保留数据。</summary>
        public static bool TryDecode(ReadOnlySpan<byte> frame, out EnvelopeHeader header, out ReadOnlySpan<byte> payload)
        {
            if (!TryReadHeader(frame, out header, out uint size) || size != frame.Length - HeaderSizeV1)
            {
                header = default;
                payload = default;
                return false;
            }
            payload = frame.Slice(HeaderSizeV1);
            return true;
        }
    }
}
