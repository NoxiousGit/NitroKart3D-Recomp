"""Differential witness for the reviewed zlib code in the local iFuse Mach-O."""
import argparse
from collections import Counter
from pathlib import Path
import hashlib
import json
from random import Random
import struct
import sys

from lower import FLAGS, Lower, MEMORY_BASE, RETURN_PC, parse

IMAGE_SHA256 = "fd8efeb2abe0ef1fc477fc4e7340f7c8ec46db2d0b25dc9f61b4d283044056b5"
ROOT = Path(__file__).resolve().parent
IMAGE = ROOT.parent / "out" / "ios-analysis" / "CBNK1" / "iFuse"
TOUCHHLE_LIBGCC = ROOT.parent / "out" / "reference-ios" / "touchHLE" / "touchHLE_dylibs" / "libgcc_s.1.dylib"
TOUCHHLE_LIBGCC_SHA256 = "d758fbf1ac952532955d62866bd02df55315c0599f64bdd978ff941fccbdcf83"
GUEST_SIZE = 0x4000
MEMCPY_STUB = 0x7fcdc
UMOD_STUB = 0x7f9a0
UMOD_ENTRY = 0x158c
UMOD_TARGETS = tuple(range(0x15c0, 0x16c0, 8))
CPSR_MASK = sum(1 << bit for bit in FLAGS.values())
RECORD = struct.Struct(f"<17I{GUEST_SIZE}s")
LITERAL_RANGES = {
    "bi_flush": ((0x7c514, 0x7c51c),),
    "bi_windup": ((0x7c718, 0x7c720),),
    "adler32": ((0x791dc, 0x791e8),),
    "tr_align": ((0x7c514, 0x7c51c), (0x7c6c0, 0x7c6dc), (0x88274, 0x88278)),
}


def touchhle_armv6():
    fat = TOUCHHLE_LIBGCC.read_bytes()
    if hashlib.sha256(fat).hexdigest() != TOUCHHLE_LIBGCC_SHA256:
        raise ValueError("unexpected touchHLE libgcc SHA-256")
    magic, entries = struct.unpack_from(">2I", fat)
    if magic != 0xcafebabe:
        raise ValueError("expected a Mach-O universal libgcc")
    matches = []
    for index in range(entries):
        cpu, subtype, offset, size, _ = struct.unpack_from(">5I", fat, 8 + 20 * index)
        if cpu == 12 and subtype & 0xffffff == 6:
            matches.append(fat[offset:offset + size])
    if len(matches) != 1:
        raise ValueError("expected a single ARMv6 libgcc slice")
    return matches[0]


def executable_sections(path):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != IMAGE_SHA256:
        raise ValueError("unexpected iFuse SHA-256")
    return image_sections(data, 2)


def image_sections(data, expected_kind):
    magic, cpu, subtype, kind, commands, _, _ = struct.unpack_from("<7I", data)
    if (magic, cpu, subtype & 0xffffff, kind) != (0xfeedface, 12, 6, expected_kind):
        raise ValueError("unexpected ARMv6 Mach-O image kind")
    sections = {}
    command = 28
    for _ in range(commands):
        kind, size = struct.unpack_from("<2I", data, command)
        if kind == 1:
            nsects, = struct.unpack_from("<I", data, command + 48)
            for index in range(nsects):
                section = command + 56 + 68 * index
                name, segment, addr, count, offset = struct.unpack_from("<16s16sIII", data, section)
                key = (segment.rstrip(b"\0"), name.rstrip(b"\0"))
                if key in {(b"__TEXT", b"__text"), (b"__TEXT", b"__const"), (b"__TEXT", b"__symbol_stub4")}:
                    sections[key] = (addr, data[offset:offset + count])
        command += size
    return sections


def store(memory, offset, value, width=4):
    memory[offset:offset + width] = value.to_bytes(width, "little")


