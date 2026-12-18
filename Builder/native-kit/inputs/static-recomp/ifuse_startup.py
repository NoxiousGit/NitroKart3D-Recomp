"""Translate the reviewed iFuse path from LC_UNIXTHREAD to its first iOS import."""
import argparse
from collections import Counter
from dataclasses import asdict
import hashlib
import json
from pathlib import Path
from random import Random
import struct
import sys

from ifuse_zlib import CPSR_MASK, GUEST_SIZE, IMAGE, IMAGE_SHA256, RECORD, ROOT, load_original, store
from lower import Lower, MEMORY_BASE, parse
from macho_imports import ClassicImage

MAIN_CALL = 0x2a10
MAIN_SLOT = 0x8b01c
CLASS_SLOT = 0x8ddb8
SELECTOR_SLOT = 0x8dcb4
OBJC_CALL = 0x7f750
OBJC_STUB = 0x7fd0c
# Test address for a bound class reference. The witness stops before dispatch.
CLASS_HANDLE = 0x0f000000


def checked_image():
    data = IMAGE.read_bytes()
    if hashlib.sha256(data).hexdigest() != IMAGE_SHA256:
        raise ValueError("unexpected iFuse SHA-256")
    return ClassicImage(data)


def startup_data(image, entry):
    external = image.external_bindings()
    indirect = image.indirect_bindings()
    if indirect[MAIN_SLOT][2] != 0x80000000:
        raise ValueError("expected a local slot for _main")
    main_word, = struct.unpack("<I", image.read_guest(MAIN_SLOT, 4))
    if main_word != entry | 1:
        raise ValueError("startup slot does not point to the translated Thumb entry")
    symbol, addend = external[CLASS_SLOT]
    if (symbol.name, symbol.library, symbol.weak, addend) != (
            "_OBJC_CLASS_$_NSAutoreleasePool",
            "/System/Library/Frameworks/Foundation.framework/Foundation", False, 0):
        raise ValueError("unexpected first receiver relocation")
    _, objc, _ = indirect[OBJC_STUB]
    if (objc.name, objc.library) != ("_objc_msgSend", "/usr/lib/libobjc.A.dylib"):
        raise ValueError("unexpected first service import")
    # Use the relocated receiver word in the guest view without changing iFuse.
    readonly = tuple((address, image.read_guest(address, size)) for address, size in (
        (0x2a24, 4), (MAIN_SLOT, 4), (0x7f780, 8), (SELECTOR_SLOT, 4)))
    readonly += ((CLASS_SLOT, struct.pack("<I", (CLASS_HANDLE + addend) & 0xffffffff)),)
    selector_pointer, = struct.unpack("<I", image.read_guest(SELECTOR_SLOT, 4))
    if image.read_guest(selector_pointer, 6) != b"alloc\0":
        raise ValueError("unexpected first selector")
    return readonly, selector_pointer, {
        "input_sha256": IMAGE_SHA256,
        "entry": hex(image.entry),
        "main_pointer": hex(main_word),
        "external_relocations": [
            {"site": hex(site), **asdict(symbol), "addend": addend}
            for site, (symbol, addend) in sorted(external.items())],
        "indirect_symbols": [
            {"site": hex(site), "section": section.name, "index": index,
             "symbol": None if symbol is None else asdict(symbol)}
            for site, (section, symbol, index) in sorted(indirect.items())],
        "first_receiver": {"site": hex(CLASS_SLOT), "test_address": hex(CLASS_HANDLE)},
        "first_selector": {"site": hex(SELECTOR_SLOT), "name": "alloc", "address": hex(selector_pointer)},
        "first_service": {"callsite": hex(OBJC_CALL), "stub": hex(OBJC_STUB), **asdict(objc)},
    }


def cases(entry):
    random = Random(0x29e0)
    for argc in (0, 1, 2, 7, 16):
        for envc in (0, 1, 5, 15):
            for shift in (0, 4):
                for _ in range(4):
                    memory = bytearray(random.randbytes(GUEST_SIZE))
                    regs = [random.getrandbits(32) for _ in range(16)]
                    offset = 0x2600 + shift
                    regs[13], regs[15] = MEMORY_BASE + offset, entry
                    args = [MEMORY_BASE + 0x100 * i for i in range(1, argc + 1)]
                    env = [MEMORY_BASE + 0x1100 + 0x100 * i for i in range(envc)]
                    values = [argc, *args, 0, *env, 0, MEMORY_BASE + 0x2200, 0]
                    for index, value in enumerate(values):
                        store(memory, offset + index * 4, value)
                    yield regs, random.randrange(16) << 28, memory, argc, envc


