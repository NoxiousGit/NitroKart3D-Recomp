using System;
using System.Collections.Generic;
using System.IO;

namespace NitroBuilder
{
    // The Android pack envelope is a bounded, single-disk, non-ZIP64 ZIP.
    internal static class ZipDirectory
    {
        internal static Dictionary<string, uint> ReadCrcs(Stream input, int maximum = 1281, Action<string, int, long> visit = null)
        {
            int size = (int)Math.Min(input.Length, 65557);
            byte[] tail = new byte[size];
            input.Position = input.Length - size;
            ReadExact(input, tail, size);
            int end = size - 22;
            while (end >= 0 && (BitConverter.ToUInt32(tail, end) != 0x06054b50
                || BitConverter.ToUInt16(tail, end + 20) != size - end - 22)) end--;
            if (end < 0 || BitConverter.ToUInt16(tail, end + 4) != 0 || BitConverter.ToUInt16(tail, end + 6) != 0)
                throw new InvalidDataException("Invalid single-disk ZIP directory.");
            int count = BitConverter.ToUInt16(tail, end + 10);
            long length = BitConverter.ToUInt32(tail, end + 12), offset = BitConverter.ToUInt32(tail, end + 16);
            long limit = input.Length - size + end;
            if (count < 2 || count > maximum || count != BitConverter.ToUInt16(tail, end + 8) || offset + length != limit)
                throw new InvalidDataException("Incorrect ZIP directory size or count.");
            var records = new Dictionary<string, uint>(StringComparer.Ordinal);
            input.Position = offset;
            byte[] fixedHeader = new byte[46];
            for (int i = 0; i < count; i++)
            {
                if (input.Position + 46 > limit) throw new InvalidDataException("Truncated ZIP directory.");
                ReadExact(input, fixedHeader, 46);
                int flags = BitConverter.ToUInt16(fixedHeader, 8);
                int method = BitConverter.ToUInt16(fixedHeader, 10);
                uint crc = BitConverter.ToUInt32(fixedHeader, 16);
                int nameLength = BitConverter.ToUInt16(fixedHeader, 28);
                int skip = BitConverter.ToUInt16(fixedHeader, 30) + BitConverter.ToUInt16(fixedHeader, 32);
                long local = BitConverter.ToUInt32(fixedHeader, 42);
                if (BitConverter.ToUInt32(fixedHeader, 0) != 0x02014b50 || (flags & 0x2041) != 0
                    || (method != 0 && method != 8) || local + 30 > offset || nameLength == 0 || nameLength > 260
                    || input.Position + nameLength + skip > limit || BitConverter.ToUInt16(fixedHeader, 34) != 0)
                    throw new InvalidDataException("Unsupported ZIP directory entry.");
                byte[] name = new byte[nameLength];
                ReadExact(input, name, name.Length);
                string path = Run.Utf8.GetString(name);
                if (records.ContainsKey(path)) throw new InvalidDataException("Duplicate ZIP directory entry: " + path);
                records.Add(path, crc);
                input.Position += skip;
                if (visit != null) visit(path, method, local);
            }
            if (input.Position != limit) throw new InvalidDataException("ZIP directory contains unexpected records.");
            input.Position = 0;
            return records;
        }

        private static void ReadExact(Stream input, byte[] data, int size)
        {
            int read = 0;
            while (read < size)
            {
                int n = input.Read(data, read, size - read);
                if (n == 0) throw new InvalidDataException("Truncated ZIP.");
                read += n;
            }
        }
    }

    internal sealed class Crc
    {
        private static readonly uint[] Table = BuildTable();
        private uint crc = uint.MaxValue;
        internal uint Value { get { return ~crc; } }
        internal void Add(byte[] data, int count)
        {
            for (int i = 0; i < count; i++) crc = Table[(crc ^ data[i]) & 255] ^ (crc >> 8);
        }

        private static uint[] BuildTable()
        {
            var table = new uint[256];
            for (uint value = 0; value < 256; value++)
            {
                uint c = value;
                for (int i = 0; i < 8; i++) c = (c >> 1) ^ ((c & 1) == 1 ? 0xedb88320u : 0);
                table[value] = c;
            }
            return table;
        }
    }
}