def cases(name, entry):
    seed = Random(0x163200)
    for index in range(192):
        memory = bytearray(seed.randbytes(GUEST_SIZE))
        regs = [seed.getrandbits(32) for _ in range(16)]
        regs[13:] = MEMORY_BASE + GUEST_SIZE - 16, RETURN_PC, entry
        state = 0x40 + (index % 4) * 4
        out = 0x2500 + (index % 16)
        regs[0] = MEMORY_BASE + state
        regs[1] = (0, 0xff, 0x100, 0xffff, 0x12345678, regs[1])[index % 6]
        store(memory, state + 8, MEMORY_BASE + out)
        store(memory, state + 0x14, index % 97)
        if name == "adler32":
            lengths = (0, 1, 15, 16, 17, 64, 255, 5551, 5552, 5553, 11104, 11137)
            regs[0] = ((index * 197) % 65521 << 16) | ((index * 17 + 1) % 65521)
            regs[1] = 0 if index % 29 == 0 else MEMORY_BASE + 0x400 + (index % 16)
            regs[2] = lengths[index % len(lengths)]
        if name in {"bi_flush", "bi_windup", "tr_align"}:
            store(memory, state + 0x16b0, seed.getrandbits(16), 2)
            store(memory, state + 0x16b4, index % 17)
        if name == "tr_align":
            store(memory, state + 0x16ac, index % 15 + 1)
        if name == "flush_pending":
            pending_state = 0x200 + (index % 4) * 4
            count, available = ((0, 19), (17, 0), (32, 10), (10, 32), (23, 23))[index % 5]
            store(memory, state + 0x0c, MEMORY_BASE + 0x2000 + index)
            store(memory, state + 0x10, available)
            store(memory, state + 0x14, seed.getrandbits(32))
            store(memory, state + 0x1c, MEMORY_BASE + pending_state)
            store(memory, pending_state + 8, MEMORY_BASE + 0x2400)
            store(memory, pending_state + 0x10, MEMORY_BASE + 0x2400 + index)
            store(memory, pending_state + 0x14, count)
        if name == "inflateEnd":
            internal = 0x200 + (index % 4) * 4
            callback_state = 0x300
            store(memory, state + 0x1c, 0 if index % 5 == 1 else MEMORY_BASE + internal)
            store(memory, state + 0x24, 0 if index % 5 == 2 else 0x791e9)
            store(memory, state + 0x28, MEMORY_BASE + callback_state)
            store(memory, internal + 0x2c, 0 if index % 5 == 3 else MEMORY_BASE + 0x1800)
            store(memory, callback_state + 8, MEMORY_BASE + out)
            store(memory, callback_state + 0x14, index % 97)
            if index % 5 == 0:
                regs[0] = 0
        flags = (seed.randrange(16) << 28) | 0x20
        yield regs, flags, memory


def original_regions(name):
    sections = executable_sections(IMAGE)
    result = []
    for start, end in LITERAL_RANGES.get(name, ()):
        for base, data in sections.values():
            if base <= start < end <= base + len(data):
                result.append((start, data[start - base:end - base]))
                break
        else:
            raise ValueError(f"constant range outside allowed sections at {start:#x}")
    return tuple(result)


def load_original(instructions, readonly, uc, machine, stub):
    addr, data = executable_sections(IMAGE)[b"__TEXT", b"__text"]
    if UMOD_ENTRY in instructions:
        lib_addr, lib_text = image_sections(touchhle_armv6(), 6)[b"__TEXT", b"__text"]
    pages = {pc & ~0xfff for pc in instructions}
    pages.update(pc & ~0xfff for base, data in readonly for pc in range(base, base + len(data)))
    if stub is not None:
        pages.add(stub & ~0xfff)
    for page in sorted(pages):
        machine.mem_map(page, 0x1000)
    for pc, instruction in instructions.items():
        length = len(instruction.code)
        if UMOD_ENTRY <= pc < 0x16d4:
            code = lib_text[pc - lib_addr:pc - lib_addr + length]
        else:
            code = data[pc - addr:pc - addr + length]
        if code != instruction.code or len(code) != length:
            raise AssertionError(f"export does not match original at {pc:#x}")
        machine.mem_write(pc, code)
    for base, data in readonly:
        machine.mem_write(base, data)
    if stub is not None:
        base, stubs = executable_sections(IMAGE)[b"__TEXT", b"__symbol_stub4"]
        offset = stub - base
        if not 0 <= offset <= len(stubs) - 4:
            raise ValueError("binding stub does not belong to the Mach-O stub section")
        machine.mem_write(stub, stubs[offset:offset + 4])
    for page in sorted(pages):
        machine.mem_protect(page, 0x1000, uc.UC_PROT_READ | uc.UC_PROT_EXEC)


