"""Read classic ARMv6 executable bindings at their preferred guest addresses."""
from dataclasses import dataclass
import struct


@dataclass(frozen=True)
class Section:
    name: str
    address: int
    size: int
    kind: int
    indirect_index: int
    stub_size: int


@dataclass(frozen=True)
class Symbol:
    name: str
    library: str
    weak: bool


class ClassicImage:
    """Fixed-address view of a non-prebound, unencrypted MH_EXECUTE."""

    def __init__(self, data):
        self.data = data
        magic, cpu, subtype, kind, count, size, flags = struct.unpack("<7I", self.read_file(0, 28))
        if (magic, cpu, subtype & 0xffffff, kind) != (0xfeedface, 12, 6, 2):
            raise ValueError("expected ARMv6 Mach-O executable")
        if not flags & 0x80 or flags & (0x10 | 0x20 | 0x200000):
            raise ValueError("expected a classic two-level image at fixed addresses")
        header_end = 28 + size
        self.read_file(28, size)
        self.segments = []
        self.sections = []
        self.libraries = []
        self.entry = None
        symtab = dysymtab = None
        cursor = 28
        for _ in range(count):
            command, length = struct.unpack("<2I", self.read_file(cursor, 8))
            if length < 8 or length % 4 or cursor + length > header_end:
                raise ValueError("invalid Mach-O load command")
            payload = self.read_file(cursor, length)
            if command == 1:
                self.segment(payload)
            elif command == 2 and length == 24 and symtab is None:
                symtab = struct.unpack_from("<4I", payload, 8)
            elif command == 0xb and length == 80 and dysymtab is None:
                dysymtab = struct.unpack_from("<18I", payload, 8)
            elif command in (0xc, 0x80000018, 0x8000001f, 0x80000023):
                offset, = struct.unpack_from("<I", payload, 8)
                if offset < 24:
                    raise ValueError("invalid dylib load name")
                self.libraries.append(self.cstring(payload, offset))
            elif command == 5 and length == 84 and self.entry is None:
                flavor, words = struct.unpack_from("<2I", payload, 8)
                if (flavor, words) != (1, 17):
                    raise ValueError("expected ARM_THREAD_STATE")
                self.entry, cpsr = struct.unpack_from("<2I", payload, 76)
                self.entry |= (cpsr >> 5) & 1
            elif command == 0x21:
                if length != 20 or struct.unpack_from("<I", payload, 16)[0] != 0:
                    raise ValueError("encrypted Mach-O is outside this reader's scope")
            elif command in (2, 5, 0xb, 0x22, 0x80000022, 0x80000034, 0x80000028):
                raise ValueError(f"unsupported or duplicate required load command {command:#x}")
            cursor += length
        if cursor != header_end or self.entry is None or symtab is None or dysymtab is None:
            raise ValueError("incomplete classic Mach-O metadata")
        fileoff, self.symbol_count, strings, string_size = symtab
        self.symbols = self.read_file(fileoff, 12 * self.symbol_count)
        self.strings = self.read_file(strings, string_size)
        indirect, indirect_count, external, external_count, _, local_count = dysymtab[-6:]
        if local_count or len(self.segments) == 0 or self.segments[0][:4] != (0, 0x1000, 0, 0):
            raise ValueError("expected a zero-based classic executable without local rebases")
        self.indirect = self.read_file(indirect, 4 * indirect_count)
        self.external = self.read_file(external, 8 * external_count)

    def read_file(self, offset, size):
        if offset < 0 or size < 0 or offset + size > len(self.data):
            raise ValueError("truncated Mach-O file range")
        return self.data[offset:offset + size]

    @staticmethod
    def cstring(data, offset):
        end = data.find(b"\0", offset)
        if not 0 <= offset < end:
            raise ValueError("invalid Mach-O string")
        return data[offset:end].decode("utf-8")

    def segment(self, payload):
        name, address, size, fileoff, filesz, _, prot, count, _ = struct.unpack_from("<16s8I", payload, 8)
        if len(payload) != 56 + count * 68 or filesz > size or address + size > 1 << 32:
            raise ValueError("invalid ARM32 segment")
        if any(address < base + length and base < address + size for base, length, *_ in self.segments):
            raise ValueError("overlapping Mach-O segments")
        self.read_file(fileoff, filesz)
        self.segments.append((address, size, fileoff, filesz, prot))
        for index in range(count):
            sect, seg, base, length, offset, _, _, nreloc, flags, first, stride = struct.unpack_from(
                "<16s16s9I", payload, 56 + index * 68)
            if seg != name or not address <= base <= base + length <= address + size or nreloc:
                raise ValueError("invalid or object-style executable section")
            kind = flags & 0xff
            if kind not in (1, 0xc, 0x12) and (
                    base + length > address + filesz or offset != fileoff + base - address):
                raise ValueError("invalid file-backed section")
            segment_name = seg.rstrip(b"\0").decode()
            section_name = sect.rstrip(b"\0").decode()
            qualified = f"{segment_name},{section_name}"
            self.sections.append(Section(qualified, base, length, kind, first, stride))

    def read_guest(self, address, size):
        for base, _, fileoff, length, _ in self.segments:
            if base <= address and address + size <= base + length:
                return self.read_file(fileoff + address - base, size)
        raise ValueError(f"unmapped guest file range at {address:#x}")

    def symbol(self, index):
        if not 0 <= index < self.symbol_count:
            raise ValueError("invalid Mach-O symbol index")
        name, kind, _, desc, _ = struct.unpack_from("<IBBHI", self.symbols, 12 * index)
        name = self.cstring(self.strings, name)
        if kind & 0xe0:
            raise ValueError("debug symbol used for dynamic binding")
        if kind & 0x0e:
            return Symbol(name, "self", False)
        ordinal = desc >> 8
        if ordinal == 0xfe:
            library = "dynamic-lookup"
        elif ordinal == 0xff:
            library = "main-executable"
        elif 1 <= ordinal <= len(self.libraries):
            library = self.libraries[ordinal - 1]
        else:
            raise ValueError(f"invalid library ordinal for {name}")
        return Symbol(name, library, bool(desc & 0x40))

    def external_bindings(self):
        bindings = {}
        for site, info in struct.iter_unpack("<2I", self.external):
            if site & 0x80000003 or info >> 24 != 0x0c or site in bindings:
                raise ValueError(f"unsupported external ARM relocation at {site:#x}")
            if not any(base <= site <= base + size - 4 and prot & 2
                       for base, size, _, _, prot in self.segments):
                raise ValueError(f"external relocation outside writable image at {site:#x}")
            addend, = struct.unpack("<I", self.read_guest(site, 4))
            bindings[site] = (self.symbol(info & 0xffffff), addend)
        return bindings

    def indirect_bindings(self):
        result = {}
        for section in self.sections:
            if section.kind not in (6, 7, 8):
                continue
            stride = section.stub_size if section.kind == 8 else 4
            if not stride or section.size % stride:
                raise ValueError(f"invalid indirect section stride for {section.name}")
            for offset in range(0, section.size, stride):
                site = section.address + offset
                index = (section.indirect_index + offset // stride) * 4
                if index + 4 > len(self.indirect) or site in result:
                    raise ValueError(f"invalid indirect symbol slot at {site:#x}")
                value, = struct.unpack_from("<I", self.indirect, index)
                if value in (0x80000000, 0x40000000, 0xc0000000):
                    result[site] = (section, None, value)
                else:
                    result[site] = (section, self.symbol(value), value)
        return result