def reference(out, start, entry, instructions, readonly, selector):
    sys.path.insert(0, str(ROOT / "out" / "python"))
    import unicorn as uc
    from unicorn import arm_const as arm

    cpu = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
    cpu.ctl_set_cpu_model(arm.UC_CPU_ARM_1176)
    cpu.mem_map(MEMORY_BASE, GUEST_SIZE, uc.UC_PROT_READ | uc.UC_PROT_WRITE)
    load_original(instructions, readonly, uc, cpu, OBJC_STUB)
    gprs = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(13)]
    gprs += [arm.UC_ARM_REG_SP, arm.UC_ARM_REG_LR, arm.UC_ARM_REG_PC]
    visits = Counter()

    def trace(machine, address, size, _):
        mode = machine.reg_read(arm.UC_ARM_REG_CPSR)
        insn = instructions.get(address)
        if insn is None or insn.mode != ((mode >> 5) & 1) or size != len(insn.code):
            raise AssertionError(f"unexpected instruction at {address:#x}")
        if address == entry:
            r0, r1, r2, r3 = (machine.reg_read(reg) for reg in gprs[:4])
            stack = regs[13]
            envp = stack + (argc + 2) * 4
            if (r0, r1, r2, r3) != (argc, stack + 4, envp, envp + (envc + 1) * 4):
                raise AssertionError("invalid arguments at the Darwin ARM/Thumb handoff")
            if machine.reg_read(gprs[13]) != (stack & ~7) or machine.reg_read(gprs[14]) != MAIN_CALL + 4:
                raise AssertionError("invalid aligned stack or return address at _main")
        visits[address] += 1

    cpu.hook_add(uc.UC_HOOK_CODE, trace)
    with (out / "cases.bin").open("wb") as inputs, (out / "windows-armv6.bin").open("wb") as outputs:
        for count, (regs, flags, memory, argc, envc) in enumerate(cases(start), 1):
            inputs.write(RECORD.pack(*regs, flags, memory))
            cpu.reg_write(arm.UC_ARM_REG_CPSR, flags | 0x10)
            for register, value in zip(gprs, regs, strict=True):
                cpu.reg_write(register, value)
            cpu.mem_write(MEMORY_BASE, bytes(memory))
            cpu.emu_start(start, OBJC_STUB, count=150)
            result = [cpu.reg_read(register) for register in gprs]
            cpsr = cpu.reg_read(arm.UC_ARM_REG_CPSR) & CPSR_MASK
            if (result[0], result[1], result[14], result[15], cpsr & 0x20) != (
                    CLASS_HANDLE, selector, (OBJC_CALL + 4) | 1, OBJC_STUB, 0):
                raise AssertionError(f"invalid Objective-C call boundary in case {count}")
            outputs.write(RECORD.pack(*result, cpsr, bytes(cpu.mem_read(MEMORY_BASE, GUEST_SIZE))))
    if visits[entry] != count or visits[OBJC_CALL] != count or len(visits) != len(instructions):
        raise AssertionError("incomplete startup coverage")
    return {
        "reference": f"Unicorn {uc.__version__} ARM1176 Windows", "vectors": count,
        "instructions_reached": len(visits), "instructions_in_ir": len(instructions),
        "guest_memory_bytes": GUEST_SIZE, "record_bytes": RECORD.size,
        "callsite_hits": {hex(site): visits[site] for site in (MAIN_CALL, OBJC_CALL)},
        "registers": "r0-r15 and CPSR NZCV/T",
    }


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("output", type=Path)
    out = cli.parse_args().output
    image = checked_image()
    meta, start = parse(out / "start.pcode.tsv")
    main_meta, body = parse(out / "main_prefix.pcode.tsv")
    if image.entry != meta[0] or meta[3] != main_meta[3] or start.keys() & body.keys():
        raise ValueError("inconsistent startup export")
    instructions = start | body
    readonly, selector, bindings = startup_data(image, main_meta[0])
    summary = reference(out, image.entry, main_meta[0], instructions, readonly, selector)
    source = Lower(meta, instructions, memory_size=GUEST_SIZE, readonly=readonly,
                   indirect_entries=[main_meta[0]], stop_calls={OBJC_CALL: OBJC_STUB}).render()
    for name, data in (("bindings", bindings), ("windows-reference", summary)):
        (out / f"{name}.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    (out / "function.ll").write_text(source, encoding="utf-8")
    print(json.dumps(summary))


if __name__ == "__main__":
    main()