def generate_reference(name, directory, entry, instructions, readonly):
    sys.path.insert(0, str(ROOT / "out" / "python"))
    import unicorn as uc
    from unicorn import arm_const as arm

    machine = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
    machine.ctl_set_cpu_model(arm.UC_CPU_ARM_1176)
    machine.mem_map(MEMORY_BASE, GUEST_SIZE, uc.UC_PROT_READ | uc.UC_PROT_WRITE)
    memcpy_stub = MEMCPY_STUB if name == "flush_pending" else None
    umod_stub = UMOD_STUB if name == "adler32" else None
    load_original(instructions, readonly, uc, machine, memcpy_stub or umod_stub)
    gprs = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(13)]
    gprs += [arm.UC_ARM_REG_SP, arm.UC_ARM_REG_LR, arm.UC_ARM_REG_PC]
    visits = Counter()
    previous = None
    called = Counter()
    jump_targets = set()

    def on_instruction(cpu, addr, size, _):
        nonlocal previous
        mode = (cpu.reg_read(arm.UC_ARM_REG_CPSR) >> 5) & 1
        if addr == memcpy_stub:
            if previous != 0x796a0 or mode != 0:
                raise AssertionError("unexpected ARM memcpy call boundary")
            dest, src, length = [cpu.reg_read(reg) for reg in gprs[:3]]
            if any(not MEMORY_BASE <= p <= MEMORY_BASE + GUEST_SIZE - length for p in (src, dest)):
                raise AssertionError("memcpy service escaped the guest arena")
            payload = bytes(cpu.mem_read(src, length))
            cpu.mem_write(dest, payload)
            lr = cpu.reg_read(arm.UC_ARM_REG_LR)
            cpu.reg_write(arm.UC_ARM_REG_PC, lr)
            called["_memcpy"] += 1
            previous = None
            return
        if addr == umod_stub:
            if previous not in (0x791b6, 0x791c0) or mode != 0:
                raise AssertionError("unexpected libgcc branch boundary")
            called[hex(previous)] += 1
            cpu.reg_write(arm.UC_ARM_REG_PC, UMOD_ENTRY)
            previous = None
            return
        if previous == 0x15b8 and addr in UMOD_TARGETS:
            jump_targets.add(hex(addr))
        if addr not in instructions or size != len(instructions[addr].code) or mode != instructions[addr].mode:
            raise AssertionError(f"execution left reviewed Thumb instructions at {addr:#x}")
        if (previous, addr) in {(0x7c5e6, 0x7c4ca), (0x7c6ac, 0x7c4ca),
                                (0x7a704, 0x791e8), (0x7a70c, 0x791e8)}:
            called[hex(previous)] += 1
        visits[addr] += 1
        previous = addr

    machine.hook_add(uc.UC_HOOK_CODE, on_instruction)
    with (directory / "cases.bin").open("wb") as inputs, (directory / "windows-armv6.bin").open("wb") as outputs:
        for count, (regs, flags, memory) in enumerate(cases(name, entry), 1):
            inputs.write(RECORD.pack(*regs, flags, memory))
            machine.reg_write(arm.UC_ARM_REG_CPSR, flags | 0x10)
            for reg, value in zip(gprs, regs, strict=True):
                machine.reg_write(reg, value)
            machine.mem_write(MEMORY_BASE, bytes(memory))
            previous = None
            machine.emu_start(entry | instructions[entry].mode, RETURN_PC, count=200000)
            if machine.reg_read(arm.UC_ARM_REG_PC) != RETURN_PC:
                raise AssertionError(f"{name} did not return in case {count}")
            result = [machine.reg_read(reg) for reg in gprs]
            flags = machine.reg_read(arm.UC_ARM_REG_CPSR) & CPSR_MASK
            outputs.write(RECORD.pack(*result, flags, bytes(machine.mem_read(MEMORY_BASE, GUEST_SIZE))))
    if name == "tr_align" and set(called) != {"0x7c5e6", "0x7c6ac"}:
        raise AssertionError(f"both calls to bi_flush must be exercised: {called}")
    if name == "inflateEnd" and set(called) != {"0x7a704", "0x7a70c"}:
        raise AssertionError(f"both indirect calls must be exercised: {called}")
    if memcpy_stub is not None and called['_memcpy'] != 114:
        raise AssertionError(f"unexpected memcpy call count: {called}")
    if name == "adler32" and (set(called) != {"0x791b6", "0x791c0"} or not jump_targets):
        raise AssertionError(f"missing libgcc call or jump evidence: {called}, {jump_targets}")
    summary = {
        "name": name, "input_sha256": IMAGE_SHA256, "entry": hex(entry),
        "reference": f"Unicorn {uc.__version__} ARM1176 Windows", "vectors": count,
        "instructions_reached": len(visits), "instructions_in_ir": len(instructions),
        "registers": "r0-r15 and CPSR NZCV/T", "record_bytes": RECORD.size,
        "guest_memory_bytes": GUEST_SIZE, "callsite_hits": dict(called), "computed_targets_seen": sorted(jump_targets),
    }
    (directory / "windows-reference.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary))


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("pcode", type=Path)
    cli.add_argument("output", type=Path)
    args = cli.parse_args()
    name = args.pcode.name.removesuffix(".pcode.tsv")
    if name not in {"putShortMSB", "bi_flush", "bi_windup", "tr_align", "inflateEnd", "flush_pending", "adler32"}:
        cli.error("no reviewed test corpus for this function")
    meta, instructions = parse(args.pcode)
    callees = {"tr_align": "bi_flush", "inflateEnd": "putShortMSB", "adler32": "umodsi3"}
    if name in callees:
        _, callee = parse(args.pcode.with_name(callees[name] + ".pcode.tsv"))
        if instructions.keys() & callee.keys():
            raise ValueError("overlapping translated routines")
        instructions.update(callee)
    args.output.mkdir(parents=True, exist_ok=True)
    readonly = original_regions(name)
    indirect = [0x791e8] if name == "inflateEnd" else []
    ir = Lower(meta, instructions, memory_size=GUEST_SIZE, root_return=True,
               readonly=readonly, indirect_entries=indirect,
               memcpy_stub=MEMCPY_STUB if name == "flush_pending" else None,
               call_bindings={UMOD_STUB: UMOD_ENTRY} if name == "adler32" else None,
               computed_branches={0x15b8: UMOD_TARGETS} if name == "adler32" else None,
               unavailable_calls=(0x1834,) if name == "adler32" else ()).render()
    (args.output / "function.ll").write_text(ir, encoding="ascii")
    generate_reference(name, args.output, meta[0], instructions, readonly)


if __name__ == "__main__":
    main()
