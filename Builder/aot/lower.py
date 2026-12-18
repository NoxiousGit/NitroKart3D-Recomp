"""Lower the supported raw SLEIGH operations to a static LLVM control-flow graph."""
from dataclasses import dataclass
from heapq import heappop, heappush
from itertools import pairwise
from pathlib import Path
import sys

MEMORY_BASE = 0x20000
MEMORY_SIZE = 64
RETURN_PC = 0x30000
FLAGS = {"NG": 31, "ZR": 30, "CY": 29, "OV": 28, "TB": 5}
GPRS = {f"r{i}": i for i in range(16)} | {"sp": 13, "lr": 14, "pc": 15}
VFP_SAVED = {f"d{i}": i - 8 for i in range(8, 16)}
BINARY = {"INT_ADD": "add", "INT_SUB": "sub", "INT_AND": "and", "INT_XOR": "xor", "INT_OR": "or", "INT_LEFT": "shl", "INT_RIGHT": "lshr",
          "INT_MULT": "mul", "INT_SRIGHT": "ashr", "BOOL_AND": "and", "BOOL_OR": "or", "BOOL_XOR": "xor"}
COMPARE = {"INT_LESSEQUAL": "ule", "INT_SLESS": "slt", "INT_EQUAL": "eq", "INT_NOTEQUAL": "ne", "INT_LESS": "ult", "INT_SLESSEQUAL": "sle"}
OVERFLOW = {"INT_CARRY": "uadd", "INT_SCARRY": "sadd", "INT_SBORROW": "ssub"}
FLOAT_BINARY = {"FLOAT_DIV": "fdiv", "FLOAT_MULT": "fmul"}
DIRECT = {"BRANCH", "CBRANCH", "CALL"}


def readonly_intervals(regions, width):
    """Return disjoint start-address intervals with the original first-match priority."""
    starts = {}
    boundaries = set()
    for priority, (region, base, data) in enumerate(regions):
        end = base + len(data) - width + 1
        starts.setdefault(base, []).append((priority, end, region, base))
        boundaries.update((base, end))
    active = []
    intervals = []
    for first, limit in pairwise(sorted(boundaries)):
        for interval in starts.get(first, ()):
            heappush(active, interval)
        while active and active[0][1] <= first:
            heappop(active)
        if active:
            _, _, region, base = active[0]
            intervals.append((first, limit - 1, base, region))
    return intervals
INDIRECT = {"CALLIND", "BRANCHIND", "RETURN"}


@dataclass(frozen=True)
class Node:
    space: str
    address: int
    size: int
    name: str

    @property
    def ty(self):
        return f"i{8 * self.size}"


@dataclass
class Instruction:
    pc: int
    mode: int
    code: bytes
    mnemonic: str
    ops: list

    @property
    def next(self):
        return self.pc + len(self.code)


def node(field):
    if field == "-":
        return None
    space, addr, size, name = field.split(":")
    return Node(space, int(addr, 16), int(size), name)


def parse(path):
    meta = None
    instructions = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        tag, *fields = line.split("\t")
        if tag == "meta":
            fmt, arch, *nums = fields
            if (fmt, arch) != ("Mac OS X Mach-O", "ARM:LE:32:v6"):
                raise ValueError(f"unsupported input {fmt} {arch}")
            meta = tuple(int(n, 16) for n in nums)
        elif tag == "insn":
            pc, mode, code, mnemonic = fields
            insn = Instruction(int(pc, 16), int(mode), bytes.fromhex(code), mnemonic, [])
            if insn.pc in instructions:
                raise ValueError("duplicate instruction")
            instructions[insn.pc] = insn
        elif tag == "op":
            opcode, dest, *args = fields
            user = args.pop()[5:] if args and args[-1].startswith("user=") else None
            insn.ops.append((opcode, node(dest), tuple(map(node, args)), user))
        elif tag == "reloc":
            raise ValueError(f"fixture requires relocation handling: {fields}")
        else:
            raise ValueError(f"unknown record {tag}")
    if meta is None:
        raise ValueError("missing metadata")
    cursor, thumb, end, _ = meta
    for pc, insn in instructions.items():
        if not insn.ops or pc != cursor or insn.mode != int(pc >= thumb):
            raise ValueError(f"incomplete decode at {pc:#x}")
        cursor = insn.next
    if cursor != end or (thumb != end and thumb not in instructions):
        raise ValueError("incomplete fixture extent")
    return meta, instructions


class Lower:
    def __init__(self, meta, instructions, *, memory_size=MEMORY_SIZE, root_return=False, readonly=(), indirect_entries=None, memcpy_stub=None, call_bindings=None,
                 computed_branches=None, unavailable_calls=(), stop_calls=None, resume_entries=(),
                 memory_aliases=(), save_vfp=False, memory_base=MEMORY_BASE, diagnose_memory=False,
                 trace_points=(), stop_addresses=(), computed_calls=(), compact_rom=False,
                 shared_returns=False, shared_indirect_calls=False, export_readonly_ranges=False,
                 return_pc=RETURN_PC, fast_memory=False, phase_points=(), local_ssa=False, indexed_rom=False,
                 indexed_dispatch=False, indexed_ranges=False):
        self.entry, self.thumb, _, self.ram = meta
        self.memory_size = memory_size
        self.root_return = root_return
        self.readonly = readonly
        self.indirect_entries = [self.thumb] if indirect_entries is None else indirect_entries
        self.memcpy_stub = memcpy_stub
        self.call_bindings = call_bindings or {}
        self.computed_branches = computed_branches or {}
        self.computed_calls = frozenset(computed_calls)
        self.unavailable_calls = unavailable_calls
        self.stop_calls = stop_calls or {}
        self.resume_entries = tuple(resume_entries)
        self.memory_aliases = tuple(memory_aliases)
        self.fast_memory = fast_memory and all(
            0 <= base < base + length <= (1 << 32)
            and (base + length <= memory_base or base >= memory_base + memory_size)
            for base, _, length in self.memory_aliases
        ) and 0 <= memory_base < memory_base + memory_size <= (1 << 32)
        self.phase_points = frozenset(phase_points)
        self.local_ssa = local_ssa
        self.local_values = None
        self.memory_base = memory_base
        self.diagnose_memory = diagnose_memory
        self.save_vfp = save_vfp
        self.trace_points = frozenset(trace_points)
        self.compact_rom = compact_rom
        self.indexed_rom = indexed_rom and all(0 <= base < base + len(data) <= 1 << 32 for base, data in readonly)
        self.indexed_ranges = indexed_ranges and self.indexed_rom
        self.indexed_dispatch = indexed_dispatch
        self.dispatch_tables = []
        self.export_readonly_ranges = export_readonly_ranges
        self.rom_readers = {}
        self.stop_addresses = dict(stop_addresses)
        self.code = instructions
        if return_pc & 3 or return_pc in self.code or return_pc in self.stop_addresses:
            raise ValueError(f"host return marker overlaps guest code or is unaligned: {return_pc:#x}")
        self.return_pc = return_pc
        if any(pc in self.code and self.code[pc].mode != mode for pc, mode in self.stop_addresses.items()):
            raise ValueError("stop address has a different ARM or Thumb mode than the instruction")
        self.lines = []
        self.counter = 0
        self.slots = {}
        self.allocations = {}
        self.unique_aliases = {}
        self.intrinsics = set()
        for insn in instructions.values():
            temporary_counts = {}
            defined = set()
            for _, dest, args, _ in insn.ops:
                for arg in args:
                    if arg is None or arg.space != "unique" or arg in defined:
                        continue
                    # SLEIGH can read a narrower little-endian view of a temporary, as in SXTH.
                    covering = [parent for parent in defined if parent.address <= arg.address
                                and arg.address + arg.size <= parent.address + parent.size]
                    if len(covering) != 1:
                        raise ValueError(f"P-code reads an undefined temporary at {insn.pc:#x}")
                    self.unique_aliases[insn.pc, arg] = covering[0]
                if dest and dest.space == "unique":
                    if (insn.pc, dest) in self.unique_aliases:
                        raise ValueError(f"P-code writes an overlapping temporary at {insn.pc:#x}")
                    defined.add(dest)
                for operand in (dest, *args):
                    if operand and operand.space in ("register", "unique"):
                        # Reject wider/overlapping aliases. Only exact varnodes are supported.
                        scope = insn.pc if operand.space == "unique" else None
                        key = (scope, operand)
                        if key in self.slots or key in self.unique_aliases:
                            continue
                        if operand.space == "unique":
                            # SLEIGH temporaries only live within their guest instruction.
                            index = temporary_counts.get(operand.size, 0)
                            temporary_counts[operand.size] = index + 1
                            storage = ("temporary", operand.size, index)
                        else:
                            storage = ("register", operand)
                        name, _ = self.allocations.setdefault(storage, (f"%s{len(self.allocations)}", operand))
                        self.slots[key] = name
        slot_groups = {}
        for scope, operand in self.slots:
            slot_groups.setdefault((scope, operand.space), []).append(operand)
        for operands in slot_groups.values():
            ordered = sorted(operands, key=lambda operand: operand.address)
            for previous, current in zip(ordered, ordered[1:]):
                if current.address < previous.address + previous.size:
                    raise ValueError("overlapping P-code varnodes")
        self.return_targets = sorted({insn.next for insn in self.code.values()
                                      if (insn.next in self.code or insn.next in self.stop_addresses)
                                      and (insn.pc in self.computed_calls or any(
                                          op in ("CALL", "CALLIND") for op, *_ in insn.ops))})
        self.shared_returns = shared_returns
        self.shared_indirect_calls = shared_indirect_calls
        self.has_return_dispatch = False
        self.has_call_dispatch = False
        self.regs = {n.name: n for _, n in self.slots if n.space == "register"}
        if "fpscr" in self.regs and any(dest == self.regs["fpscr"] for insn in self.code.values()
                                       for _, dest, _, _ in insn.ops):
            raise ValueError("writes to VFP FPSCR are unsupported")
        if self.stop_calls and ("pc" not in self.regs or not self.stop_calls.keys() <= self.code.keys()):
            raise ValueError("call boundaries require a guest PC register and known callsites")
        if self.resume_entries and not set(self.resume_entries) <= self.code.keys():
            raise ValueError("resume entries require translated instructions")
        for base, offset, size in self.memory_aliases:
            if base % 4 or offset % 4 or size < 4 or not 0 <= offset <= self.memory_size - size:
                raise ValueError("invalid guest memory mapping")

    def emit(self, line):
        self.lines.append(f"  {line}")

    def value(self, expr):
        self.counter += 1
        name = f"%v{self.counter}"
        self.emit(f"{name} = {expr}")
        return name

    def slot(self, n):
        return self.slots[self.insn.pc if n.space == "unique" else None, n]

    def read(self, n):
        if n.space == "const":
            return str(n.address)
        if n.space == "ram":
            for base, data in self.readonly:
                offset = n.address - base
                if 0 <= offset <= len(data) - n.size:
                    return str(int.from_bytes(data[offset:offset + n.size], "little"))
            raise ValueError(f"unmapped constant in guest image at {n.address:#x}")
        parent = self.unique_aliases.get((self.insn.pc, n)) if n.space == "unique" else None
        if parent:
            value = self.read(parent)
            shift = (n.address - parent.address) * 8
            if shift:
                value = self.value(f"lshr {parent.ty} {value}, {shift}")
            return self.value(f"trunc {parent.ty} {value} to {n.ty}")
        if self.local_values is None:
            return self.value(f"load {n.ty}, ptr {self.slot(n)}, align 1")
        if n not in self.local_values:
            if n.space == "unique":
                raise ValueError(f"missing local temporary at {self.insn.pc:#x}")
            self.local_values[n] = self.value(f"load {n.ty}, ptr {self.slot(n)}, align 1")
        return self.local_values[n]

    def write(self, n, val):
        if self.local_values is not None:
            self.local_values[n] = val
            if n.space == "unique":
                return
        self.emit(f"store {n.ty} {val}, ptr {self.slot(n)}, align 1")
        if n.name == "pc":
            self.pc_written = True

    def state(self, index):
        return self.value(f"getelementptr i32, ptr %state, i32 {index}")

    def label(self, pc):
        if pc not in self.code and pc not in self.stop_addresses:
            raise ValueError(f"untranslated destination {pc:#x}")
        return f"%pc{pc:x}"

    def condition(self, n):
        return self.value(f"icmp ne {n.ty} {self.read(n)}, 0")

    def branch(self, cond, yes, no):
        self.emit(f"br i1 {cond}, label {yes}, label {no}")

    def memory(self, op, dest, args, index):
        space, addr = args[:2]
        if (space.space, space.address, addr.size) != ("const", self.ram, 4):
            raise ValueError("unsupported guest memory space")
        operand = dest if op == "LOAD" else args[2]
        if operand.size not in (1, 2, 4) and not (self.save_vfp and operand.size == 8):
            raise ValueError("unsupported access width")
        address = self.read(addr)
        if self.diagnose_memory and not self.fast_memory:
            self.emit(f"store i32 {self.insn.pc}, ptr %fault_pc, align 4")
            self.emit(f"store i32 {address}, ptr %fault_address, align 4")
            self.emit(f"store i32 {operand.size}, ptr %fault_size, align 4")
        alignment = min(operand.size, 4)
        offset = self.value(f"sub i32 {address}, {self.memory_base}")
        inside = f"mem{self.insn.pc:x}_{index}"
        if self.fast_memory and self.memory_aliases:
            # The original alias ranges are disjoint from ordinary guest RAM.
            direct = self.value(f"icmp ule i32 {offset}, {self.memory_size - operand.size}")
            self.branch(direct, f"%{inside}_direct", f"%{inside}_alias")
            self.lines.append(f"{inside}_direct:")
            self.emit(f"br label %{inside}_checked")
            self.lines.append(f"{inside}_alias:")
            mapped = self.value(f"call i32 @guest_alias_offset(i32 {address}, i32 {operand.size}, i32 {offset})")
            self.emit(f"br label %{inside}_checked")
            self.lines.append(f"{inside}_checked:")
            offset = self.value(f"phi i32 [{offset}, %{inside}_direct], [{mapped}, %{inside}_alias]")
        else:
            for base, mapped, length in self.memory_aliases:
                if operand.size > length:
                    continue
                relative = self.value(f"sub i32 {address}, {base}")
                in_range = self.value(f"icmp ule i32 {relative}, {length - operand.size}")
                backing = self.value(f"add i32 {relative}, {mapped}")
                offset = self.value(f"select i1 {in_range}, i32 {backing}, i32 {offset}")
        valid = self.value(f"icmp ule i32 {offset}, {self.memory_size - operand.size}")
        if alignment > 1:
            low = self.value(f"and i32 {offset}, {alignment - 1}")
            aligned = self.value(f"icmp eq i32 {low}, 0")
            valid = self.value(f"and i1 {valid}, {aligned}")
        rom = [(i, base, data) for i, (base, data) in enumerate(self.readonly)
               if len(data) >= operand.size and base % alignment == 0] if op == "LOAD" else []
        failure = f"%{inside}_fault" if self.fast_memory and self.diagnose_memory else "%bad_memory"
        self.branch(valid, f"%{inside}", f"%{inside}_ro0" if rom else failure)
        if failure != "%bad_memory":
            self.lines.append(f"{inside}_fault:")
            self.emit(f"store i32 {self.insn.pc}, ptr %fault_pc, align 4")
            self.emit(f"store i32 {address}, ptr %fault_address, align 4")
            self.emit(f"store i32 {operand.size}, ptr %fault_size, align 4")
            self.emit("br label %bad_memory")
        self.lines.append(f"{inside}:")
        extended = self.value(f"zext i32 {offset} to i64")
        ptr = self.value(f"getelementptr i8, ptr %memory, i64 {extended}")
        if op == "LOAD":
            self.write(dest, self.value(f"load {dest.ty}, ptr {ptr}, align 1"))
            if rom:
                self.read_rom(rom, inside, address, dest, alignment, failure)
        else:
            self.emit(f"store {operand.ty} {self.read(operand)}, ptr {ptr}, align 1")

    def read_rom(self, rom, label, address, dest, alignment, failure):
        merge = f"%{label}_join"
        self.emit(f"br label {merge}")
        if self.compact_rom:
            self.rom_readers.setdefault(dest.size, (rom, alignment))
            self.lines.append(f"{label}_ro0:")
            result_type = f"{{ {dest.ty}, i1 }}"
            result = self.value(f"call {result_type} @guest_read_ro{dest.size}(i32 {address})")
            valid = self.value(f"extractvalue {result_type} {result}, 1")
            self.branch(valid, f"%{label}_copy", failure)
            self.lines.append(f"{label}_copy:")
            self.write(dest, self.value(f"extractvalue {result_type} {result}, 0"))
            self.emit(f"br label {merge}")
            self.lines.append(f"{label}_join:")
            return
        for index, (region, base, data) in enumerate(rom):
            self.lines.append(f"{label}_ro{index}:")
            offset = self.value(f"sub i32 {address}, {base}")
            valid = self.value(f"icmp ule i32 {offset}, {len(data) - dest.size}")
            if alignment > 1:
                low = self.value(f"and i32 {offset}, {alignment - 1}")
                aligned = self.value(f"icmp eq i32 {low}, 0")
                valid = self.value(f"and i1 {valid}, {aligned}")
            next_check = f"%{label}_ro{index + 1}" if index + 1 < len(rom) else failure
            load_label = f"{label}_read{index}"
            self.branch(valid, f"%{load_label}", next_check)
            self.lines.append(f"{load_label}:")
            ix = self.value(f"zext i32 {offset} to i64")
            ptr = self.value(f"getelementptr i8, ptr @guest_ro{region}, i64 {ix}")
            self.write(dest, self.value(f"load {dest.ty}, ptr {ptr}, align 1"))
            self.emit(f"br label {merge}")
        self.lines.append(f"{label}_join:")

    def render_alias_reader(self):
        self.lines.extend([
            "define internal i32 @guest_alias_offset(i32 %address, i32 %width, i32 %unmapped) cold noinline {",
            "entry:",
        ])
        offset = "%unmapped"
        for base, mapped, length in self.memory_aliases:
            relative = self.value(f"sub i32 %address, {base}")
            remaining = self.value(f"sub i32 {length}, %width")
            fits = self.value(f"icmp ule i32 {relative}, {remaining}")
            width_ok = self.value(f"icmp ule i32 %width, {length}")
            fits = self.value(f"and i1 {fits}, {width_ok}")
            backing = self.value(f"add i32 {relative}, {mapped}")
            offset = self.value(f"select i1 {fits}, i32 {backing}, i32 {offset}")
        self.emit(f"ret i32 {offset}")
        self.lines.append("}")

    def render_rom_readers(self):
        for size, (regions, alignment) in sorted(self.rom_readers.items()):
            if self.indexed_rom:
                self.render_indexed_rom_reader(size, regions, alignment)
                continue
            integer = f"i{8 * size}"
            result_type = f"{{ {integer}, i1 }}"
            self.lines.append(f"define internal {result_type} @guest_read_ro{size}(i32 %address) noinline {{")
            for index, (region, base, data) in enumerate(regions):
                self.lines.append(f"region{index}:")
                offset = self.value(f"sub i32 %address, {base}")
                valid = self.value(f"icmp ule i32 {offset}, {len(data) - size}")
                if alignment > 1:
                    low = self.value(f"and i32 {offset}, {alignment - 1}")
                    aligned = self.value(f"icmp eq i32 {low}, 0")
                    valid = self.value(f"and i1 {valid}, {aligned}")
                otherwise = f"%region{index + 1}" if index + 1 < len(regions) else "%missing"
                self.branch(valid, f"%read{index}", otherwise)
                self.lines.append(f"read{index}:")
                ix = self.value(f"zext i32 {offset} to i64")
                ptr = self.value(f"getelementptr i8, ptr @guest_ro{region}, i64 {ix}")
                value = self.value(f"load {integer}, ptr {ptr}, align 1")
                aggregate = self.value(f"insertvalue {result_type} {{ {integer} 0, i1 true }}, {integer} {value}, 0")
                self.emit(f"ret {result_type} {aggregate}")
            self.lines.append("missing:")
            self.emit(f"ret {result_type} zeroinitializer")
            self.lines.append("}")

    def render_indexed_rom_reader(self, size, regions, alignment):
        integer = f"i{8 * size}"
        result = f"{{ {integer}, i1 }}"
        row = "{ i32, i32, i32, ptr }"
        intervals = readonly_intervals(regions, size)
        table = f"[{len(intervals)} x {row}]"
        self.lines.append(f"@guest_ro_index{size} = private constant {table} [")
        self.lines.append(",\n".join(f"  {row} {{ i32 {first}, i32 {last}, i32 {base}, ptr @guest_ro{region} }}"
                                    for first, last, base, region in intervals))
        self.lines.extend([
            "]", f"define internal {result} @guest_read_ro{size}(i32 %address) noinline {{", "entry:",
        ])
        if alignment > 1:
            low = self.value(f"and i32 %address, {alignment - 1}")
            self.branch(self.value(f"icmp eq i32 {low}, 0"), "%search", "%missing")
        else:
            self.emit("br label %search")
        self.lines.append("search:")
        self.emit("%lo = phi i32 [0, %entry], [%next, %above], [%lo, %below]")
        self.emit(f"%hi = phi i32 [{len(intervals)}, %entry], [%hi, %above], [%mid, %below]")
        self.branch(self.value("icmp ult i32 %lo, %hi"), "%lookup", "%missing")
        self.lines.append("lookup:")
        distance = self.value("sub i32 %hi, %lo")
        half = self.value(f"lshr i32 {distance}, 1")
        self.emit(f"%mid = add i32 %lo, {half}")
        record = self.value(f"getelementptr inbounds {table}, ptr @guest_ro_index{size}, i32 0, i32 %mid")
        first = self.value(f"load i32, ptr {record}, align 4")
        self.branch(self.value(f"icmp ult i32 %address, {first}"), "%below", "%check_end")
        self.lines.extend(["below:", "  br label %search", "check_end:"])
        end_pointer = self.value(f"getelementptr inbounds {row}, ptr {record}, i32 0, i32 1")
        last = self.value(f"load i32, ptr {end_pointer}, align 4")
        self.branch(self.value(f"icmp ugt i32 %address, {last}"), "%above", "%read")
        self.lines.extend(["above:", "  %next = add i32 %mid, 1", "  br label %search", "read:"])
        base_pointer = self.value(f"getelementptr inbounds {row}, ptr {record}, i32 0, i32 2")
        base = self.value(f"load i32, ptr {base_pointer}, align 4")
        data_pointer = self.value(f"getelementptr inbounds {row}, ptr {record}, i32 0, i32 3")
        data = self.value(f"load ptr, ptr {data_pointer}")
        offset = self.value(f"sub i32 %address, {base}")
        ix = self.value(f"zext i32 {offset} to i64")
        ptr = self.value(f"getelementptr i8, ptr {data}, i64 {ix}")
        value = self.value(f"load {integer}, ptr {ptr}, align 1")
        found = self.value(f"insertvalue {result} {{ {integer} 0, i1 true }}, {integer} {value}, 0")
        self.emit(f"ret {result} {found}")
        self.lines.append("missing:")
        self.emit(f"ret {result} zeroinitializer")
        self.lines.append("}")

    def readonly_range_pages(self):
        intervals = readonly_intervals([(i, base, data) for i, (base, data) in enumerate(self.readonly)], 1)
        first_page = intervals[0][0] >> 8
        page_count = (intervals[-1][1] >> 8) - first_page + 1
        if page_count > 16384 or len(self.readonly) >= 65536:
            return None
        pages = [0] * page_count
        for first, last, _, region in intervals:
            for page in range((first + 255) >> 8, (last + 1) >> 8):
                pages[page - first_page] = region + 1
        return first_page, pages

    def render_readonly_range_index(self, first, pages):
        page_type = f"[{len(pages)} x i16]"
        row = "{ i32, i32, ptr }"
        region_type = f"[{len(self.readonly) + 1} x {row}]"
        self.lines.extend([
            f"@guest_range_pages = private constant {page_type} [" + ", ".join(f"i16 {value}" for value in pages) + "]",
            f"@guest_range_regions = private constant {region_type} [{row} zeroinitializer,\n" +
            ",\n".join(f"  {row} {{ i32 {base}, i32 {len(data)}, ptr @guest_ro{i} }}"
                        for i, (base, data) in enumerate(self.readonly)) + "\n]",
        ])
        return page_type, row, region_type

    def render_readonly_ranges(self):
        index = self.readonly_range_pages() if self.indexed_ranges and self.readonly else None
        if index:
            first, pages = index
            page_type, row, region_type = self.render_readonly_range_index(first, pages)
        self.lines.extend(["define ptr @guest_readonly_range(i32 %address, i32 %size) noinline {", "entry:"])
        if not self.readonly:
            self.emit("ret ptr null")
            self.lines.append("}")
            return
        size = self.value("zext i32 %size to i64")
        nonempty = self.value("icmp ne i32 %size, 0")
        self.branch(nonempty, "%range_page" if index else "%region0", "%missing")
        if index:
            self.lines.append("range_page:")
            page = self.value("lshr i32 %address, 8")
            page_offset = self.value(f"sub i32 {page}, {first}")
            self.branch(self.value(f"icmp ult i32 {page_offset}, {len(pages)}"), "%page_entry", "%region0")
            self.lines.append("page_entry:")
            pointer = self.value(f"getelementptr inbounds {page_type}, ptr @guest_range_pages, i32 0, i32 {page_offset}")
            region = self.value(f"load i16, ptr {pointer}, align 2")
            self.branch(self.value(f"icmp ne i16 {region}, 0"), "%page_range", "%region0")
            self.lines.append("page_range:")
            slot = self.value(f"zext i16 {region} to i32")
            entry = self.value(f"getelementptr inbounds {region_type}, ptr @guest_range_regions, i32 0, i32 {slot}")
            base = self.value(f"load i32, ptr {entry}, align 4")
            length_ptr = self.value(f"getelementptr inbounds {row}, ptr {entry}, i32 0, i32 1")
            length = self.value(f"load i32, ptr {length_ptr}, align 4")
            offset = self.value(f"sub i32 %address, {base}")
            widened = self.value(f"zext i32 {offset} to i64")
            end = self.value(f"add i64 {widened}, {size}")
            limit = self.value(f"zext i32 {length} to i64")
            self.branch(self.value(f"icmp ule i64 {end}, {limit}"), "%page_found", "%region0")
            self.lines.append("page_found:")
            data_ptr = self.value(f"getelementptr inbounds {row}, ptr {entry}, i32 0, i32 2")
            data = self.value(f"load ptr, ptr {data_ptr}")
            self.emit(f"ret ptr {self.value(f'getelementptr i8, ptr {data}, i64 {widened}')}")
        for index, (base, data) in enumerate(self.readonly):
            self.lines.append(f"region{index}:")
            offset = self.value(f"sub i32 %address, {base}")
            widened = self.value(f"zext i32 {offset} to i64")
            end = self.value(f"add i64 {widened}, {size}")
            fits = self.value(f"icmp ule i64 {end}, {len(data)}")
            otherwise = f"%region{index + 1}" if index + 1 < len(self.readonly) else "%missing"
            self.branch(fits, f"%found{index}", otherwise)
            self.lines.append(f"found{index}:")
            pointer = self.value(f"getelementptr i8, ptr @guest_ro{index}, i64 {widened}")
            self.emit(f"ret ptr {pointer}")
        self.lines.append("missing:")
        self.emit("ret ptr null")
        self.lines.append("}")

    def indirect(self, op, target):
        if target != self.regs["pc"]:
            raise ValueError("expected a P-code write to PC before indirect flow")
        if self.shared_indirect_calls:
            self.emit(f"store i32 {self.insn.pc}, ptr %control_site, align 4")
        if op == "RETURN":
            if self.shared_returns:
                self.has_return_dispatch = True
                self.emit("br label %guest_return")
            else:
                self.dispatch_pc(self.return_targets, return_to_host=self.root_return)
        elif op == "BRANCHIND" and self.insn.pc not in self.computed_branches:
            self.dispatch_pc((), return_to_host=True)
        elif op == "CALLIND" and self.shared_indirect_calls and self.insn.pc not in self.computed_branches:
            self.has_call_dispatch = True
            self.emit("br label %guest_virtual_call")
        else:
            self.dispatch_pc(self.computed_branches.get(self.insn.pc, self.indirect_entries))

    def dispatch_pc(self, targets, return_to_host=False, table=None):
        val = self.read(self.regs["pc"])
        mode = self.value(f"zext i8 {self.read(self.regs['TB'])} to i32")
        key = self.value(f"or i32 {val}, {mode}")
        cases = [(pc | (self.code[pc].mode if pc in self.code else self.stop_addresses[pc]), self.label(pc))
                 for pc in sorted(set(targets))]
        self.emit_dispatch(key, cases, return_to_host, table)

    def emit_dispatch(self, key, cases, return_to_host=False, table=None):
        if self.indexed_dispatch and table and len(cases) >= 2:
            first = min(pc for pc, _ in cases)
            limit = max(pc for pc, _ in cases) + 1
            if 0 <= first < limit <= 1 << 32 and limit - first <= 1 << 21 and len(cases) < 1 << 16:
                self.emit_indexed_dispatch(key, cases, return_to_host, table, first, limit)
                return
        if return_to_host:
            cases = [*cases, (self.return_pc, "%done")]
        rows = (f"i32 {pc}, label {label}" for pc, label in cases)
        self.emit(f"switch i32 {key}, label %bad_target [\n    " + "\n    ".join(rows) + "\n  ]")

    def emit_indexed_dispatch(self, key, cases, return_to_host, table, first, limit):
        # Zero designates the original rejection path for holes in the guest address range.
        indices = [0] * (limit - first)
        labels = ["%bad_target"]
        for pc, name in cases:
            indices[pc - first] = len(labels)
            labels.append(name)
        index_type = f"[{len(indices)} x i16]"
        labels_type = f"[{len(labels)} x ptr]"
        pages = (", ".join(f"i16 {value}" for value in indices[start:start + 64])
                 for start in range(0, len(indices), 64))
        self.dispatch_tables.extend([
            f"@{table}_index = private unnamed_addr constant {index_type} [\n  " + ",\n  ".join(pages) + "\n]",
            f"@{table}_destinations = private constant {labels_type} [\n  " +
            ",\n  ".join(f"ptr blockaddress(@translated, {name})" for name in labels) + "\n]",
        ])
        if return_to_host:
            to_host = self.value(f"icmp eq i32 {key}, {self.return_pc}")
            self.branch(to_host, "%done", f"%{table}_bounds")
            self.lines.append(f"{table}_bounds:")
        offset = self.value(f"sub i32 {key}, {first}")
        in_range = self.value(f"icmp ult i32 {offset}, {len(indices)}")
        self.branch(in_range, f"%{table}_lookup", "%bad_target")
        self.lines.append(f"{table}_lookup:")
        index_ptr = self.value(f"getelementptr inbounds {index_type}, ptr @{table}_index, i32 0, i32 {offset}")
        slot = self.value(f"load i16, ptr {index_ptr}, align 2")
        target_index = self.value(f"zext i16 {slot} to i32")
        target_ptr = self.value(f"getelementptr inbounds {labels_type}, ptr @{table}_destinations, i32 0, i32 {target_index}")
        target = self.value(f"load ptr, ptr {target_ptr}")
        self.emit(f"indirectbr ptr {target}, [" + ", ".join(f"label {name}" for name in labels) + "]")

    def shift(self, operation, kind, value, amount, bits):
        if amount.space == "const" and amount.address < bits:
            return self.value(f"{operation} {kind} {value}, {amount.address}")
        fill = self.value(f"ashr {kind} {value}, {bits - 1}") if operation == "ashr" else "0"
        if amount.space == "const":
            return fill
        count = self.read(amount)
        in_range = self.value(f"icmp ult {amount.ty} {count}, {bits}")
        safe = self.value(f"select i1 {in_range}, {amount.ty} {count}, {amount.ty} 0")
        if amount.ty != kind:
            conversion = "zext" if amount.size * 8 < bits else "trunc"
            safe = self.value(f"{conversion} {amount.ty} {safe} to {kind}")
        shifted = self.value(f"{operation} {kind} {value}, {safe}")
        return self.value(f"select i1 {in_range}, {kind} {shifted}, {kind} {fill}")

    def arithmetic(self, op, dest, args):
        if dest is None or not args or (not self.pc_written and any(arg.name == "pc" for arg in args)):
            raise ValueError(f"unsupported operands for {op}")
        x = self.read(args[0])
        kind = args[0].ty
        if op == "COPY" and kind == dest.ty:
            result = x
        elif op in ("INT_LEFT", "INT_RIGHT", "INT_SRIGHT") and kind == dest.ty:
            result = self.shift(BINARY[op], kind, x, args[1], dest.size * 8)
        elif op in BINARY and kind == args[1].ty == dest.ty:
            result = self.value(f"{BINARY[op]} {kind} {x}, {self.read(args[1])}")
        elif op in FLOAT_BINARY and kind == args[1].ty == dest.ty == "i32":
            left = self.value(f"bitcast i32 {x} to float")
            right = self.value(f"bitcast i32 {self.read(args[1])} to float")
            value = self.value(f"{FLOAT_BINARY[op]} float {left}, {right}")
            result = self.value(f"bitcast float {value} to i32")
        elif op == "TRUNC" and kind == dest.ty == "i32":
            value = self.value(f"bitcast i32 {x} to float")
            intrinsic = "@llvm.fptosi.sat.i32.f32"
            self.intrinsics.add(f"declare i32 {intrinsic}(float)")
            result = self.value(f"call i32 {intrinsic}(float {value})")
        elif op in ("INT_ZEXT", "INT_SEXT") and args[0].size < dest.size:
            extend = "zext" if op == "INT_ZEXT" else "sext"
            result = self.value(f"{extend} {kind} {x} to {dest.ty}")
        elif op in COMPARE and kind == args[1].ty:
            predicate = self.value(f"icmp {COMPARE[op]} {kind} {x}, {self.read(args[1])}")
            result = self.value(f"zext i1 {predicate} to {dest.ty}")
        elif op == "LZCOUNT" and kind == dest.ty:
            fn = f"@llvm.ctlz.{kind}"
            self.intrinsics.add(f"declare {kind} {fn}({kind}, i1)")
            result = self.value(f"call {kind} {fn}({kind} {x}, i1 false)")
        elif op == "INT_NEGATE" and kind == dest.ty:
            result = self.value(f"xor {kind} {x}, -1")
        elif op == "BOOL_NEGATE" and kind == dest.ty == "i8":
            result = self.value(f"xor {kind} {x}, 1")
        elif op in OVERFLOW and kind == args[1].ty:
            fn = f"@llvm.{OVERFLOW[op]}.with.overflow.{kind}"
            pair = f"{{ {kind}, i1 }}"
            self.intrinsics.add(f"declare {pair} {fn}({kind}, {kind})")
            val = self.value(f"call {pair} {fn}({kind} {x}, {kind} {self.read(args[1])})")
            flag = self.value(f"extractvalue {pair} {val}, 1")
            result = self.value(f"zext i1 {flag} to {dest.ty}")
        elif (op == "SUBPIECE" and args[1].space == "const"
              and args[1].address + dest.size <= args[0].size and dest.size < args[0].size):
            shifted = self.value(f"lshr {kind} {x}, {args[1].address * 8}")
            result = self.value(f"trunc {kind} {shifted} to {dest.ty}")
        else:
            raise ValueError(f"unsupported P-code operation {op}")
        self.write(dest, result)

    def render(self):
        for index, (_, data) in enumerate(self.readonly):
            encoded = "".join(f"\\{byte:02X}" for byte in data)
            self.lines.append(f'@guest_ro{index} = private constant [{len(data)} x i8] c"{encoded}", align 4')
        self.lines.extend(["define i32 @translated(ptr %state) {", "entry:"])
        self.emit("%memory = getelementptr i32, ptr %state, i32 17")
        if self.diagnose_memory:
            for field in ("pc", "address", "size"):
                self.emit(f"%fault_{field} = alloca i32, align 4")
        if self.shared_indirect_calls:
            self.emit("%control_site = alloca i32, align 4")
            self.emit("store i32 0, ptr %control_site, align 4")
        for name, n in self.allocations.values():
            self.emit(f"{name} = alloca {n.ty}, align 4")
        for name in sorted(self.regs.keys() & GPRS.keys()):
            n = self.regs[name]
            self.write(n, self.value(f"load i32, ptr {self.state(GPRS[name])}, align 4"))
        if "fpscr" in self.regs:
            # With no guest writes, FPSCR keeps its reset rounding mode and control bits.
            self.write(self.regs["fpscr"], "0")
        if self.save_vfp:
            for name in sorted(self.regs.keys() & VFP_SAVED.keys()):
                node = self.regs[name]
                if node.size != 8:
                    raise ValueError(f"invalid VFP register width for {name}")
                offset = self.memory_size + 8 * VFP_SAVED[name]
                ptr = self.value(f"getelementptr i8, ptr %memory, i64 {offset}")
                self.write(node, self.value(f"load i64, ptr {ptr}, align 4"))
        initial_cpsr = self.value(f"load i32, ptr {self.state(16)}, align 4")
        for name, bit in FLAGS.items():
            if name not in self.regs:
                continue
            word = self.value(f"lshr i32 {initial_cpsr}, {bit}")
            bit_value = self.value(f"trunc i32 {word} to i1")
            self.write(self.regs[name], self.value(f"zext i1 {bit_value} to i8"))
        mode = self.value(f"and i32 {initial_cpsr}, 32")
        if self.resume_entries:
            pc = self.read(self.regs["pc"])
            mode_bit = self.value(f"lshr i32 {mode}, 5")
            aligned = self.value(f"and i32 {pc}, 1")
            viable = self.value(f"icmp eq i32 {aligned}, 0")
            self.branch(viable, "%resume", "%bad_target")
            self.lines.append("resume:")
            key = self.value(f"or i32 {pc}, {mode_bit}")
            entries = (self.entry, *self.resume_entries)
            cases = [(pc | self.code[pc].mode, self.label(pc)) for pc in entries]
            self.emit_dispatch(key, cases, table="resume_dispatch")
        else:
            wrong_mode = self.value(f"icmp ne i32 {mode}, {32 * self.code[self.entry].mode}")
            self.branch(wrong_mode, "%bad_target", self.label(self.entry))
        for self.insn in self.code.values():
            if self.insn.pc not in self.stop_addresses:
                self.render_instruction()
        if self.has_return_dispatch:
            self.lines.append("guest_return:")
            self.dispatch_pc(self.return_targets, return_to_host=self.root_return, table="return_dispatch")
        if self.has_call_dispatch:
            self.lines.append("guest_virtual_call:")
            self.dispatch_pc(self.indirect_entries, table="virtual_dispatch")
        for address, mode in self.stop_addresses.items():
            self.lines.append(f"pc{address:x}:")
            self.write(self.regs["pc"], str(address))
            self.write(self.regs["TB"], str(mode))
            self.emit("br label %done")
        self.lines.append("done:")
        for name in sorted(self.regs.keys() & GPRS.keys()):
            val = self.read(self.regs[name])
            self.emit(f"store i32 {val}, ptr {self.state(GPRS[name])}, align 4")
        if self.save_vfp:
            for name in sorted(self.regs.keys() & VFP_SAVED.keys()):
                offset = self.memory_size + 8 * VFP_SAVED[name]
                ptr = self.value(f"getelementptr i8, ptr %memory, i64 {offset}")
                self.emit(f"store i64 {self.read(self.regs[name])}, ptr {ptr}, align 4")
        preserved_mask = sum(1 << bit for name, bit in FLAGS.items() if name not in self.regs)
        cpsr = self.value(f"and i32 {initial_cpsr}, {preserved_mask}") if preserved_mask else "0"
        for name, bit in FLAGS.items():
            if name not in self.regs:
                continue
            word = self.value(f"zext i8 {self.read(self.regs[name])} to i32")
            flag = self.value(f"shl i32 {word}, {bit}")
            cpsr = self.value(f"or i32 {cpsr}, {flag}")
        self.emit(f"store i32 {cpsr}, ptr {self.state(16)}, align 4")
        self.lines.extend(["  ret i32 0", "bad_memory:"])
        if self.diagnose_memory:
            self.intrinsics.add("declare void @guest_memory_fault(i32, i32, i32)")
            values = [self.value(f"load i32, ptr %fault_{field}, align 4") for field in ("pc", "address", "size")]
            args = ", ".join(f"i32 {value}" for value in values)
            self.emit(f"call void @guest_memory_fault({args})")
        self.lines.extend(["  ret i32 1", "bad_target:"])
        if self.shared_indirect_calls:
            self.intrinsics.add("declare void @guest_control_fault(i32, i32, i32)")
            site = self.value("load i32, ptr %control_site, align 4")
            self.emit(f"call void @guest_control_fault(i32 {site}, i32 {self.read(self.regs['pc'])}, "
                      f"i32 {self.read(self.regs['lr'])})")
        self.lines.extend(["  ret i32 2", "}", *sorted(self.intrinsics), *self.dispatch_tables])
        if self.fast_memory and self.memory_aliases:
            self.render_alias_reader()
        self.render_rom_readers()
        if self.export_readonly_ranges:
            self.render_readonly_ranges()
        return "\n".join(self.lines) + "\n"

    def call_memcpy(self):
        self.intrinsics.add("declare i32 @guest_memcpy(ptr, i32, i32, i32)")
        arguments = ", ".join(f"i32 {self.read(self.regs[name])}" for name in ("r0", "r1", "r2"))
        status = self.value(f"call i32 @guest_memcpy(ptr %memory, {arguments})")
        success = self.value(f"icmp eq i32 {status}, 0")
        # memcpy returns its destination, already in R0 at the call boundary.
        self.write(self.regs["TB"], str(self.code[self.insn.next].mode))
        self.branch(success, self.label(self.insn.next), "%bad_memory")

    def direct(self, op, args, next_label):
        target = args[0]
        if target.space != "ram":
            raise ValueError("unsupported control destination space")
        address = target.address
        if self.insn.pc in self.stop_calls:
            if op != "CALL" or address != self.stop_calls[self.insn.pc]:
                raise ValueError(f"unexpected call boundary at {self.insn.pc:#x}")
            self.write(self.regs["pc"], str(address))
            self.emit("br label %done")
            return
        if op == "CALL" and address == self.memcpy_stub:
            self.call_memcpy()
            return
        if op == "CALL" and address in self.unavailable_calls:
            self.emit("br label %bad_target")
            return
        resolved = self.call_bindings.get(address, address) if op == "CALL" else address
        if resolved not in self.code and resolved not in self.stop_addresses:
            raise ValueError(f"unbound static destination {address:#x}")
        target_mode = self.code[resolved].mode if resolved in self.code else self.stop_addresses[resolved]
        if target_mode != self.insn.mode and resolved == address:
            if op != "CALL" or not any(
                    kind == "COPY" and dest.name == "TB" and inputs[0].space == "const"
                    and inputs[0].address == target_mode
                    for kind, dest, inputs, _ in self.insn.ops):
                raise ValueError("unbound direct branch mode change")
        if op == "CBRANCH":
            self.branch(self.condition(args[1]), self.label(resolved), next_label)
        else:
            self.emit(f"br label {self.label(resolved)}")

    def operation(self, op, dest, args, user, index, next_label):
        if op in DIRECT:
            self.direct(op, args, next_label() if op == "CBRANCH" else None)
            return True
        if op in INDIRECT:
            self.indirect(op, args[0])
            return True
        if op == "CALLOTHER":
            if (user == "VectorUnsignedToFloat" and dest is not None and len(args) == 3
                    and dest.ty == args[1].ty == "i32" and "fpscr" in self.regs):
                operand = self.read(args[1])
                value = self.value(f"uitofp i32 {operand} to float")
                self.write(dest, self.value(f"bitcast float {value} to i32"))
            elif user != "setISAMode" or args[1] != self.regs["TB"]:
                raise ValueError(f"unsupported P-code userop {user}")
            # SLEIGH already wrote TB. The static dispatch consumes it.
        elif op in ("LOAD", "STORE"):
            self.memory(op, dest, args, index)
        else:
            self.arithmetic(op, dest, args)
        return False

    def render_instruction(self):
        insn = self.insn
        ops = insn.ops
        if insn.pc in self.computed_calls:
            reset, mode, value, _ = ops[-2]
            notify, _, inputs, user = ops[-1]
            if (ops[-3][0] != "CALLIND" or reset != "COPY" or mode != self.regs["TB"]
                    or value[0].space != "const" or value[0].address != insn.mode
                    or notify != "CALLOTHER" or user != "setISAMode" or inputs[1] != mode):
                raise ValueError(f"unrecognized interworking call at {insn.pc:#x}")
            # The callee returns through guest LR, which already carries the caller's mode.
            ops = ops[:-2]
        self.pc_written = False
        self.lines.append(f"pc{insn.pc:x}: ; {insn.mnemonic}")
        if insn.pc in self.phase_points:
            self.intrinsics.add("declare void @guest_frame_phase(i32)")
            self.emit(f"call void @guest_frame_phase(i32 {insn.pc})")
        if insn.pc in self.trace_points:
            self.intrinsics.add("declare void @guest_trace(i32, i32, i32, i32, i32, i32)")
            args = ", ".join(f"i32 {self.read(self.regs[name])}" for name in ("r0", "r1", "r2", "r3", "sp"))
            self.emit(f"call void @guest_trace(i32 {insn.pc}, {args})")
        relative = any((op in ("CBRANCH", "BRANCH") and args[0].space == "const")
                       or (op == "CBRANCH" and index + 1 < len(ops))
                       for index, (op, _, args, _) in enumerate(ops))
        # A load can join the RAM and ROM routes. Keep slot semantics at all joins.
        if self.local_ssa and not relative and all(op != "LOAD" for op, *_ in ops):
            self.local_values = {}

        def operation_label(index):
            if not 0 <= index <= len(ops):
                raise ValueError("P-code branch outside the instruction")
            if index == len(ops):
                return self.label(insn.next)
            return f"%pc{insn.pc:x}_op{index}"

        if relative:
            self.emit(f"br label {operation_label(0)}")
        terminated = False
        for index, (op, dest, args, user) in enumerate(ops):
            def next_label():
                return operation_label(index + 1) if relative else self.label(insn.next)

            if relative:
                self.lines.append(operation_label(index)[1:] + ":")
            elif terminated:
                raise ValueError(f"unsupported suffix after P-code branch at {insn.pc:#x}")
            if op in ("CBRANCH", "BRANCH") and args[0].space == "const":
                address = args[0].address
                sign = 1 << (args[0].size * 8 - 1)
                displacement = (address ^ sign) - sign
                if displacement <= 0:
                    raise ValueError("unsupported backward P-code branch")
                target = operation_label(index + displacement)
                if op == "CBRANCH":
                    self.branch(self.condition(args[1]), target, next_label())
                else:
                    self.emit(f"br label {target}")
                terminated = True
            else:
                terminated = self.operation(op, dest, args, user, index, next_label)
            if relative and not terminated:
                self.emit(f"br label {next_label()}")
        if not relative and not terminated:
            self.emit(f"br label {self.label(insn.next)}")
        self.local_values = None


def main():
    source, destination = map(Path, sys.argv[1:])
    try:
        meta, instructions = parse(source)
        result = Lower(meta, instructions).render()
    except ValueError as error:
        raise SystemExit(str(error)) from None
    destination.write_text(result, encoding="ascii")
    ops = {op for insn in instructions.values() for op, *_ in insn.ops}
    print(f"{len(instructions)} instructions, {sum(len(i.ops) for i in instructions.values())} raw ops, "
          f"{len(ops)} op kinds: {', '.join(sorted(ops))}")


if __name__ == "__main__":
    main()
