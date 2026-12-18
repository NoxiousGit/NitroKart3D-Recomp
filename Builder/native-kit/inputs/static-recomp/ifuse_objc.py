"""Generate the iFuse Objective-C launch graph and its checked runtime bindings."""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import struct
from zipfile import ZipFile

from ifuse_startup import CLASS_SLOT, OBJC_STUB, checked_image, startup_data
from ifuse_zlib import GUEST_SIZE, ROOT, image_sections
from lower import Lower, MEMORY_BASE, parse

POOL_CLASS = MEMORY_BASE + 0x3000
SCREEN_CLASS = MEMORY_BASE + 0x3040
WINDOW_CLASS = MEMORY_BASE + 0x3100
BUNDLE_CLASS = MEMORY_BASE + 0x3140
UIKIT_STUB = 0x7f8e0
STRET_STUB = 0x7fd24
CALLS = {0x7f750: OBJC_STUB, 0x7f75a: OBJC_STUB, 0x7f76a: UIKIT_STUB,
         0x7f456: OBJC_STUB, 0x7f466: OBJC_STUB, 0x7f476: OBJC_STUB, 0x7f484: STRET_STUB,
         0x7f4a0: OBJC_STUB, 0x7f4b6: OBJC_STUB, 0x7f4e0: OBJC_STUB}
IPA_SHA256 = "1694c8a249be4c062e2664b649ada70ee4fc18b4aed4db086b4ce392eff181e1"
LIBSTDCXX_SHA256 = "22bb45b80a1e590ca6f2e0bd07581084ac56b347b0c6005b05ca5551ef27142a"
LIBSTDCXX_BASE = 0x3748a000
HOST_RETURN_PC = 0xfffffff0


def virtual_stream_calls(word, instructions, sites, vtables):
    """Resolve virtual calls using the slot encoded in the original ARM or Thumb load."""
    targets = {}
    for site in sites:
        if instructions[site].mode:
            opcode = word(site) & 0xffff
            load = word(site - 2) & 0xffff
            reg = (opcode >> 3) & 15
            if load & 0xfff8 == 0x4478 and load & 7 != reg:
                # A PC-relative argument adjustment may sit between the load and BLX.
                load = word(site - 4) & 0xffff
            if opcode & 0xff87 != 0x4780 or reg > 7 or load & 0xf83f != 0x6800 | (reg << 3) | reg:
                raise ValueError(f"unexpected Thumb stream virtual call at {site:#x}")
            slot = ((load >> 6) & 31) * 4
        else:
            opcode = word(site)
            if word(site - 4) & 0x0fffffff != 0x01a0e00f or opcode & 0x0ff0f000 != 0x0590f000:
                raise ValueError(f"unexpected ARM stream virtual call at {site:#x}")
            slot = opcode & 0xfff
        entries = set()
        for vtable in vtables:
            pointer = word(vtable + slot)
            entry = pointer & ~1
            if entry not in instructions or instructions[entry].mode != pointer & 1:
                raise ValueError(f"untranslated or mismatched stream target {pointer:#x} at {site:#x}")
            entries.add(entry)
        targets[site] = tuple(sorted(entries))
    return targets


def personality_symbol(out):
    lib = ROOT.parent / "out/reference-ios/touchHLE/touchHLE_dylibs/libstdc++.6.0.9.dylib"
    fat = lib.read_bytes()
    if hashlib.sha256(fat).hexdigest() != LIBSTDCXX_SHA256:
        raise ValueError("unexpected touchHLE libstdc++")
    magic, count = struct.unpack_from(">2I", fat)
    if magic != 0xcafebabe:
        raise ValueError("expected Mach-O fat header")
    slices = struct.iter_unpack(">5I", fat[8:8 + 20 * count])
    offset, size = next((offset, size) for cpu, sub, offset, size, _ in slices
                        if cpu == 12 and sub & 0xffffff == 6)
    image = fat[offset:offset + size]
    command = 28
    ncmds = struct.unpack_from("<I", image, 16)[0]
    for _ in range(ncmds):
        tag, length = struct.unpack_from("<2I", image, command)
        if tag == 2:
            symoff, nsyms, stroff, strsize = struct.unpack_from("<4I", image, command + 8)
            strings = image[stroff:stroff + strsize]
            for name, flags, _, desc, address in struct.iter_unpack("<IBBHI", image[symoff:symoff + nsyms * 12]):
                if flags & 0x0e != 0x0e or not strings.startswith(b"___gxx_personality_sj0\0", name):
                    continue
                base, text = image_sections(image, 6)[b"__TEXT", b"__text"]
                if not base <= address < base + len(text) or desc & 8 or address % 4:
                    raise ValueError("unexpected personality entry in ARMv6 slice")
                (out / "libstdcxx-armv6.macho").write_bytes(image)
                return LIBSTDCXX_BASE + address, {
                    "symbol": "___gxx_personality_sj0", "file_sha256": LIBSTDCXX_SHA256,
                    "slice_sha256": hashlib.sha256(image).hexdigest(), "slice_entry": hex(address),
                    "entry_bytes": text[address - base:address - base + 8].hex(),
                    "guest_base": hex(LIBSTDCXX_BASE), "aot_callable": False,
                }
        command += length
    raise ValueError("no defined ARMv6 personality symbol")


def main(out, bundle_startup, cpp, audio, session=False, display=False, eagl=False, render_init=False,
         p3d=False, vfs=False, vfs_members=False, vfs_inflate=False, vfs_decode=False, vfs_font=False,
         vfs_atlas=False, vfs_texture=False, vfs_fonts=False, vfs_engine=False, vfs_settings=False,
         vfs_preferences=False, vfs_effects=False, vfs_png_header=False, vfs_png_decode=False, vfs_model=False,
         vfs_iff=False, vfs_mesh=False, vfs_title=False, vfs_karts=False, vfs_skin=False, release=False,
         fast_memory=False, local_ssa=False, indexed_rom=False, indexed_dispatch=False, indexed_ranges=False,
         widescreen=False, wide_map=False, view_depth_test=False, portal_view_test=False, world_sky=False,
         wide_course_depth=False, wide_visibility=False):
    if wide_map and not widescreen:
        raise ValueError("full minimap requires widescreen support")
    if (view_depth_test or portal_view_test or world_sky or wide_course_depth) and not widescreen:
        raise ValueError("expanded view changes require widescreen support")
    if wide_visibility and (not portal_view_test or not wide_course_depth):
        raise ValueError("wide visibility requires expanded course projection and portal coordinates")
    if view_depth_test and wide_course_depth:
        raise ValueError("select a single widened draw distance")
    image = checked_image()
    guest_base = 0x31000000 if cpp else MEMORY_BASE
    guest_size = (0x1000000 if vfs_karts else 0x100000 if vfs_fonts else 0x30000 if vfs_decode
                  else 0x20000 if audio else GUEST_SIZE)
    class_delta = guest_base - MEMORY_BASE

    def word(address):
        return struct.unpack("<I", image.read_guest(address, 4))[0]

    def string(address):
        for base, _, _, size, _ in image.segments:
            if base <= address < base + size:
                return image.cstring(image.read_guest(address, min(512, base + size - address)), 0)
        raise ValueError(f"guest string outside image at {address:#x}")

    def section(name):
        result, = (entry for entry in image.sections if entry.name == name)
        return result

    def methods(record):
        address = word(record + 20)
        if address == 0:
            return {}
        stride, count = struct.unpack("<2I", image.read_guest(address, 8))
        if stride != 12 or count > 1024:
            raise ValueError("unsupported ARM32 Objective-C method records")
        return {string(word(address + i)): (word(address + i), string(word(address + i + 4)), word(address + i + 8))
                for i in range(8, 8 + count * stride, stride)}

    meta, start = parse(ROOT / "out/ifuse-startup/start.pcode.tsv")
    main_meta, main_code = parse(out / "main_objc.pcode.tsv")
    delegate_meta, delegate_code = parse(out / "delegate_launch.pcode.tsv")
    units = [("start", meta, start), ("_main", main_meta, main_code),
             ("applicationDidFinishLaunching:", delegate_meta, delegate_code)]
    if bundle_startup:
        for name in ("fuse_thread", "game_init", "manager_create", "save_vfp"):
            function_meta, code = parse(out / f"{name}.pcode.tsv")
            units.append((name, function_meta, code))
    if cpp:
        for name in ("restore_vfp", "operator_new", "PAlloc", "operator_delete", "PFree", "pi_manager_ctor",
                     "base_manager_ctor", "pi_manager_init", "PMemSet", "base_manager_init", "game_app_create",
                     "game_skeleton_ctor", "dispatcher_ctor"):
            function_meta, code = parse(out / f"{name}.pcode.tsv")
            units.append((name, function_meta, code))
        for name in ("audio_ctor_entry", "audio_ctor", "PAllocZ"):
            function_meta, code = parse(out / f"{name}.pcode.tsv")
            units.append((name, function_meta, code))
    audio_unit_start = len(units)
    if audio:
        for name in ("audio_player_open", "audio_device_factory", "audio_device_open", "wave_player_c1",
                     "wave_player_c2", "audio_player_c2", "audio_player_set_device", "wave_device_c1",
                     "wave_device_c2", "audio_device_c2", "audio_set_settings", "PMemCopy", "PMemMove", "PLog2", "PNlz"):
            function_meta, code = parse(out / f"{name}.pcode.tsv")
            units.append((name, function_meta, code))
    if session:
        for source in sorted(out.glob("session_*.pcode.tsv")):
            if not vfs_skin and source.name.startswith("session_skin_"):
                continue
            if p3d and source.name == "session_renderer_p3d_exit.pcode.tsv":
                continue
            if vfs_png_decode and source.name == "session_png_allocate_surface.pcode.tsv":
                continue
            function_meta, code = parse(source)
            name = source.name.removesuffix(".pcode.tsv")
            if vfs_decode and not vfs_font and name == "session_vfs_font_load":
                del code[0x58556]
            units.append((name, function_meta, code))
    reviewed = {}
    for enabled, phase in (
        (p3d, "p3d"), (vfs, "vfs"), (vfs_members, "vfs_members"), (vfs_inflate, "vfs_inflate"),
        (vfs_decode, "vfs_decode"), (vfs_font, "vfs_font"), (vfs_atlas, "vfs_atlas"),
        (vfs_texture, "vfs_texture"), (vfs_fonts, "vfs_fonts"), (vfs_engine, "vfs_engine"),
        (vfs_settings, "vfs_settings"), (vfs_preferences, "vfs_preferences"), (vfs_effects, "vfs_effects"),
        (vfs_png_header, "vfs_png_header"), (vfs_png_decode, "vfs_png_decode"), (vfs_model, "vfs_model"),
        (vfs_iff, "vfs_iff"),
        (vfs_mesh, "vfs_mesh"),
        (vfs_title, "vfs_title"),
        (vfs_karts, "vfs_karts"),
    ):
        if enabled:
            for row in (ROOT / f"ifuse_{phase}_ranges.txt").read_text(encoding="ascii").splitlines():
                name, start, end, mode = row.split()
                reviewed[name] = (int(start, 16), int(end, 16), int(mode))
    if vfs_png_decode:
        del reviewed["session_png_allocate_surface"]
    exported = {name: (region[0], region[2], code[region[0]].mode) for name, region, code in units
                if name in reviewed}
    if any(exported.get(name) != extent for name, extent in reviewed.items()):
        invalid = [name for name, extent in reviewed.items() if exported.get(name) != extent]
        raise ValueError(f"missing or stale reviewed P-code exports: {', '.join(invalid)}")
    instructions = {}
    for name, function_meta, code in units:
        overlap = instructions.keys() & code.keys()
        if overlap:
            raise ValueError(f"overlapping Ghidra export {name}: {min(overlap):#x}")
        if function_meta[3] != meta[3]:
            raise ValueError(f"inconsistent Ghidra export image for {name}")
        instructions.update(code)
    if image.entry != meta[0]:
        raise ValueError("inconsistent Ghidra export regions")
    for pc, insn in instructions.items():
        if insn.code != image.read_guest(pc, len(insn.code)):
            raise ValueError(f"P-code instruction differs from iFuse at {pc:#x}")

    readonly, alloc_selector, prior = startup_data(image, main_meta[0])
    readonly = tuple((entry, data) for entry, data in readonly if entry != CLASS_SLOT)
    external = image.external_bindings()
    indirect = image.indirect_bindings()
    resource_paths = ()
    frame_matrices = ()
    for address, name, library in (
            (STRET_STUB, "_objc_msgSend_stret", "/usr/lib/libobjc.A.dylib"),
            (UIKIT_STUB, "_UIApplicationMain", "/System/Library/Frameworks/UIKit.framework/UIKit")):
        symbol = indirect[address][1]
        if symbol is None or (symbol.name, symbol.library) != (name, library):
            raise ValueError(f"wrong imported service at {address:#x}")

    screen_slot = (0x7f472 + word(0x7f5a0)) & 0xffffffff
    window_slot = (0x7f498 + word(0x7f5b0)) & 0xffffffff
    bundle_slot = (0x7f4d2 + word(0x7f5c0)) & 0xffffffff
    for slot, name, address in ((CLASS_SLOT, "NSAutoreleasePool", POOL_CLASS),
                                (screen_slot, "UIScreen", SCREEN_CLASS),
                                (window_slot, "UIWindow", WINDOW_CLASS),
                                (bundle_slot, "NSBundle", BUNDLE_CLASS)):
        symbol, addend = external[slot]
        if symbol.name != "_OBJC_CLASS_$_" + name or addend:
            raise ValueError(f"wrong class reference for {name}")
        readonly += ((slot, struct.pack("<I", address + class_delta)),)
    selectors = {"ALLOC": alloc_selector}
    for macro, name, literal, pc in (
            ("INIT", "init", 0x7f788, 0x7f75a),
            ("STATUS", "setStatusBarHidden:", 0x7f598, 0x7f452),
            ("IDLE", "setIdleTimerDisabled:", 0x7f59c, 0x7f464),
            ("MAIN_SCREEN", "mainScreen", 0x7f5a4, 0x7f474),
            ("BOUNDS", "bounds", 0x7f5a8, 0x7f480),
            ("INIT_FRAME", "initWithFrame:", 0x7f5b8, 0x7f4ae),
            ("MAIN_BUNDLE", "mainBundle", 0x7f5c8, 0x7f4e0)):
        slot = (pc + word(literal)) & 0xffffffff
        selector = word(slot)
        if string(selector) != name:
            raise ValueError(f"unexpected selector at {slot:#x}")
        selectors[macro] = selector
        readonly += ((slot, image.read_guest(slot, 4)),)
    window_ivar = (0x7f492 + word(0x7f5ac)) & 0xffffffff
    alloc_slot = (0x7f49c + word(0x7f5b4)) & 0xffffffff
    if word(alloc_slot) != alloc_selector or alloc_slot != 0x8dcb4:
        raise ValueError("unexpected UIWindow alloc selector")
    window_global_slot = (0x7f4c4 + word(0x7f5bc)) & 0xffffffff
    if indirect[window_global_slot][2] != 0x80000000:
        raise ValueError("expected a local pointer to the startup window global")
    window_global = word(window_global_slot)
    delegate_global = (0x7f4da + word(0x7f5c4)) & 0xffffffff
    mappings = ((window_global, 0x3800, 4), (delegate_global, 0x3804, 4))
    if any(word(address) or not any(base <= address <= base + size - length and prot & 2
                                   for base, size, _, _, prot in image.segments)
           for address, _, length in mappings):
        raise ValueError("expected zero-initialized writable startup globals")
    for base, size in ((0x7f788, 8), (0x7f594, 56), (window_ivar, 4), (window_global_slot, 4)):
        readonly += ((base, image.read_guest(base, size)),)

    cfstring = (0x7f768 + word(0x7f78c)) & 0xffffffff
    delegate_name = image.read_guest(word(cfstring + 8), word(cfstring + 12)).decode("ascii")
    classlist = section("__DATA,__objc_classlist")
    image_classes = [word(classlist.address + offset) for offset in range(0, classlist.size, 4)]
    delegate, = (address for address in image_classes if string(word(word(address + 16) + 16)) == delegate_name)
    record = word(delegate + 16)
    metaclass = word(delegate)
    superclass = external[delegate + 4][0]
    if (superclass.name != "_OBJC_CLASS_$_NSObject" or
            {"init", "application:didFinishLaunchingWithOptions:"} & methods(record).keys() or
            {"new", "alloc", "allocWithZone:", "initialize"} & methods(word(metaclass + 16)).keys()):
        raise ValueError("delegate inheritance is outside the launcher contract")
    selector, encoding, callback = methods(record)["applicationDidFinishLaunching:"]
    if encoding != "v12@0:4@8" or callback != (delegate_meta[0] | 1):
        raise ValueError("delegate method disagrees with the Ghidra export")
    selectors["LAUNCH"] = selector

    ipa, = (ROOT.parent / "inputs").glob("*v1.7.7*.ipa")
    with ipa.open("rb") as fp:
        if hashlib.file_digest(fp, "sha256").hexdigest() != IPA_SHA256:
            raise ValueError("unexpected startup IPA")
    with ZipFile(ipa) as archive:
        bundle, = (name.removesuffix("Info.plist") for name in archive.namelist()
                   if name.endswith("/iFuse.app/Info.plist"))
        plist = plistlib.loads(archive.read(bundle + "Info.plist"))
        nib = plist.get("NSMainNibFile")
        if nib and any(name.startswith(bundle) and name.rsplit("/", 1)[-1] == nib + ".nib"
                       for name in archive.namelist()):
            raise ValueError("launch needs a UIKit nib loader")

    entries = (0x7f754, 0x7f75e, delegate_meta[0], 0x7f45a, 0x7f46a, 0x7f47a, 0x7f488, 0x7f4a4, 0x7f4ba)
    calls = CALLS.copy()
    bundle_macros = {}
    indirect_targets = [main_meta[0]]
    personality_details = None
    audio_edges = []
    if bundle_startup:
        for macro, name, literal, pc in (
                ("RESOURCE_PATH", "resourcePath", 0x7f5cc, 0x7f4ea),
                ("DELETE_LAST", "stringByDeletingLastPathComponent", 0x7f5d0, 0x7f4f4),
                ("GET_C_STRING", "getCString:", 0x7f5d4, 0x7f502),
                ("APPEND_STRING", "stringByAppendingString:", 0x7f5dc, 0x7f534)):
            slot = (pc + word(literal)) & 0xffffffff
            selector = word(slot)
            if string(selector) != name:
                raise ValueError(f"unexpected selector at {slot:#x}")
            selectors[macro] = selector
            readonly += ((slot, image.read_guest(slot, 4)),)
        app_env = (word(0x7f5d8) + 0x7f528) & 0xffffffff
        save_env = (word(0x7f5e4) + 0x7f54c) & 0xffffffff
        documents = (word(0x7f5e0) + 0x7f536) & 0xffffffff
        if (string(app_env), string(save_env), string(word(documents + 8)), word(documents + 12)) != (
                "FUSEAPPPATH", "FUSEAPP_SAVEPATH", "/Documents/", 11):
            raise ValueError("unexpected startup environment or documents path")
        interval_ivar = (word(0x7f5e8) + 0x7f558) & 0xffffffff
        game_slot = (word(0x7e498) + 0x7e47a) & 0xffffffff
        game_global = word(game_slot)
        if indirect[game_slot][2] != 0x80000000 or word(game_global) != 0:
            raise ValueError("unexpected cold-launch game pointer")
        if word(interval_ivar) + 8 > word(record + 8):
            raise ValueError("animation interval is outside the delegate object")
        for base, size in ((0x7f5cc, 40), (interval_ivar, 4), (0x7e498, 4),
                           (game_slot, 4), (game_global, 4)):
            readonly += ((base, image.read_guest(base, size)),)
        personality_slot = (word(0x7e210) + 0x7e1a8) & 0xffffffff
        personality = indirect[personality_slot][1]
        lsda = (word(0x7e214) + 0x7e1b6) & 0xffffffff
        if personality is None or personality.name != "___gxx_personality_sj0" or word(personality_slot):
            raise ValueError("unexpected personality binding")
        for base, size in ((0x7e210, 12), (personality_slot, 4)):
            readonly += ((base, image.read_guest(base, size)),)
        strlen_stub, setenv_stub, exit_stub, sjlj_stub = 0x7fd84, 0x7fd60, 0x7f9b8, 0x7f8ec
        for address, name in ((strlen_stub, "_strlen"), (setenv_stub, "_setenv"), (exit_stub, "_exit"),
                              (sjlj_stub, "__Unwind_SjLj_Register")):
            symbol = indirect[address][1]
            if symbol is None or symbol.name != name:
                raise ValueError(f"unexpected libc binding at {address:#x}")
        calls.update({0x7f4ea: OBJC_STUB, 0x7f4f6: OBJC_STUB, 0x7f508: OBJC_STUB,
                      0x7f50e: strlen_stub, 0x7f526: setenv_stub, 0x7f536: OBJC_STUB,
                      0x7f53e: OBJC_STUB, 0x7f54a: setenv_stub,
                      0x7e480: 0x7e3f4, 0x7e490: exit_stub, 0x7e1be: sjlj_stub})
        entries += (0x7f4e4, 0x7f4ee, 0x7f4fa, 0x7f50c, 0x7f512, 0x7f52a, 0x7f53a, 0x7f542, 0x7f54e)
        bundle_macros = {"HAS_BUNDLE": 1, "APP_ENV": app_env, "SAVE_ENV": save_env, "DOCUMENTS_STRING": documents,
                         "STRLEN_STUB": strlen_stub, "SETENV_STUB": setenv_stub,
                         "SJLJ_REGISTER_STUB": sjlj_stub, "MANAGER_LSDA": lsda}
    if cpp:
        personality_address, personality_details = personality_symbol(out)
        readonly = tuple((start, data) for start, data in readonly if start not in (personality_slot, game_global))
        readonly += ((personality_slot, struct.pack("<I", personality_address)),)
        pi_vptr = ((word(0x7e184) + 0x7e172) & 0xffffffff) + 8
        virtual_init = word(pi_vptr + 8)
        if virtual_init != 0x7df0b or pi_vptr + 8 in external:
            raise ValueError("unexpected PiSystemManager::Init vtable entry")
        if (word(0x7e188) + 0x7e17e) & 0xffffffff != game_global:
            raise ValueError("unexpected manager singleton slot")
        controls = (word(0x7dfc0) + 0x7df1e) & 0xffffffff
        if controls != 0x8e4a0 or any(image.read_guest(controls, 0x500)):
            raise ValueError("expected writable zero-initialized manager input tables")
        mappings += ((game_global, 0x3808, 4), (controls, 0x1400, 0x500))
        skeleton_vptr = word(0x2aeb0)
        for base, size in ((0x7e184, 8), (0x75244, 4), (0x7dfc0, 12), (0x2af9c, 4),
                           (0x2aeb0, 4), (0x75260, 4), (pi_vptr, 12), (0x389c, 4)):
            readonly += ((base, image.read_guest(base, size)),)
        services = {0x7e1f2: (0x7f8f8, "__Unwind_SjLj_Resume"), 0x7e1f8: (0x7f904, "__Unwind_SjLj_Unregister"),
                    0x7e4b2: (0x7fcd0, "_malloc"), 0x7e4be: (0x7fcd0, "_malloc"),
                    0x7e4a4: (0x7f9c4, "_free")}
        for site in (0x7416c, 0x74212, 0x6e41e, 0x6e78a):
            if site not in instructions:
                continue
            if not any(op == "CALL" and operands[0].address == 0x7f8f8
                       for op, _, operands, _ in instructions[site].ops):
                raise ValueError(f"unexpected original unwind call at {site:#x}")
            services[site] = (0x7f8f8, "__Unwind_SjLj_Resume")
        for site, (stub, name) in services.items():
            symbol = indirect[stub][1]
            if symbol is None or symbol.name != name:
                raise ValueError(f"unexpected C++ import at {site:#x}")
            calls[site] = stub
        if not audio:
            calls[0x388c] = 0x7d274
        entries += (0x7e1c2, 0x7e1fc, 0x7e4b6, 0x7e4a8, 0x7e4c2)
        indirect_targets.append(virtual_init & ~1)
        bundle_macros.update({"HAS_CPP": 1, "PERSONALITY": personality_address, "SJLJ_UNREGISTER_STUB": 0x7f904,
                              "SJLJ_RESUME_STUB": 0x7f8f8, "MALLOC_STUB": 0x7fcd0, "FREE_STUB": 0x7f9c4,
                              "AUDIO_OPEN": 0x7d274, "MANAGER_GLOBAL_OFFSET": 0x3808, "MANAGER_VPTR": pi_vptr,
                              "MANAGER_INIT_ENTRY": virtual_init, "SKELETON_VPTR": skeleton_vptr})
    if audio:
        run_loop = guest_base + 0x31e0
        common_modes_slot = 0x8b174
        if indirect[common_modes_slot][1].name != "_kCFRunLoopCommonModes" or word(common_modes_slot):
            raise ValueError("unexpected CFRunLoop binding")
        readonly += ((common_modes_slot, struct.pack("<I", run_loop)),)
        pointer_section = section("__DATA,__nl_symbol_ptr")
        ranges = ((0x7d35c, 12), (0x7d258, 28), (0x7cf50, 12), (0x7cd7c, 4),
                  (0x71a30, 20), (0x7d0f0, 4), (0x71178, 4), (0x710d0, 80),
                  (pointer_section.address, pointer_section.size))
        readonly += tuple((base, image.read_guest(base, size)) for base, size in ranges)
        bridge_macros = {
            "_AudioQueueNewOutput": "QUEUE_NEW",
            "_AudioQueueAllocateBuffer": "QUEUE_ALLOC",
            "___floatunssidfvfp": "UINT_TO_DOUBLE",
            "___udivsi3": "UDIV",
        }
        if session:
            bridge_macros.update({
                "_AudioSessionInitialize": "SESSION_INIT", "_AudioSessionSetProperty": "SESSION_PROPERTY",
                "_AudioSessionSetActive": "SESSION_ACTIVE", "_AudioQueueStop": "QUEUE_STOP",
                "_AudioQueueDispose": "QUEUE_DISPOSE", "_gettimeofday": "GETTIMEOFDAY",
                "___divsi3": "SDIV",
            })
        if display:
            bridge_macros.update({"_objc_msgSend": "DISPLAY_OBJC", "_objc_msgSend_stret": "DISPLAY_STRET",
                                  "_memcpy": "DISPLAY_MEMCPY"})
        if eagl:
            bridge_macros.update({
                "___muldf3vfp": "MUL_DOUBLE", "___fixdfsivfp": "DOUBLE_TO_INT", "_NSLog": "NSLOG",
                "_glGenFramebuffersOES": "GL_GEN_FBO", "_glGenRenderbuffersOES": "GL_GEN_RBO",
                "_glBindFramebufferOES": "GL_BIND_FBO", "_glBindRenderbufferOES": "GL_BIND_RBO",
                "_glGetRenderbufferParameterivOES": "GL_GET_RBO", "_glRenderbufferStorageOES": "GL_RBO_STORAGE",
                "_glFramebufferRenderbufferOES": "GL_ATTACH_RBO", "_glCheckFramebufferStatusOES": "GL_FBO_STATUS",
                "_glViewport": "GL_VIEWPORT", "_glClear": "GL_CLEAR",
            })
        cuts = {}
        if render_init:
            cuts = {0x5ae78: "P3D::~P3D()", 0x68ee8: "P3DBackend::~P3DBackend()",
                    0x66d2c: "GLES::glStateUpdate"}
            bridge_macros.update({"_glGetString": "GL_STRING", "_glGetIntegerv": "GL_GET_INT",
                                  "_glActiveTexture": "GL_ACTIVE_TEXTURE", "_glMatrixMode": "GL_MATRIX_MODE",
                                  "_glLoadMatrixx": "GL_LOAD_MATRIX"})
        if p3d:
            cuts.pop(0x66d2c)
            if not vfs:
                cuts[0x7782c] = "PVFS::PVFS(char const*)"
            bridge_macros.update({
                "_glEnable": "GL_ENABLE", "_glDisable": "GL_DISABLE",
                "_glEnableClientState": "GL_ENABLE_CLIENT", "_glDisableClientState": "GL_DISABLE_CLIENT",
                "_glClientActiveTexture": "GL_CLIENT_ACTIVE_TEXTURE", "_glShadeModel": "GL_SHADE_MODEL",
                "_glHint": "GL_HINT", "_glFrontFace": "GL_FRONT_FACE", "_glCullFace": "GL_CULL_FACE",
                "_glAlphaFuncx": "GL_ALPHA_FUNC", "_glScissor": "GL_SCISSOR", "_glTexEnvxv": "GL_TEX_ENV_VECTOR",
            })
        if vfs:
            cuts.update({0x2a840: "PFile::OpenVFS (archive lookup after file-open failure)",
                         0x765d8: "PStream::~PStream (exception cleanup)", 0x15860: "Fonts::Init"})
            bridge_macros.update({"_getenv": "VFS_GETENV", "_sprintf": "VFS_SPRINTF",
                                  "_strcpy": "VFS_STRCPY", "_open": "VFS_OPEN", "_read": "VFS_READ"})
        if vfs_members:
            del cuts[0x2a840], cuts[0x15860]
            cuts.update({
                0x7568e: "PMemStream::GetPointer", 0x75650: "PMemStream::PMemStream(void*, long)",
                0x7834c: "PZStream::PZStream(void*, long, int)",
                0x7844c: "PZStream::PZStream(PStream*, int)", 0x7785c: "PZStream::TransferOwnership",
                0x77d20: "PZStream::DoOpen",
            })
            bridge_macros["_lseek"] = "VFS_LSEEK"
        if vfs_inflate:
            del cuts[0x7844c], cuts[0x7785c]
            if 0x7796c not in instructions:
                cuts.update({0x77b68: "PZStream::InitWrite (write mode)", 0x791fe: "deflateEnd (write cleanup)"})
        if vfs_decode:
            del cuts[0x77d20]
            bridge_macros["___umodsi3"] = "VFS_UMOD"
        if vfs_font:
            cuts.update({0x66f80: "GLES::glDeleteTextures (existing atlas cleanup)",
                         0x57e8a: "PSurface::AllocSurface", 0x57590: "PSurface::LoadPOL"})
        if vfs_atlas:
            del cuts[0x57e8a], cuts[0x57590]
            cuts[0x55a00] = "PDrawableSurface::PDrawableSurface (drawable surface variant)"
        if vfs_texture:
            del cuts[0x66f80], cuts[0x765d8]
            cuts.update({address: f"P3D texture conversion for {fmt}" for address, fmt in (
                (0x6ce86, "RGBA4444"), (0x6cc30, "RGBA5551"), (0x6c1e8, "RGB565"),
                (0x6c304, "luminance"), (0x6c4b2, "luminance/alpha"),
                (0x6d216, "RGB888"), (0x6d490, "RGBA8888"),
            )})
            bridge_macros.update({"_glGenTextures": "GL_GEN_TEXTURES", "_glBindTexture": "GL_BIND_TEXTURE",
                                  "_glDeleteTextures": "GL_DELETE_TEXTURES", "_glTexImage2D": "GL_TEX_IMAGE",
                                  "_glCompressedTexImage2D": "GL_COMPRESSED_TEX_IMAGE", "_close": "VFS_CLOSE"})
        if vfs_fonts:
            del cuts[0x6c4b2]
        if vfs_engine:
            cuts[0x3b1bc] = "ResFile::Load (original settings file)"
        if vfs_settings:
            del cuts[0x3b1bc]
            cuts.update({0x78124: "PZStream::PZStream (compressed settings variant)",
                         0x7d730: "PFile::Delete (invalid original settings)",
                         0x433cc: "Settings::Save"})
            bridge_macros["_fstat"] = "VFS_FSTAT"
        if vfs_preferences:
            del cuts[0x433cc]
            bridge_macros.update({"_mkdir": "VFS_MKDIR", "_write": "VFS_WRITE"})
        if vfs_skin and 0x7d730 in instructions:
            cuts.pop(0x7d730, None)
            bridge_macros["_remove"] = "VFS_REMOVE_GHOST"
        if vfs_effects:
            cuts.update({0x6e380: "PTextureManager::AddTexturePVR", 0x6e6ec: "PTextureManager::AddTextureATC",
                         0x5673c: "PSurface::CreateFromPNG"})
            for wrapper, stream, name in ((0x6e380, 0x6dffa, "PVR"), (0x6e6ec, 0x6e490, "ATC")):
                if wrapper in instructions:
                    del cuts[wrapper]
                    if stream not in instructions:
                        cuts[stream] = f"PTextureManager::AddTexture{name}(PStream*)"
            bridge_macros["___muldi3"] = "VFS_MULDI3"
        if vfs_png_header:
            del cuts[0x5673c]
            cuts.update({0x56d04: "PPNGLoader::LoadChunks", 0x574dc: "PPNGLoader::~PPNGLoader"})
        if vfs_png_decode:
            del cuts[0x56d04], cuts[0x574dc]
            cuts[0x59ce4] = "PSurface3D::CreateFromFile"
            bridge_macros.update({"___modsi3": "VFS_SMOD", "_glGetError": "PNG_GL_ERROR",
                                  "_glTexParameteri": "PNG_GL_TEXTURE_PARAMETER"})
        if vfs_model:
            del cuts[0x59ce4], cuts[0x6cc30]
            cuts.update({0x5bf3e: "PMesh3D::~PMesh3D", 0x5d378: "PMesh3D::Load(PStream&, PMeshLoaderOptions&)"})
            bridge_macros["_glTexParameterx"] = "MODEL_GL_TEXTURE_PARAMETER_FIXED"
        if vfs_iff:
            del cuts[0x5d378]
            cuts.update({0x75a62: "PIFFReader::~PIFFReader", 0x5c26e: "PMesh3D::LoadMesh"})
        if vfs_mesh:
            del cuts[0x75a62], cuts[0x5c26e]
            cuts[0x32124] = "Menu::InitDisplay"
            bridge_macros["_sysctlbyname"] = "MESH_SYSCTL"
        if vfs_title:
            del cuts[0x32124]
            cuts.update({0x14b60: "Fonts::PrintLine", 0xdec4: "CartData::CartData"})
            bridge_macros.update({"___divdi3": "TITLE_DIVDI3", "_glLoadIdentity": "TITLE_GL_IDENTITY",
                                  "_glFrustumx": "TITLE_GL_FRUSTUM"})
        if vfs_karts:
            del cuts[0xdec4]
            cuts.update({0xdb70: "CartData::Release", 0xdaec: "CartData::Reset", 0x34520: "MenuTrack::load"})
        if vfs_skin and 0x34520 in instructions:
            del cuts[0x34520]
            bridge_macros["_memset"] = "SCENE_MEMSET"
        if vfs_skin and 0x7f3e0 in instructions:
            cuts[0x7e23c] = "OnEvent (game shutdown)"
            bridge_macros.update({
                "_glColor4x": "FRAME_GL_COLOR", "_glBlendFunc": "FRAME_GL_BLEND",
                "_glVertexPointer": "FRAME_GL_VERTICES", "_glDrawArrays": "FRAME_GL_DRAW_ARRAYS",
                "_glPushMatrix": "FRAME_GL_PUSH_MATRIX", "_glPopMatrix": "FRAME_GL_POP_MATRIX",
                "_usleep": "FRAME_USLEEP",
            })
            if 0x4c150 in instructions:
                bridge_macros.update({"_glClearColorx": "FRAME_GL_CLEAR_COLOR", "_glRotatex": "FRAME_GL_ROTATE",
                                      "_glTranslatex": "FRAME_GL_TRANSLATE", "_glTexCoordPointer": "FRAME_GL_TEXCOORDS"})
            if 0x7f150 in instructions:
                bridge_macros.update({"___floatsisfvfp": "TOUCH_INT_TO_FLOAT", "___subsf3vfp": "TOUCH_FLOAT_SUB",
                                      "___fixsfsivfp": "TOUCH_FLOAT_TO_INT"})
            if 0x67810 in instructions:
                bridge_macros.update({"_glDrawElements": "FONT_GL_DRAW_ELEMENTS", "_glColorPointer": "FONT_GL_COLORS"})
            if 0x67794 in instructions:
                bridge_macros["_glNormalPointer"] = "FRAME_GL_NORMALS"
            if 0x66f10 in instructions:
                bridge_macros["_glDepthRangex"] = "COURSE_GL_DEPTH_RANGE"
            if 0x68ad8 in instructions:
                bridge_macros["_glOrthox"] = "COURSE_GL_ORTHO"
            if 0x48390 in instructions:
                bridge_macros.update({"_glMaterialxv": "MENU_GL_MATERIAL_VECTOR", "_glMaterialx": "MENU_GL_MATERIAL",
                                      "_glDepthMask": "MENU_GL_DEPTH_MASK", "_glScalex": "MENU_GL_SCALE",
                                      "_glMultMatrixx": "MENU_GL_MULT_MATRIX"})
            if 0x7d40e in instructions:
                bridge_macros.update({
                    "_CFAbsoluteTimeGetCurrent": "AUDIO_CF_TIME", "___adddf3vfp": "AUDIO_ADD_DOUBLE",
                    "_CFRunLoopGetCurrent": "AUDIO_CF_RUN_LOOP", "_CFRunLoopTimerCreate": "AUDIO_CF_TIMER_CREATE",
                    "_CFRunLoopAddTimer": "AUDIO_CF_TIMER_ADD", "_CFRunLoopTimerInvalidate": "AUDIO_CF_TIMER_INVALIDATE",
                    "_AudioQueueStart": "QUEUE_START", "_AudioQueueEnqueueBuffer": "QUEUE_ENQUEUE",
                })
        resume_symbols = bridge_macros.keys() | {"__Unwind_SjLj_Register", "__Unwind_SjLj_Unregister"}
        if display:
            resume_symbols |= {"_objc_msgSendSuper2"}
        new_units = {region[0]: (name, code) for name, region, code in units[audio_unit_start:]}
        pending = [0x7d274]
        if session:
            pending.extend((0x7cdc4, 0x7cd8a, 0x750b8, 0x15ad8, 0x15a8c, 0x788ae, 0x7cc36))
        if display:
            pending.extend((0x2afa0, 0x435f4, 0x43540, 0x433ac, 0x7e890, 0x7ea54))
        if eagl:
            pending.extend((0x7ec58, 0x7f284))
        if render_init:
            pending.extend((0x7d4f4, 0x7d442, 0x7d690, 0x5af3e))
            if not p3d:
                pending.append(0x5ae4a)
        if p3d:
            pending.append(0x666bc)
        if vfs:
            pending.extend((0x7d6b6, 0x7d81e))
        if vfs_members:
            pending.extend((0x7d7ce, 0x77136, 0x7713a, 0x77212))
        if vfs_inflate:
            pending.extend((0x765be, 0x77868, 0x75cc2, 0x75cb6))
        if vfs_decode:
            pending.extend((0x7789c, 0x77a1c, *(pc for pc, (name, _) in new_units.items()
                                                if name.startswith("session_zlib_inflate_body_"))))
        if vfs_font:
            pending.append(0x5a8e2)
        if vfs_atlas:
            pending.extend((0x56472, *(pc for pc, (name, _) in new_units.items() if name in (
                "session_atlas_graphics_pitch_cases", "session_atlas_load_pol_second", "session_atlas_load_pol_third",
                "session_atlas_load_pol_last", "session_atlas_convert_line_cases",
            ))))
        if vfs_texture:
            pending.extend((0x5a926, 0x5acb8, 0x6c9d8, 0x566c0, 0x7dad2, 0x77732, 0x77e4c))
        if vfs_fonts:
            pending.append(0x158ac)
        if vfs_engine:
            pending.extend((0x2b0f4, 0x353d0, 0x34ff4))
        if vfs_settings:
            pending.extend((0x2b180, 0x7d7a0, 0x77282))
        if vfs_preferences:
            pending.extend((0x2a534, 0x7d802, 0x3c67c))
        if vfs_effects:
            pending.extend((0x14684, 0x35bc0, 0x6eab8, 0x6eae2))
        if vfs_png_header:
            pending.append(0x56b1e)
            if not vfs_png_decode:
                pending.append(0x5745e)
        if vfs_png_decode:
            pending.extend((0x57070, 0x569ac, 0x569cc, 0x569e4))
        if vfs_model:
            pending.extend((0x59ac0, 0x6720e, 0x3be48))
        if vfs_iff:
            pending.extend((0x757ee, 0x76508))
        if vfs_mesh:
            pending.extend((0x5c5e8, 0x5c918, 0x5ce38, 0x5bd84, 0x5c1e2, 0x2b508,
                            0xeb80, 0xe944, 0x7661c, 0x768ba, 0x1dc64, 0x2b310, 0x454fc, 0x45148,
                            0x324e0, 0x185b4, 0x39a0, 0x4ed08, 0x4edf8, 0x4e8f0))
        if vfs_title:
            pending.extend((0x4bbcc, 0x2b440, 0x34cb8, 0x34c64, 0x32e9c, 0x44b68, 0x2e658,
                            0x2e490))
        if vfs_karts:
            pending.extend((0xdc40, 0x75da2, 0x75e74, 0x75f62, 0x762e0))
        if vfs_skin:
            pending.extend(pc for pc, (name, _) in new_units.items() if name.startswith("session_skin_"))
        visited = set()
        unresolved_calls = []
        for entry in pending:
            if entry in visited:
                continue
            visited.add(entry)
            name, code = new_units[entry]
            for insn in code.values():
                for operation, _, operands, _ in insn.ops:
                    if operation == "CALLIND":
                        audio_edges.append({"caller": name, "site": hex(insn.pc), "kind": "indirect"})
                    if operation != "CALL":
                        continue
                    if operands[0].space != "ram":
                        raise ValueError(f"unsupported call destination at {insn.pc:#x}")
                    target = operands[0].address
                    if target in new_units:
                        pending.append(target)
                    edge = {"caller": name, "site": hex(insn.pc), "target": hex(target)}
                    if target in instructions:
                        edge["kind"] = "aot"
                    elif target in indirect and indirect[target][1] is not None:
                        symbol = indirect[target][1].name
                        supported = symbol in resume_symbols
                        edge.update(kind="bridge" if supported else "stop", symbol=symbol)
                        calls[insn.pc] = target
                        if supported:
                            if insn.next in instructions:
                                entries += (insn.next,)
                        if symbol in bridge_macros:
                            bundle_macros[bridge_macros[symbol]] = target
                    elif target in cuts:
                        calls[insn.pc] = target
                        edge.update(kind="stop", symbol=cuts[target])
                    else:
                        unresolved_calls.append((insn.pc, target, name))
                        continue
                    audio_edges.append(edge)
        if unresolved_calls:
            details = "\n".join(f"{site:#x} -> {target:#x} ({name})"
                                for site, target, name in sorted(set(unresolved_calls)))
            raise ValueError(f"unresolved static calls:\n{details}")
        unvisited = sorted(new_units[entry][0] for entry in new_units.keys() - visited)
        unbound = sorted(set(bridge_macros.values()) - bundle_macros.keys())
        if unvisited or unbound:
            raise ValueError(f"incomplete reviewed startup graph. Unvisited ranges {unvisited}, unbound services {unbound}")
        exception_data = section("__TEXT,__gcc_except_tab")
        text = section("__TEXT,__text")
        bundle_macros.update({"HAS_AUDIO": 1, "AUDIO_OPEN": 0x7d274, "AUDIO_SESSION_INIT": 0x7f874,
                              "AUDIO_CALLBACK": 0x7d369, "COMMON_MODE_SLOT": run_loop,
                              "LSDA_BASE": exception_data.address, "LSDA_END": exception_data.address + exception_data.size,
                              "TEXT_BASE": text.address, "TEXT_END": text.address + text.size})
    trace_points = ()
    computed_branches = {}
    computed_calls = ()
    if session:
        wave_vptr = 0x8da0c
        stop = word(wave_vptr + 0x0c)
        if stop != 0x7cd8b or wave_vptr + 0x0c in external:
            raise ValueError("unexpected WaveOut interruption method")
        indirect_targets.append(stop & ~1)
        entries += (0x7cdc4,)
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (0x7cdfc, 8), (wave_vptr, 24), (0x7cbe8, 4), (0x7cd10, 4),
            (0x5a8d4, 4), (0x586d0, 4), (0x55b70, 4),
        ))
        bundle_macros.update({"HAS_SESSION": 1, "INTERRUPTION_CALLBACK": 0x7cdc5, "WAVE_VPTR": wave_vptr})
        trace_points = (0x3890, 0x2ae6c, 0x2af8c, 0x7cdc4, 0x7cdc0, 0x7cdf6)
        if 0x7d40e in instructions:
            if word(wave_vptr + 8) != 0x7ce05 or 0x7ce68 + word(0x7cebc) != 0x7d40f:
                raise ValueError("unexpected original audio starting or timer callback")
            readonly += ((0x885b4, image.read_guest(0x885b4, 20)),)
            entries += (0x7d40e, 0x7d368)
            indirect_targets.extend((0x71408, 0x7ce04))
            bundle_macros.update({"HAS_AUDIO_PLAYBACK": 1, "AUDIO_TIMER_CALLBACK": 0x7d40f})
            trace_points += (0x71408, 0x71426, 0x3754, 0x7ce04, 0x7ce7c, 0x7d40e, 0x7d3c8, 0x7d39c)
    if display:
        if word(skeleton_vptr + 12) != 0x2afa0 or skeleton_vptr + 12 in external:
            raise ValueError("unexpected GameSkeleton::Init vtable slot")
        indirect_targets.append(0x2afa0)
        view = word(0x8dd9c)
        view_record = word(view + 16)
        view_init = methods(view_record)["initWithFrame:"][2]
        if view_init != 0x7e891 or string(word(view_record + 16)) != "EAGLView":
            raise ValueError("unexpected EAGLView initialization")
        entries += (view_init & ~1,)
        for address, offset, size in ((0x8e488, 0x3810, 8), (0x8e490, 0x3818, 4), (0x8e424, 0x381c, 4)):
            if any(image.read_guest(address, size)):
                raise ValueError("unexpected initial display data")
            mappings += ((address, offset, size),)
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (skeleton_vptr, 16), (0x4353c, 4), (0x7fdb4, 4), (0x77104, 4), (0x7d48c, 4),
            (0x7eea4, 44), (0x8dd5c, 12), (0x8dd9c, 4), (0x8dcb4, 4), (0x7ea64, 20),
            (0x8ddcc, 4), (0x8dd28, 4),
        ))
        screen_symbol, screen_addend = external[0x8dd98]
        if screen_symbol.name != "_OBJC_CLASS_$_UIScreen" or screen_addend:
            raise ValueError("unexpected display UIScreen import")
        if screen_slot != 0x8dd98:
            readonly += ((0x8dd98, struct.pack("<I", SCREEN_CLASS + class_delta)),)
        accelerometer = guest_base + 0x31a0
        accel_symbol, accel_addend = external[0x8dda4]
        if accel_symbol.name != "_OBJC_CLASS_$_UIAccelerometer" or accel_addend or word(0x8ddcc) != view:
            raise ValueError("unexpected EAGLView superclass or accelerometer import")
        readonly += ((0x8dda4, struct.pack("<I", accelerometer)),)
        bundle_macros.update({"HAS_DISPLAY": 1, "VIEW_CLASS": view, "VIEW_SIZE": word(view_record + 8),
                              "VIEW_INIT": view_init, "SUPERSEND": 0x7fd18, "DISPLAY_CONFIG": 0x8e488,
                              "DISPLAY_CONFIG_OFFSET": 0x3810, "ACCELEROMETER_CLASS": accelerometer,
                              "SEL_SHARED_ACCELEROMETER": word(0x8dd28)})
        trace_points += (0x753f8, 0x2afa0, 0x2afd4, 0x2b028, 0x7ee04, 0x7ee80, 0x7e890)
    if eagl:
        # The ObjC IMP pops its saved LR into r3 before the final BX.
        computed_branches[0x7ea62] = (0x7ee84,)
        class_refs = ((0x8dda8, "NSDictionary", "DICTIONARY"), (0x8ddac, "NSNumber", "NUMBER"),
                      (0x8ddb0, "EAGLContext", "EAGL_CONTEXT"), (0x8ddb4, "NSThread", "THREAD"))
        for index, (slot, name, macro) in enumerate(class_refs):
            symbol, addend = external[slot]
            if symbol.name != "_OBJC_CLASS_$_" + name or addend:
                raise ValueError(f"unexpected class relocation for {name}")
            address = guest_base + 0x3900 + 0x20 * index
            readonly += ((slot, struct.pack("<I", address)),)
            bundle_macros[macro + "_CLASS"] = address
        bundle_macros.update({"HAS_EAGL": 1, "LAYER_CLASS": guest_base + 0x3980,
                              "ACCELERATION_CLASS": guest_base + 0x39a0, "EAGL_KEYS_OFFSET": 0x3840})
        for name, macro, expected in (
            ("createFramebuffer", "CREATE_FRAMEBUFFER", 0x7ec59),
            ("accelerometer:didAccelerate:", "ACCELERATE", 0x7f285),
        ):
            sel, _, imp = methods(view_record)[name]
            if imp != expected:
                raise ValueError(f"wrong original IMP for {name}")
            bundle_macros[macro + "_ENTRY"] = imp
            selectors[macro] = sel
            entries += (imp & ~1,)
        objc_selectors = section("__DATA,__objc_selrefs")
        lookup = {string(word(slot)): word(slot) for slot in range(
            objc_selectors.address, objc_selectors.address + objc_selectors.size, 4)}
        for macro, name in (
            ("SET_INTERVAL", "setUpdateInterval:"), ("SET_DELEGATE", "setDelegate:"),
            ("ACCEL_X", "x"), ("ACCEL_Y", "y"), ("ACCEL_Z", "z"),
            ("LAYER", "layer"), ("SET_OPAQUE", "setOpaque:"), ("NUMBER_BOOL", "numberWithBool:"),
            ("DICTIONARY_PAIRS", "dictionaryWithObjectsAndKeys:"), ("DRAWABLE_PROPERTIES", "setDrawableProperties:"),
            ("INIT_API", "initWithAPI:"), ("SET_CONTEXT", "setCurrentContext:"),
            ("DRAWABLE_STORAGE", "renderbufferStorage:fromDrawable:"), ("ADD_SUBVIEW", "addSubview:"),
            ("MULTITOUCH", "setMultipleTouchEnabled:"), ("CURRENT_THREAD", "currentThread"),
        ):
            selectors[macro] = lookup[name]
        for slot, symbol_name in enumerate(("_kEAGLDrawablePropertyRetainedBacking", "_kEAGLColorFormatRGBA8",
                                             "_kEAGLDrawablePropertyColorFormat"), 0x8b188 // 4):
            if indirect[slot * 4][1].name != symbol_name or word(slot * 4):
                raise ValueError(f"unexpected EAGL import {symbol_name}")
        mappings += ((0x8b188, 0x3840, 12), (0x8e484, 0x3824, 4), (0x8e494, 0x3828, 12))
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (0x7ea78, 0x88), (0x7ed70, 0x40), (0x7f30c, 16), (0x7dcd8, 16), (0x8dd34, 4),
            (0x8e06c, 0x20), (0x8de94, 4),
            (objc_selectors.address, objc_selectors.size),
        ))
        trace_points += (0x7e9d0, 0x7e9ee, 0x7ea00, 0x7ee84, 0x7ee9c, 0x2b02c)
        trace_points = tuple(pc for pc in trace_points if pc in instructions)
    if render_init:
        display_vptr = 0x8da44
        type_slot = display_vptr + 0x20
        symbol, addend = external[type_slot]
        if symbol.name != "__ZN9PiDisplay7GetTypeEv" or symbol.library != "self" or addend or word(type_slot):
            raise ValueError("unexpected PiDisplay GetType relocation")
        if word(display_vptr + 0x14) != 0x7d4f5 or word(display_vptr + 0x30) != 0x7d443:
            raise ValueError("unexpected renderer vtable targets")
        readonly = ((type_slot, struct.pack("<I", 0x7d691)),) + readonly
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (display_vptr, 0x38), (0x7d52c, 12), (0x5aff0, 12), (0x5ae50, 0x28),
            (0x6924c, 16), (0x69178, 12), (0x690c8, 0x78),
            (0x68214, 4), (0x82718, 68), (0x671d4, 8), (0x89f08, 24),
            (0x76f18, 8), (0x67458, 20),
        ))
        for target in (0x7d4f4, 0x7d442, 0x7d690):
            indirect_targets.append(target)
        computed_branches[0x2b058] = (0x7d4f4,)
        computed_calls = (0x2b058,)
        bundle_macros.update({"HAS_RENDER_INIT": 1, "GL_EXTENSION_BUFFER_OFFSET": 0x18000,
                              "GL_STATE_BOUNDARY": 0x66d2c})
        trace_points += (0x2b05c, 0x5ad90, 0x5adbe, 0x5adca, 0x5add2)
    if p3d:
        switch_table = 0x666b4
        count = image.read_guest(switch_table, 1)[0]
        table = image.read_guest(switch_table, count + 2)
        targets = tuple(sorted({switch_table + 2 * offset for offset in struct.unpack(f"<{count + 1}b", table[1:])}))
        if count != 5 or not all(target in instructions and instructions[target].mode for target in targets):
            raise ValueError("invalid GLES::ClientUpdate Thumb table")
        computed_branches[0x7f7c0] = targets
        capability_table = (word(0x66ab8) + 0x669ae) & 0xffffffff
        if capability_table != 0x82698:
            raise ValueError("unexpected GLES capability table")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (switch_table, len(table)), (capability_table, 128),
            (0x5ad00, 8), (0x2ad30, 0x20), (0x77110, 4), (0x66ec8, 44), (0x66934, 28),
            (0x66aa8, 40), (0x667a8, 40), (0x66c2c, 12), (0x66d14, 24), (0x672f4, 24),
            (0x6737c, 24), (0x673cc, 16), (0x675a0, 32), (0x66c7c, 8), (0x66bc8, 36),
            (0x2b52c, 4), (0x89190, 9),
        ))
        bundle_macros.update({"HAS_P3D": 1, "PVFS_ENTRY": 0x7782c})
        trace_points += (0x5adde, 0x5ade2, 0x5ae48, 0x2b074, 0x2aca4, 0x2b090, 0x2b0d4)
    if vfs:
        file_vptr = (word(0x7dac0) + 0x7da5c + 8) & 0xffffffff
        if file_vptr != 0x8da90 or (word(file_vptr + 8), word(file_vptr + 12)) != (0x7d6b7, 0x7d81f):
            raise ValueError("unexpected PFile vtable")
        indirect_targets.extend((0x7d6b6, 0x7d81e))
        path_format = (word(0x7d9e0) + 0x7d8f0) & 0xffffffff
        filename = word(0x2b52c)
        if string(path_format) != "%s%s" or string(filename) != "data.vfs":
            raise ValueError("unexpected PFile bundle path format")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (file_vptr, 16), (0x77810, 12), (0x7dab4, 20), (0x7d9d0, 32),
        ))
        bundle_macros.update({"HAS_VFS": 1, "VFS_PATH_FORMAT": path_format, "VFS_FILENAME": filename,
                              "FONT_INIT_BOUNDARY": 0x15860,
                              "VFS_ENV_OFFSET": 0x19000, "VFS_SAVE_ENV_OFFSET": 0x19200})
        trace_points += (0x775d6, 0x7761c, 0x77642, 0x7766a, 0x777f4, 0x2b0d8, 0x2b0f0)
    if vfs_members:
        font_table = word(0x159fc)
        font_filename = word(font_table)
        if string(font_filename) != r"data\fonts\font1.fnt":
            raise ValueError("unexpected first font path")
        stream_vptr = (word(0x77128) + 0x7711c + 8) & 0xffffffff
        if stream_vptr != 0x8d8a4 or tuple(word(stream_vptr + off) for off in (8, 12, 20)) != (
                0x77137, 0x7713b, 0x77213):
            raise ValueError("unexpected PStreamVFS vtable")
        if word(file_vptr + 20) != 0x7d7cf:
            raise ValueError("unexpected PFile::Seek vtable target")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (0x159fc, 4), (font_table, 4), (font_filename, len(string(font_filename)) + 1),
            (0x781f8, 12), (0x7757c, 12), (0x77128, 4), (file_vptr + 16, 8), (stream_vptr, 24),
        ))
        indirect_targets.extend((0x7d7ce, 0x77136, 0x7713a, 0x77212))
        bundle_macros.update({"HAS_VFS_MEMBERS": 1, "FONT_FILENAME": font_filename,
                              "PACKED_STREAM_BOUNDARY": 0x7844c})
        trace_points += (0x158a0, 0x158a8, 0x58542, 0x7d982, 0x77390, 0x77460, 0x7747c, 0x774a8, 0x774bc)
    if vfs_inflate:
        pz_slot = (word(0x78440) + 0x7839e) & 0xffffffff
        pz_vptr = word(pz_slot) + 8
        alloc_slot = (word(0x7a6c8) + 0x7a662) & 0xffffffff
        free_slot = (word(0x7a6cc) + 0x7a674) & 0xffffffff
        version = (word(0x77d1c) + 0x77cf4) & 0xffffffff
        if (pz_vptr, word(pz_vptr + 8), word(stream_vptr + 28)) != (0x8d8dc, 0x77869, 0x765bf):
            raise ValueError("unexpected PZStream or seekable stream vtable")
        if (word(alloc_slot), word(free_slot)) != (0x75cc3, 0x75cb7) or not string(version).startswith("1."):
            raise ValueError("unexpected zlib ARM32 callbacks or version")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (0x78434, 24), (pz_vptr, 36), (stream_vptr + 24, 12), (0x77d18, 8),
            (0x7a6c8, 12), (version, len(string(version)) + 1), (0x77b64, 4),
        ))
        indirect_targets.extend((0x765be, 0x77868, 0x75cc2, 0x75cb6))
        bundle_macros.update({"HAS_VFS_INFLATE": 1, "PACKED_OPEN_BOUNDARY": 0x77d20})
        trace_points += (0x77ca8, 0x77cc8, 0x77cf2, 0x77cf6, 0x783f4, 0x774c0, 0x77564, 0x7d986, 0x781be)
    if vfs_decode:
        for table_address, width, switch_pc in ((0x7a796, 2, 0x7f7e0), (0x7a968, 1, 0x7f7c0)):
            count = int.from_bytes(image.read_guest(table_address, width), "little")
            if count != {1: 4, 2: 20}[width]:
                raise ValueError("unexpected inflate switch table size")
            table = image.read_guest(table_address, width * (count + 2))
            offsets = struct.unpack(f"<{count + 1}{'h' if width == 2 else 'b'}", table[width:])
            targets = {table_address + offset * 2 for offset in offsets}
            if not all(target in instructions and instructions[target].mode for target in targets):
                raise ValueError("invalid inflate switch destination")
            computed_branches[switch_pc] = tuple(sorted(targets | set(computed_branches.get(switch_pc, ()))))
            readonly += ((table_address, table),)
        font_vptr = (word(0x5a8d4) + 0x5a8c8 + 8) & 0xffffffff
        if word(font_vptr + 28) != 0x5a8e3 or word(pz_vptr + 12) != 0x77a1d or word(pz_vptr + 20) != 0x7789d:
            raise ValueError("unexpected font decoder or PZStream vtable entries")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (font_vptr, 32), (0x77964, 8), (0x77e40, 12), (0x791dc, 12), (0x7a5e4, 20),
            (0x7ab84, 52), (0x7af64, 24), (0x7b338, 12), (0x7b70c, 24), (0x871d0, 0x9a4),
        ))
        indirect_targets.extend((0x7789c, 0x77a1c))
        bundle_macros.update({"HAS_VFS_DECODE": 1, "FONT_LOAD_VIRTUAL_CALL": 0x58556,
                              "INFLATED_MAGIC_POINT": 0x77d94})
        trace_points += (0x77a7c, 0x77a80, 0x77d70, 0x77d94, 0x781de, 0x58546)
    if vfs_font:
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (0x57ec0, 12), (0x584e8, 4), (0x568f8, 4),
        ))
        indirect_targets.append(0x5a8e2)
        bundle_macros.update({"HAS_VFS_FONT": 1, "FONT_ATLAS_BOUNDARY": 0x57e8a})
        trace_points += (0x5a8e2, 0x5851e, 0x583b8, 0x5843c, 0x584a6, 0x584c0, 0x5685e, 0x568ac)
    if vfs_atlas:
        for table_address, width, expected_count, switch_pc in (
            (0x5644e, 1, 9, 0x7f7c0), (0x554b6, 2, 14, 0x7f7e0), (0x57a2c, 4, 5, 0x7f800),
        ):
            count = int.from_bytes(image.read_guest(table_address, width), "little")
            if count != expected_count:
                raise ValueError(f"unexpected surface switch table size at {table_address:#x}")
            table = image.read_guest(table_address, width * (count + 2))
            offsets = struct.unpack(f"<{count + 1}{ {1: 'b', 2: 'h', 4: 'i'}[width]}", table[width:])
            targets = {table_address + offset * (1 if width == 4 else 2) for offset in offsets}
            if not all(target in instructions and instructions[target].mode for target in targets):
                raise ValueError(f"invalid surface switch destination for {table_address:#x}")
            computed_branches[switch_pc] = tuple(sorted(targets | set(computed_branches.get(switch_pc, ()))))
            readonly += ((table_address, table),)
        pitch_sizes = (word(0x56440) + 0x5642c) & 0xffffffff
        surface_vptr = (word(0x56518) + 0x564ee + 8) & 0xffffffff
        if pitch_sizes != 0x8266c or surface_vptr != 0x8cfc0 or word(surface_vptr + 4) != 0x566c1:
            raise ValueError("unexpected PSurface layout or pitch table")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (0x56440, 4), (0x56518, 4), (0x566a8, 12), (0x578fc, 16), (0x57cfc, 8),
            (pitch_sizes, 32), (surface_vptr, 8),
        ))
        indirect_targets.append(0x56472)
        bundle_macros.update({"HAS_VFS_ATLAS": 1, "ATLAS_SURFACE_VPTR": surface_vptr,
                              "ATLAS_TRACE_POINT": 0x584c4, "ATLAS_READY_BOUNDARY": 0x5a926})
        trace_points += (0x565a2, 0x5660c, 0x568b0, 0x57868, 0x57bc0, 0x57cc0, 0x568da, 0x584c4)
    if vfs_texture:
        if tuple(word(address + 4) for address in (file_vptr, pz_vptr, stream_vptr)) != (
                0x7dad3, 0x77e4d, 0x77733):
            raise ValueError("unexpected virtual stream destructors")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (0x5ac84, 0x34), (0x66fc0, 4), (0x6dab0, 0x24), (0x6c9d4, 4), (0x6cc2c, 4),
            (0x566f8, 4), (0x7db7c, 24), (0x77764, 8), (0x77ef4, 24), (0x765e4, 4),
        ))
        indirect_targets.extend((0x566c0, 0x7dad2, 0x77732, 0x77e4c))
        bundle_macros.update({"HAS_VFS_TEXTURE": 1, "FONT_RETURN_BOUNDARY": 0x158ac})
        trace_points += (0x5a926, 0x5a944, 0x5ac2a, 0x5ac2e, 0x5abb6, 0x58558, 0x58562)
    if vfs_fonts:
        path_addresses = tuple(word(font_table + offset) for offset in range(0, 48, 8)) + (word(0x44564),)
        resource_paths = tuple((address, string(address)) for address in path_addresses)
        if not all(path.startswith(("data\\fonts\\", "data\\lang\\")) and path.isascii() and
                   all(part not in {"", ".", ".."} for part in path.split("\\")) for _, path in resource_paths):
            raise ValueError("unexpected startup bundle path")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (font_table, 48), (0x44564, 4), (0x7dc38, 24),
        ))
        readonly += tuple((address, path.encode("ascii") + b"\0") for address, path in resource_paths)
        bundle_macros.update({"HAS_VFS_FONTS": 1, "FONTS_RETURN_BOUNDARY": 0x2b0f4})
        trace_points = tuple(pc for pc in trace_points if pc not in (0x5ac2a, 0x5ac2e, 0x77a7c, 0x77a80, 0x57bc0, 0x57cc0))
        trace_points += (0x158ac, 0x158e0, 0x15918, 0x15950, 0x15988, 0x159bc, 0x440a4, 0x441c0, 0x159d4)
    if vfs_engine:
        settings_file = word(0x435f0)
        if not string(settings_file):
            raise ValueError("missing original settings file name")
        readonly += tuple((base, image.read_guest(base, size)) for base, size in (
            (0x35438, 4), (0x6daf0, 4), (0x435f0, 4), (settings_file, len(string(settings_file)) + 1),
        ))
        bundle_macros.update({"HAS_VFS_ENGINE": 1, "SETTINGS_READ_BOUNDARY": 0x3b1bc})
        trace_points += (0x2b0f4, 0x2b12c, 0x2b130, 0x2b160, 0x2b164, 0x2b17c, 0x435b4)
    if vfs_settings:
        crc_table = (word(0x78754) + 0x78748) & 0xffffffff
        if crc_table != 0x85578 or word(file_vptr + 32) != 0x7d7a1 or word(stream_vptr + 32) != 0x77283:
            raise ValueError("unexpected settings checksum or stream size slot")
        readonly += tuple((address, image.read_guest(address, size)) for address, size in (
            (crc_table, 1024), (0x78754, 4), (file_vptr + 24, 12),
        ))
        load_sites = (0x3b23c, 0x3b254, 0x3b280, 0x3b2a4, 0x3b2c0, 0x3b2d0, 0x3b340, 0x3b360)
        # The highscore path selects the compressed stream in ResFile::Load.
        load_vtables = (file_vptr, pz_vptr) if vfs_skin else (file_vptr,)
        computed_branches.update(virtual_stream_calls(word, instructions, load_sites, load_vtables))
        computed_calls += load_sites
        indirect_targets.append(0x77282)
        resource_paths += ((settings_file, string(settings_file)),)
        bundle_macros.update({"HAS_VFS_SETTINGS": 1, "SETTINGS_SAVE_BOUNDARY": 0x433cc,
                              "SETTINGS_DELETE_BOUNDARY": 0x7d730})
        trace_points += (0x3b240, 0x3b258, 0x435b8, 0x435e4, 0x2b180, 0x2b1c8)
    if vfs_preferences:
        if word(0x434d0) != settings_file or word(0x2a664) != 0x2a534 or word(file_vptr + 16) != 0x7d803:
            raise ValueError("unexpected original settings write literals or vtable")
        readonly += tuple((address, image.read_guest(address, size)) for address, size in (
            (0x434d0, 4), (0x2a664, 4), (0x7d6a8, 4), (0x44074, 4), (0x77fb0, 24),
        ))
        for site, target in ((0x3b118, 0x77868), (0x3b130, 0x77e4c), (0x3b164, 0x7d802),
                             (0x3b188, 0x7d802), (0x3b1a0, 0x77e4c)):
            if word(site - 4) & 0x0fffffff != 0x01a0e00f:
                raise ValueError(f"unexpected original LR setup at {site:#x}")
            computed_branches[site] = (target,)
            computed_calls += (site,)
        if 0x7796c in instructions:
            computed_branches.update(virtual_stream_calls(word, instructions, (0x3b164, 0x3b188),
                                                          (file_vptr, pz_vptr)))
            file_calls = (0x779cc, 0x77b0a, 0x77b18, 0x77b26, 0x77b76, 0x77b86, 0x77c08)
            computed_branches.update(virtual_stream_calls(word, instructions, file_calls, (file_vptr,)))
            computed_branches.update(virtual_stream_calls(word, instructions, (0x77af2,), (pz_vptr,)))
            # deflate selects the original compression function using its zlib level.
            config = 0x79f26 + 4 + word(0x79ff8)
            callbacks = {word(config + level * 12 + 8) for level in range(10)}
            if config != 0x8d90c or callbacks != {0x796d5, 0x79a31, 0x79cd9} or any(
                    not value & 1 or value & ~1 not in instructions or not instructions[value & ~1].mode
                    for value in callbacks):
                raise ValueError("unexpected original deflate configuration")
            computed_branches[0x79f30] = tuple(sorted(value & ~1 for value in callbacks))
            # zlib's three static_tree_desc structures are initialized in __DATA.
            descriptors = image.read_guest(0x8e3e0, 60)
            if tuple(struct.iter_unpack("<5I", descriptors)) != (
                    (0x87e74, 0x88380, 257, 286, 15),
                    (0x882f4, 0x88468, 0, 30, 15),
                    (0, 0x88558, 0, 19, 7)):
                raise ValueError("unexpected static deflate tree descriptors")
            readonly += ((0x8e3e0, descriptors),)
            bundle_macros["HAS_RECORD_PERSISTENCE"] = 1
        indirect_targets.append(0x2a534)
        bundle_macros.pop("SETTINGS_SAVE_BOUNDARY")
        bundle_macros.update({"HAS_VFS_PREFERENCES": 1, "EFFECTS_CONSTRUCTION_BOUNDARY": 0x2b254})
        trace_points += (0x3b168, 0x3b18c, 0x43484, 0x2b1cc, 0x2b1e0, 0x2b210, 0x43e04, 0x2b214,
                         0x2b238, 0x2b23c)
    if vfs_effects:
        texture_vptr = word(0x6daf0) + 0x6dadc + 8
        trig_slot = word(0x78a38) + 0x78a10
        case_slot = word(0x7641c) + 0x763f2
        signature = word(0x56a4c) + 0x56a36
        texture_path = word(0x36134)
        if (word(texture_vptr + 8), word(texture_vptr + 12)) != (0x6eab9, 0x6eae3):
            raise ValueError("unexpected original texture slots")
        if image.read_guest(signature, 8) != b"\x89PNG\r\n\x1a\n" or not string(texture_path).endswith("mushroom_explosion.png"):
            raise ValueError("unexpected original image signature or resource")
        # The original strlen scans aligned words, including the word containing the terminator.
        texture_path_bytes = (len(string(texture_path)) + 4) & ~3
        resource_paths += ((texture_path, string(texture_path)),)
        readonly += tuple((address, image.read_guest(address, size)) for address, size in (
            (0x2b530, 4), (0x36128, 16), (texture_vptr, 16), (texture_path, texture_path_bytes),
            (0x78720, 12), (0x78a38, 8), (trig_slot, 4), (word(trig_slot), 1281 * 4),
            (0x6eaa0, 8), (0x89f88, 14), (0x7641c, 8), (case_slot, 4), (word(case_slot), 256),
            (0x56a4c, 4), (signature, 8),
        ))
        computed_branches[0x36118] = (0x6eab8,)
        computed_calls += (0x36118,)
        indirect_targets.extend((0x6eae2,))
        bundle_macros.update({"HAS_VFS_EFFECTS": 1, "PNG_DECODE_BOUNDARY": 0x5673c})
        trace_points += (0x2b26c, 0x36118, 0x56978, 0x5690e, 0x5692a, 0x5694a, 0x5695a)
    if vfs_png_header:
        table_address = 0x56b14
        count = image.read_guest(table_address, 1)[0]
        if count != 7:
            raise ValueError("unexpected PNG color-type switch size")
        table = image.read_guest(table_address, count + 2)
        targets = {table_address + offset * 2 for offset in struct.unpack(f"<{count + 1}b", table[1:])}
        if not all(target in instructions and instructions[target].mode for target in targets):
            raise ValueError("invalid PNG color-type switch destination")
        computed_branches[0x7f7c0] = tuple(sorted(targets | set(computed_branches[0x7f7c0])))
        readonly += ((table_address, table),) + tuple((address, image.read_guest(address, size)) for address, size in (
            (0x56b70, 4), (0x56810, 16), (0x5748c, 4),
        ))
        del bundle_macros["PNG_DECODE_BOUNDARY"]
        bundle_macros.update({"HAS_VFS_PNG_HEADER": 1, "PNG_CHUNKS_BOUNDARY": 0x56d04})
        trace_points += (0x5678c, 0x56a8c, 0x5715a, 0x5746c, 0x57186)
    if vfs_png_decode:
        filter_table = 0x57330 + word(0x57494)
        filters = tuple(word(filter_table + i * 4) for i in range(4))
        if filters != (0x569ad, 0x569cd, 0x569e5, 0x574e9):
            raise ValueError("unexpected original PNG filter table")
        format_slot = 0x572b8 + word(0x57490)
        if word(format_slot) != 0x8266c:
            raise ValueError("unexpected PNG surface pitch table")
        effect_paths = tuple(word(literal) for literal in range(0x145b0, 0x145c8, 4))
        names = tuple(string(address) for address in effect_paths)
        if not all(name.startswith("data/gfx/game/") and name.endswith(".png") for name in names):
            raise ValueError("unexpected effect resource paths")
        resource_paths += tuple(zip(effect_paths, names))
        readonly += tuple((address, image.read_guest(address, size)) for address, size in (
            (0x56c60, 28), (0x56d00, 4), (0x5703c, 52), (0x57490, 8), (0x574d8, 4),
            (filter_table, 16), (format_slot, 4), (0x145b0, 24),
            (0x6df50, 80), (0x6e928, 4), (0x6eaa8, 16), (0x764ec, 8),
            (0x6dd28 + word(0x6df54), 8), (0x6dd4c + word(0x6df64), 16),
            (0x89f88, 36),
        ))
        readonly += tuple((address, image.read_guest(address, (len(name) + 4) & ~3))
                          for address, name in zip(effect_paths, names))
        for site in (0x14378, 0x143a0, 0x143c8, 0x143f0, 0x14418):
            if word(site - 4) != 0xe1a0e00f:
                raise ValueError(f"unexpected effect texture dispatch at {site:#x}")
            computed_branches[site] = (0x6eab8,)
            computed_calls += (site,)
        indirect_targets.extend(entry & ~1 for entry in filters)
        bundle_macros.update({"HAS_VFS_PNG_DECODE": 1, "PNG_EFFECT_SURFACE_POINT": 0x6ea8a,
                              "EFFECT_SURFACE3D_BOUNDARY": 0x59ce4})
        del bundle_macros["PNG_CHUNKS_BOUNDARY"]
        trace_points += (0x5718a, 0x6ea8a, 0x6ea8e, 0x6defc, 0x6df28, 0x3611c,
                         0x1437c, 0x143a4, 0x143cc, 0x143f4, 0x1441c, 0x14438)
    if vfs_model:
        table_address = 0x67208
        count = image.read_guest(table_address, 1)[0]
        if count != 4:
            raise ValueError("unexpected GLES texture parameter switch size")
        table = image.read_guest(table_address, count + 2)
        targets = {table_address + offset * 2 for offset in struct.unpack("<5b", table[1:])}
        if not all(target in instructions and instructions[target].mode for target in targets):
            raise ValueError("invalid GLES texture parameter destination")
        computed_branches[0x7f7c0] = tuple(sorted(targets | set(computed_branches[0x7f7c0])))
        mesh_record = word(0x3c0a0) + 12 * 24
        model_path, texture_dir = word(mesh_record + 12), word(mesh_record + 16)
        filename = string(model_path)
        if word(mesh_record + 4) != 1 or not filename.endswith(".pof"):
            raise ValueError("unexpected original startup mesh resource")
        resource_paths += ((model_path, filename),)
        readonly += ((table_address, table),) + tuple((address, image.read_guest(address, size)) for address, size in (
            (0x59a7c, 68), (0x59cc8, 28), (0x59780, 4), (0x5969c, 8),
            (0x67260, 40), (0x145b0, 24), (0x3c0a0, 4), (0x3c060, 8), (mesh_record, 24),
            (0x5bf78, 4), (0x69360, 4), (0x5d4dc, 12),
            (texture_dir, (len(string(texture_dir)) + 4) & ~3),
            (model_path, (len(filename) + 4) & ~3),
        ))
        bundle_macros.update({"HAS_VFS_MODEL": 1, "MODEL_LOADER_BOUNDARY": 0x5d378})
        del bundle_macros["EFFECT_SURFACE3D_BOUNDARY"]
        trace_points += (0x59d3e, 0x59d1c, 0x1443c, 0x14454, 0x3bf24, 0x5d488, 0x5d492)
    if vfs_iff:
        iff_vptr = 0x75c30 + word(0x75ca8) + 8
        if word(iff_vptr + 12) != 0x757ef:
            raise ValueError("unexpected PIFFReader read slot")
        readonly += tuple((address, image.read_guest(address, size)) for address, size in (
            (0x5d424, 12), (0x75bdc, 16), (0x75c9c, 16), (0x75908, 4), (0x5d36c, 12),
            (iff_vptr, 16),
        ))
        indirect_targets.extend((0x757ee, 0x76508))
        if 0x765a4 in instructions:
            # The replay reader wraps a file or stream returned from the VFS.
            replay_streams = (file_vptr, stream_vptr, pz_vptr, 0x8d790)
            computed_branches.update(virtual_stream_calls(word, instructions, (0x75772, 0x765b0), replay_streams))
        del bundle_macros["MODEL_LOADER_BOUNDARY"]
        bundle_macros.update({"HAS_VFS_IFF": 1, "MESH_PAYLOAD_BOUNDARY": 0x5c26e})
        trace_points += (0x75b6c, 0x75bb0, 0x5d3ce, 0x5d0ec, 0x5d11a, 0x5d180)
    if vfs_mesh:
        mesh_vptr = 0x8d058
        config_stream_slot = 0x76acc + word(0x76b90)
        if (word(mesh_vptr + 0x10), word(mesh_vptr + 0x1c)) != (0x5bd85, 0x5c1e3):
            raise ValueError("unexpected PMesh3D virtual methods")
        if word(config_stream_slot) + 8 != 0x8d86c:
            raise ValueError("unexpected PStreamBuf constructor relocation")
        readonly += tuple((address, image.read_guest(address, size)) for address, size in (
            (mesh_vptr, 32), (iff_vptr + 16, 20), (0x5c5c0, 0x28), (0x5c8f8, 0x20), (0x5ce28, 0x10),
            (0x5d0b0, 8), (0x5c238, 4), (0x5b8f8, 8), (0x5b930, 4),
            (0x8268c, 12), (0x75a50, 16), (0x145c8, 4), (0x14068, 16), (0x788cc, 8), (0x78ad0, 12),
            (0x7e620, 8), (0x7e4e8, 4), (0x7dd18, 8), (0x8a350, 20),
            (0x76b84, 16), (0x7698c, 16), (config_stream_slot, 4), (0x8d86c, 12), (0xe918, 44), (0xeab8, 4),
            (0x2b534, 8), (0x7d724, 12), (0x45140, 8), (0x4ee7c, 4),
            (0x7dee0, 4), (0x7de94, 4), (word(0x45140), 48),
            (0x326c0, 8), (0x33db4, 16), (0x3a3c, 4), (0x4ed38, 4), (0x4ee34, 4), (0x4e8b4, 4),
        ))
        if string(0x8a350) != "hw.machine" or string(0x8a35c) != "iPod":
            raise ValueError("unexpected machine check in original vibration probe")
        if (word(0x8d870), word(0x8d874)) != (0x768bb, 0x7661d):
            raise ValueError("unexpected PStreamBuf configuration vtable")
        for site, target in ((0xe984, 0x7661c), (0xeaa8, 0x768ba)):
            if word(site - 4) != 0xe1a0e00f:
                raise ValueError(f"unexpected Config virtual call at {site:#x}")
            computed_branches[site] = (target,)
            computed_calls += (site,)
        for address in (word(0xeab8), word(0x2b534), *(word(slot) for slot in range(0xe918, 0xe944, 4))):
            value = string(address)
            readonly += ((address, image.read_guest(address, (len(value) + 4) & ~3)),)
            resource_paths += ((address, value),)
        readonly += tuple((address, image.read_guest(address, 8))
                          for address in (word(0x33db8), word(0x33dbc), word(0x33dc0)))
        track_table = word(0x45140)
        for address in (word(0x45144), *(word(track_table + 12 * i) for i in range(4))):
            readonly += ((address, image.read_guest(address, (len(string(address)) + 4) & ~3)),)
        key_table = 0x7decc + word(0x7dee0)
        if 0x7de92 + word(0x7de94) != key_table or any(image.read_guest(key_table, 256)):
            raise ValueError("unexpected original key mapping table")
        mappings += ((key_table, 0x1a000, 256),)
        indirect_targets.extend((0x5bd84, 0x5c1e2, 0x6eab8, 0x7dad2, 0x7d802))
        del bundle_macros["MESH_PAYLOAD_BOUNDARY"]
        bundle_macros.update({"HAS_VFS_MESH": 1, "MESH_STARTUP_BOUNDARY": 0x32124, "MESH_HW_MACHINE": 0x8a350})
        trace_points += (0x5d184, 0x5d2cc, 0x5d2e0, 0x14458, 0x14490, 0x14498, 0x2b288, 0x2b50c,
                         0x2b298, 0x2b2b4, 0xe988, 0x2b2d0, 0x2b328, 0x2b344, 0x2b360, 0x2b3a4,
                         0x2b3d0, 0x2b3ec, 0x2b404, 0x2b410, 0x324e0, 0x32524, 0x3254c, 0x3255c, 0x325d0, 0x3268c)
    if vfs_title:
        # ARM and Thumb immediate PC-relative loads reference original literal pools.
        phases = ("title",) + (("karts",) if vfs_karts else ()) + (("skin",) if vfs_skin else ())
        title_units = {row.split()[0] for phase in phases for row in
                       (ROOT / f"ifuse_vfs_{phase}_ranges.txt").read_text(encoding="ascii").splitlines()}
        literal_words = set()
        for name, _, code in units:
            if name not in title_units and not (vfs_skin and name.startswith("session_skin_")):
                continue
            for pc, insn in code.items():
                raw = int.from_bytes(insn.code, "little")
                if insn.mode:
                    if len(insn.code) == 2 and raw & 0xf800 == 0x4800:
                        literal_words.add(((pc + 4) & ~3) + 4 * (raw & 0xff))
                elif raw & 0x0f7f0000 == 0x051f0000:
                    offset = raw & 0xfff
                    literal_words.add(pc + 8 + (offset if raw & 0x800000 else -offset))
                elif raw & 0x0f3f0f00 == 0x0d1f0a00:  # VLDR single-precision literal
                    offset = 4 * (raw & 0xff)
                    literal_words.add(pc + 8 + (offset if raw & 0x800000 else -offset))
        readonly += tuple((address, image.read_guest(address, 4)) for address in sorted(literal_words))
        menu_items = word(0x326c0)
        menu_action_descriptors = tuple(word(slot) for slot in range(0x32110, 0x32124, 4))
        readonly += tuple((address, image.read_guest(address, 8)) for address in menu_action_descriptors)
        matrix_template = 0x68cfe + word(0x68d10)
        if matrix_template != 0x689ba + word(0x68acc):
            raise ValueError("GLES identity and frustum disagree on the original matrix template")
        readonly += tuple((address, image.read_guest(address, size)) for address, size in (
            (menu_items, 40), (0x34ca4, 20), (matrix_template, 68),
            (word(0x43d24), 64), (word(0x43d64), 64),
        ))
        computed_branches[0x34c9c] = tuple(word(0x34ca4 + offset) for offset in range(0, 20, 4))
        computed_branches[0x33ca8] = (0x4bbcc,)
        if 0x48ca4 in instructions:
            if word(0x33ca8) != 0xe12fff32 or any(word(slot) != 0x48ca4 for slot in (0x8c54c, 0x8c574)):
                raise ValueError("unexpected original Options menu initialization target")
            computed_branches[0x33ca8] += (0x48ca4,)
        if 0x47eb0 in instructions:
            callbacks = (0x47eb0, 0x47ed8, 0x47514)
            slots = (0x8c5ec, 0x8c5f4, 0x8c5fc)
            if (word(0x33ca8) != 0xe12fff32 or tuple(map(word, slots)) != callbacks
                    or any(pc not in instructions or instructions[pc].mode for pc in callbacks)):
                raise ValueError("unexpected original Local Records callbacks")
            computed_branches[0x33ca8] += (callbacks[0],)
            indirect_targets.extend(callbacks)
        for slot in range(0x31f88, 0x31fa4, 4):
            address = word(slot)
            name = string(address)
            resource_paths += ((address, name),)
            readonly += ((address, image.read_guest(address, (len(name) + 4) & ~3)),)
        del bundle_macros["MESH_STARTUP_BOUNDARY"]
        bundle_macros.update({"HAS_VFS_TITLE": 1, "TITLE_STARTUP_BOUNDARY": 0xdec4})
        trace_points += (0x32124, 0x321d8, 0x32200, 0x322e0, 0x32378, 0x323a4, 0x32698, 0x2b440,
                         0x31fa4, 0x31d04, 0x31d20, 0x31d3c, 0x31d58, 0x31d74, 0x31d90, 0x31dac,
                         0x33ca8, 0x4bbcc, 0x33cac)
    if vfs_karts:
        unsigned_digits = 0x75462 + word(0x754bc)
        digits = image.read_guest(unsigned_digits, 37)
        if digits != b"0123456789abcdefghijklmnopqrstuvwxyz\0":
            raise ValueError("unexpected original PUtoa digit table")
        readonly += ((unsigned_digits, digits),)
        # PSprintf removes its saved LR through r3 after cleaning the variadic stack.
        if image.read_guest(0x763de, 6) != bytes.fromhex("08bc03b01847"):
            raise ValueError("unexpected original PSprintf return sequence")
        computed_branches[0x763e2] = tuple(sorted(
            insn.next for insn in instructions.values() if any(
                op == "CALL" and args[0].space == "ram" and args[0].address == 0x763bc
                for op, _, args, _ in insn.ops)))
        for table, width, dispatch in ((0x75d8e, 1, 0x7f7c0), (0x75e42, 1, 0x7f7c0), (0x75eb6, 2, 0x7f7e0)):
            count = int.from_bytes(image.read_guest(table, width), "little")
            data = image.read_guest(table, (count + 2) * width)
            targets = {table + 2 * off for off, in struct.iter_unpack("b" if width == 1 else "<h", data[width:])}
            if not all(pc in instructions and instructions[pc].mode for pc in targets):
                raise ValueError(f"invalid original PSprintf switch at {table:#x}")
            readonly += ((table, data),)
            computed_branches[dispatch] = tuple(sorted(targets | set(computed_branches.get(dispatch, ()))))
        if word(0xde88) != 0xe1a0e00f:
            raise ValueError("unexpected kart texture manager dispatch")
        computed_branches[0xde8c] = (0x6eab8,)
        computed_calls += (0xde8c,)
        carts = word(0xdeb4)
        resources = word(0x3c0a0)
        readonly += ((carts, image.read_guest(carts, 8 * 300)),
                     (resources, image.read_guest(resources, 13 * 24)))
        strings = {word(x) for x in (0xdeb8, 0xdebc, 0xdec0, 0x31a90, 0x31a94)}
        strings.update(word(carts + 300 * i + offset) for i in range(8) for offset in (0x118, 0x11c))
        strings.update(word(resources + 24 * i + offset) for i in range(13) for offset in (12, 16))
        for address in sorted(strings - {0}):
            name = string(address)
            readonly += ((address, image.read_guest(address, (len(name) + 4) & ~3)),)
            resource_paths += ((address, name),)
        bundle_macros.update({"HAS_VFS_KARTS": 1, "TITLE_STARTUP_BOUNDARY": 0x3b764})
        trace_points += (0x31dd0, 0xdc40, 0xdcf4, 0xdd24, 0xdd80, 0xdddc, 0xde04, 0xde14, 0xde90)
    if vfs_skin:
        skin_vptr = 0x6b6a0 + word(0x6b6b8) + 8
        animation_vptr = 0x65dac + word(0x65db4) + 8
        lod_vptr = 0x5d678 + word(0x5d684) + 8
        plugin_vptr = 0x5c1c2 + word(0x5c1dc) + 8
        for vptr, count in ((skin_vptr, 10), (animation_vptr, 3), (lod_vptr, 3), (plugin_vptr, 3)):
            readonly += ((vptr, image.read_guest(vptr, count * 4)),)
        # Matrices, fixed-point coefficients and packed animation tables live here.
        constants = section("__TEXT,__const")
        readonly += ((constants.address, image.read_guest(constants.address, constants.size)),)
        # Local C++ vtables are fixed-address data. Exclude unresolved external RTTI relocations.
        constants = section("__DATA,__const")
        end = constants.address + constants.size
        cursor = constants.address
        ranges = []
        for slot in sorted(address for address in external if cursor <= address < end) + [end]:
            if cursor < slot:
                ranges.append((cursor, image.read_guest(cursor, slot - cursor)))
            cursor = slot + 4
        readonly += tuple(ranges)
        function_entries = {region[0] for _, region, _ in units}
        for _, data in ranges:
            for target, in struct.iter_unpack("<I", data):
                entry = target & ~1
                if entry in function_entries and instructions[entry].mode == target & 1:
                    indirect_targets.append(entry)
        relocated_functions = []
        for slot, (table, symbol, index) in indirect.items():
            if table.kind != 6:
                continue
            original_value = word(slot)
            if symbol is None and index == 0x80000000:
                value = original_value
            elif symbol is not None and symbol.library == "self":
                _, flags, section_index, description, address = struct.unpack_from("<IBBHI", image.symbols, index * 12)
                if flags & 0xee != 0x0e or section_index != 1:
                    continue
                value = address | int(bool(description & 8))
            else:
                continue
            entry = value & ~1
            if entry in function_entries and instructions[entry].mode == value & 1:
                if original_value not in (0, entry, value):
                    raise ValueError(f"unexpected local function relocation at {slot:#x}")
                relocated_functions.append((slot, struct.pack("<I", value)))
                indirect_targets.append(entry)
        readonly = tuple(relocated_functions) + readonly
        if 0x71b0c in instructions:
            if word(0x2b10) != 0xe591f004:
                raise ValueError("unexpected AudioManager::Unload virtual destructor")
            for slot, entry, name in (
                (0x8d628, 0x71b2c, "__ZN11PAudioSoundD1Ev"),
                (0x8d62c, 0x71b0c, "__ZN11PAudioSoundD0Ev"),
            ):
                symbol, addend = external[slot]
                if symbol.name != name or symbol.library != "self" or addend or word(slot) or not instructions[entry].mode:
                    raise ValueError(f"unexpected original sound destructor relocation at {slot:#x}")
                readonly = ((slot, struct.pack("<I", entry | 1)),) + readonly
                indirect_targets.append(entry)
        unsigned_switch_targets = set()
        for insn in instructions.values():
            if not insn.mode or not any(op == "CALL" and args[0].space == "ram"
                                       and args[0].address == 0x7f794 for op, _, args, _ in insn.ops):
                continue
            table = insn.next
            count = image.read_guest(table, 1)[0]
            data = image.read_guest(table, count + 2)
            targets = {table + 2 * offset for offset in data[1:]}
            if not all(pc in instructions and instructions[pc].mode for pc in targets):
                raise ValueError(f"untranslated Thumb switch targets at {table:#x}")
            readonly += ((table, data),)
            unsigned_switch_targets.update(targets)
        computed_branches[0x7f7a8] = tuple(sorted(unsigned_switch_targets))
        if 0x7333c in instructions:
            if word(0x8d674) != 0x7333d or word(0x8d678) != 0x72ff9 or word(0x8d694) != 0x746b1:
                raise ValueError("unexpected original music module vtable")
            signed_helpers = {0x7f7ac: (1, "b", 0x7f7c0), 0x7f7c4: (2, "h", 0x7f7e0)}
            for name, _, code in units:
                if not name.startswith("session_skin_music_"):
                    continue
                for insn in code.values():
                    for operation, _, operands, _ in insn.ops:
                        if operation != "CALL" or operands[0].address not in signed_helpers:
                            continue
                        width, kind, dispatch = signed_helpers[operands[0].address]
                        base = insn.next
                        count = int.from_bytes(image.read_guest(base, width), "little")
                        table = image.read_guest(base, width * (count + 2))
                        targets = {base + 2 * off for off in struct.unpack(f"<{count + 1}{kind}", table[width:])}
                        if not all(pc in instructions and instructions[pc].mode for pc in targets):
                            raise ValueError(f"untranslated music switch at {base:#x}")
                        readonly += ((base, table),)
                        computed_branches[dispatch] = tuple(sorted(targets | set(computed_branches.get(dispatch, ()))))
            trace_points += (0x72ff8, 0x746b0, 0x7333c)
        if 0x74104 in instructions:
            if word(0x8d66c) != 0x7424b or word(0x8d670) != 0x74105:
                raise ValueError("unexpected original music destructor vtable")
            if not {0x74104, 0x7424a}.issubset(indirect_targets):
                raise ValueError("original music destructor slots were not registered")
        if 0x6f89c in instructions:
            for slot, entry in ((0x8d51c, 0x6f89c), (0x8d538, 0x6f7d6)):
                if word(slot) != entry | 1 or entry not in indirect_targets:
                    raise ValueError(f"unexpected original transform clone vtable slot at {slot:#x}")
            for slot, entry, name in (
                (0x8d514, 0x6f9a4, "__ZN21PTransformPivotNode3DD1Ev"),
                (0x8d518, 0x6f984, "__ZN21PTransformPivotNode3DD0Ev"),
                (0x8d530, 0x6f9bc, "__ZN16PTransformNode3DD1Ev"),
                (0x8d534, 0x6f964, "__ZN16PTransformNode3DD0Ev"),
            ):
                symbol, addend = external[slot]
                if symbol.name != name or symbol.library != "self" or addend or word(slot) or not instructions[entry].mode:
                    raise ValueError(f"unexpected original transform destructor relocation at {slot:#x}")
                readonly = ((slot, struct.pack("<I", entry | 1)),) + readonly
                indirect_targets.append(entry)
        if 0x6515a in instructions:
            for slot, entry in ((0x8d49c, 0x69712), (0x8d30c, 0x63e7a), (0x8d378, 0x64712),
                                (0x8d3e4, 0x6515a)):
                if word(slot) != entry | 1 or entry not in indirect_targets:
                    raise ValueError(f"unexpected hierarchy release target at {slot:#x}")
            for slot, entry, name in ((0x8d470, 0x6651c, "__ZN10PBlendNodeD1Ev"),
                                      (0x8d474, 0x664fc, "__ZN10PBlendNodeD0Ev")):
                symbol, addend = external[slot]
                if symbol.name != name or symbol.library != "self" or addend or word(slot) or not instructions[entry].mode:
                    raise ValueError(f"unexpected original blend destructor relocation at {slot:#x}")
                readonly = ((slot, struct.pack("<I", entry | 1)),) + readonly
                indirect_targets.append(entry)
        if 0x625ae in instructions:
            for slot, entry in ((0x8d4b8, 0x6ba9a), (0x8d05c, 0x5bda0), (0x8d0d0, 0x61372),
                                (0x8d27c, 0x623b0), (0x8d15c, 0x6252e), (0x8d234, 0x625ee),
                                (0x8d114, 0x624ee), (0x8d1ec, 0x625ae), (0x8d1a4, 0x6256e)):
                if word(slot) != entry | 1 or entry not in indirect_targets:
                    raise ValueError(f"unexpected original animation or mesh destructor at {slot:#x}")
        if 0x77080 in instructions:
            table = image.read_guest(0x7709a, 6)
            offsets = struct.unpack("<5b", table[1:])
            targets = tuple(sorted({0x7709a + 2 * offset for offset in offsets}))
            if table[0] != 4 or word(0x8b03c) != 0x85280 or not all(
                    pc in instructions and instructions[pc].mode for pc in targets):
                raise ValueError("untranslated original UTF-8 decoder switch")
            readonly += ((0x7709a, table), (0x8b03c, image.read_guest(0x8b03c, 4)))
            computed_branches[0x7f7c0] = tuple(sorted(set(targets) | set(computed_branches[0x7f7c0])))
        computed_branches.update({
            0x5cf8c: (0x5c1e2, word(skin_vptr + 0x1c) & ~1),
            0x6bd0c: (word(skin_vptr + 0x24) & ~1,),
            0x5c212: tuple(word(vptr + 8) & ~1 for vptr in (animation_vptr, lod_vptr)),
        })
        if 0x64c5e in instructions:
            if word(0x3c944) != 0xe12fff12 or word(0x8d428) != 0x64c5f:
                raise ValueError("unexpected SetAnimationTime tail dispatch")
            computed_branches[0x3c944] = tuple(entry for slot in (0x8d428, 0x8d3bc)
                                              if (entry := word(slot) & ~1) in instructions)
        # The first skinned model exercises these concrete slots in the touchHLE trace.
        for site, slot, target in (
            (0x6edb0, 0x8d520, 0x6f77d),
            (0x6b22c, 0x6b22c + word(0x6b2f0), 0x3c94c),
            (0x63e46, 0x8d3e8, 0x65203),
            (0x693fe, 0x8d1f0, 0x629ff),
            (0x64914, 0x8d3fc, 0x64a9d),
            (0x638bc, 0x8d434, 0x64e51),
        ):
            if word(slot) != target:
                raise ValueError(f"unexpected original animation call at {site:#x}")
            readonly += ((slot, image.read_guest(slot, 4)),)
            if site == 0x6b22c:
                computed_branches[site] = (target & ~1,)
        computed_calls += tuple(
            pc for name, _, code in units if name.startswith("session_skin_")
            for pc, insn in code.items() if not insn.mode
            and any(op == "CALLIND" for op, *_ in insn.ops) and word(pc - 4) & 0x0fffffff == 0x01a0e00f)
        indirect_targets.append(word(skin_vptr + 0x10) & ~1)
        bundle_macros.update({"HAS_VFS_SKIN": 1, "TITLE_STARTUP_BOUNDARY": 0x34520})
        trace_points += (0x3b764, 0x3b7e8, 0x3b838, 0x3b840, 0x3b860, 0x3b864,
                         0x6bce4, 0x6bd0c, 0x65c04, 0x5d692, 0x3bbc0, 0x3bbd0,
                         0x63e46, 0x693fe, 0x64914, 0x638bc, 0xde3c, 0xde5c,
                         0x31dd4, 0x3200c, 0x31a2c, 0x31a7c)
        if 0x34520 in instructions:
            strings = section("__TEXT,__cstring")
            original_strings = image.read_guest(strings.address, strings.size)
            readonly += ((strings.address, original_strings),)
            present = {address for address, _ in resource_paths}
            address = strings.address
            for value in original_strings.split(b"\0"):
                if address not in present and value.startswith((b"data/", b"data\\")):
                    resource_paths += ((address, value.decode("ascii")),)
                address += len(value) + 1
            if (word(0x346f4), "data/other/podium.trk") not in resource_paths:
                raise ValueError("unresolved original menu scene path")
            bundle_macros.update({"HAS_VFS_SCENE": 1, "TITLE_STARTUP_BOUNDARY": 0x32028})
            trace_points += (0x34520, 0x3454c, 0x34584, 0x34594, 0x345ac, 0x41918, 0x41930, 0x4197c)
            if 0x32028 in instructions:
                save_path = word(0x1dea4)
                if string(save_path) != "saves/state.sav":
                    raise ValueError("unexpected original game state path")
                resource_paths += ((save_path, "saves/state.sav"),)
                bundle_macros.update({"HAS_VFS_MENU_INIT_TAIL": 1, "TITLE_STARTUP_BOUNDARY": 0x2b450})
                trace_points += (0x32028, 0x3205c, 0x32068, 0x320b0, 0x320c4, 0x320e4)
            if 0x31690 in instructions:
                if word(0x8c2ec) != 0x31690 or word(0x31724) != 0x979ff102:
                    raise ValueError("unexpected original menu state callback or jump table")
                jump_table = image.read_guest(0x3172c, 23 * 4)
                readonly += ((0x3172c, jump_table),)
                computed_branches[0x34228] = (0x31690,)
                computed_branches[0x31724] = tuple(sorted({target for target, in struct.iter_unpack("<I", jump_table)
                                                           if target in instructions}))
                if menu_items != 0x8c2f4:
                    raise ValueError("unexpected original theMenu descriptor table")
                # Each MenuItem holds init, update and render member pointers in that order.
                # Match the original function mode and admit only exported bodies.
                menu_records = tuple(struct.iter_unpack("<10I", image.read_guest(menu_items, 25 * 40)))
                for site, field in ((0x33ca8, 0), (0x33ff0, 2), (0x33bc0, 4)):
                    if site not in instructions:
                        continue
                    available = set()
                    for row in menu_records:
                        target, adjustment = row[field:field + 2]
                        entry = target & ~1
                        if target and not adjustment & 1 and entry in instructions and instructions[entry].mode == target & 1:
                            available.add(entry)
                    computed_branches[site] = tuple(sorted(available))
                trace_points += (0x31690, 0x31724, 0x31788, 0x3422c)
                if 0x317c8 in instructions:
                    trace_points += (0x317c8, 0x317d8, 0x31800, 0x3180c, 0x31900)
            if 0x4eea4 in instructions:
                if word(0x8cf08) != 0x4eea4 or image.read_guest(0x4eea4, 8) != bytes.fromhex("0000a0e31eff2fe1"):
                    raise ValueError("unexpected original LicenseManager::getProtectedImage")
                trace_points += (0x31538,)
            if 0x2b450 in instructions:
                trace_points += (0x2b450, 0x2b460, 0x2b4a4, 0x2b4bc, 0x2b520)
            if 0x7cbf6 in instructions:
                if word(0x2b4b8) != 0x1593f008:
                    raise ValueError("unexpected original PCallMonitor start dispatch")
                computed_branches[0x2b4b8] = (0x7cbf6,)
                trace_points += (0x7cbf6, 0x2b4c8, 0x7dfaa, 0x7dee4, 0x2a944, 0x7eb44, 0x67afe, 0x7ec04)
            if 0x7f3e0 in instructions:
                timer_slot = 0x8ddc8
                timer_symbol, addend = external[timer_slot]
                timer_class = guest_base + 0x39c0
                if timer_symbol.name != "_OBJC_CLASS_$_NSTimer" or addend:
                    raise ValueError("unexpected NSTimer class reference")
                readonly += ((timer_slot, struct.pack("<I", timer_class)),)
                for macro, name, slot in (
                    ("TIMER_SCHEDULE", "scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:", 0x8dd3c),
                    ("RUN_FRAME", "runFrame", 0x8dd40),
                    ("START_ANIMATION", "startAnimation", 0x8dd50),
                    ("KEY_VISIBLE", "makeKeyAndVisible", 0x8dd4c),
                    ("PRESENT", "presentRenderbuffer:", 0x8dcec),
                ):
                    selector = word(slot)
                    if string(selector) != name:
                        raise ValueError(f"unexpected frame selector {name} at {slot:#x}")
                    readonly += ((slot, image.read_guest(slot, 4)),)
                    selectors[macro] = selector
                delegate_methods = methods(record)
                for name, expected in (("startAnimation", 0x7f3e1), ("runFrame", 0x7f6d5)):
                    if delegate_methods[name][2] != expected or (expected & ~1) not in instructions:
                        raise ValueError(f"unexpected delegate IMP for {name}")
                entries += (0x7f3e0, 0x7f6d4)
                for slot, expected in ((0x8e1f4, 0xc), (0x8e1f8, 0x10), (0x8de94, 0x44),
                                       (0x8e074, 0x2c), (0x8e080, 0x38), (0x8e084, 0x3c), (0x8e088, 0x40)):
                    if slot in external or word(slot) != expected:
                        raise ValueError(f"unexpected Objective-C frame ivar offset at {slot:#x}")
                    readonly += ((slot, image.read_guest(slot, 4)),)
                for start, size in ((0x7e3f0, 4), (0x8dcf0, 8), (0x8dcfc, 4), (0x8dd08, 4)):
                    readonly += ((start, image.read_guest(start, size)),)
                bundle_macros.update({"HAS_FRAME_LIFECYCLE": 1, "TIMER_CLASS": timer_class,
                                      "START_ANIMATION_ENTRY": 0x7f3e1, "RUN_FRAME_ENTRY": 0x7f6d5})
                trace_points += (0x7e45c, 0x7f566, 0x7f41a, 0x7f41e, 0x7f6d4, 0x7df04)
                if 0x4c150 in instructions:
                    selector, _, entry = methods(view_record)["drawView"]
                    if word(0x8dd30) != selector or entry != 0x7eb45 or word(0x8da50) != 0x7d4e7:
                        raise ValueError("unexpected original display update or drawView method")
                    selectors["DRAW_VIEW"] = selector
                    entries += (entry & ~1,)
                    readonly += ((0x8dd30, image.read_guest(0x8dd30, 4)),)
                    indirect_targets.extend((0x4c150, 0x313a8, 0x7d4e6))
                    bundle_macros.update({"HAS_TITLE_RENDER": 1, "DRAW_VIEW_ENTRY": entry})
                    for slot, address in ((0x8b088, 0x8275c), (0x8b08c, 0x827a0)):
                        table, symbol, index = indirect[slot]
                        if word(slot) != address or table.kind != 6 or symbol is not None or index != 0x80000000:
                            raise ValueError(f"unexpected original GLES orientation matrix at {slot:#x}")
                        frame_matrices += ((address, struct.unpack("<16i", image.read_guest(address, 64))),)
                    trace_points += (0x2a9dc, 0x2aa80, 0x33bc0, 0x4c150, 0x33bc4, 0x33bec,
                                     0x7d4e6, 0x7eb34, 0x7ec08)
                    if 0x4ee80 in instructions:
                        if word(0x8ceec) != 0x4ee80 or image.read_guest(0x4ee80, 8) != bytes.fromhex("0000a0e31eff2fe1"):
                            raise ValueError("unexpected original LicenseManager::demoMode")
                        trace_points += (0x4c5b0,)
                    if 0x4ee88 in instructions:
                        if word(0x8cef0) != 0x4ee88 or word(0x4ee88) != 0xe12fff1e:
                            raise ValueError("unexpected original LicenseManager::init")
                        trace_points += (0x4ee88, 0x4ba2c)
                    if 0x4ee9c in instructions:
                        for slot, entry in ((0x8cf00, 0x4ee9c), (0x8cf04, 0x4eea0)):
                            if word(slot) != entry or word(entry) != 0xe12fff1e or entry not in instructions:
                                raise ValueError(f"unexpected original LicenseManager lifecycle at {slot:#x}")
                        trace_points += (0x4ee9c, 0x4eea0, 0x1b4b4)
                        for site, field, table_register in ((0x1adf0, 0x1c, 3), (0x1ae34, 0x20, 3),
                                                            (0x1b8f8, 0x20, 1)):
                            if site not in instructions:
                                continue
                            target = word(0x8cee4 + field)
                            restore = word(site - 4)
                            if (word(site) != 0xe12fff13 or restore & 0xffff0008 != 0xe8bd0000
                                    or word(site - 8) != (0xe5903000 | table_register << 16 | field)
                                    or word(site - 12) != (0xe5900000 | table_register << 12)
                                    or word(site - 16) != 0xe59001ac
                                    or target not in instructions or instructions[target].mode):
                                raise ValueError(f"unexpected original engine lifecycle dispatch at {site:#x}")
                            computed_branches[site] = (target,)
                        if 0x1ae34 in instructions:
                            trace_points += (0x1ad58, 0x1adf4, 0x4a17c, 0x17e54)
                    if 0x57f56 in instructions:
                        for site, slot in ((0x14828, 0x14), (0x1486c, 0x14), (0x148b0, 0x10),
                                           (0x149cc, 0x10), (0x14ae8, 0x14), (0x14b1c, 0xc), (0x15584, 0xc)):
                            if site not in instructions:
                                continue
                            target = word(font_vptr + slot)
                            if word(site) != 0xe12fff1c or not target & 1 or (target & ~1) not in instructions:
                                raise ValueError(f"unexpected Unicode font dispatch at {site:#x}")
                            computed_branches[site] = (target & ~1,)
                        bundle_macros["HAS_GLYPH_RENDER"] = 1
                        trace_points += (0x57f56, 0x5a53c, 0x67970)
                    if 0x4d740 in instructions:
                        if word(0x4e124) != 0x4d740 or word(0x44a58) != 0xe12fff3c:
                            raise ValueError("unexpected original language touch callback")
                        indirect_targets.extend((0x4d740, 0x481b8, 0x48390, 0x48574))
                        trace_points += (0x44a5c, 0x4d740, 0x31818, 0x3184c,
                                         0x4860c, 0x48574, 0x481b8, 0x48390)
                    if 0x49efc in instructions:
                        if word(0x350b8) != 0x112fff32:
                            raise ValueError("unexpected original message-box callback dispatch")
                        for slot, target in ((0x4a8a8, 0x49efc), (0x4a8b0, 0x49ed8)):
                            if word(slot) != target or target not in instructions or instructions[target].mode:
                                raise ValueError(f"unexpected original race exit callback at {slot:#x}")
                            indirect_targets.append(target)
                    if 0x4e52c in instructions:
                        # These callback pointers are loaded by the original touch-area registration functions.
                        touch_callbacks = ((0x4e3b0, 0x4e52c), (0x4cf7c, 0x4c9dc), (0x4cf78, 0x4ca08),
                                           (0x4d444, 0x4cb28), (0x4cdb0, 0x4cb40), (0x4d074, 0x4d8e0),
                                           (0x22b20, 0x22674), (0x34ee4, 0x34c44))
                        for slot, touch_target in touch_callbacks:
                            if word(slot) != touch_target or touch_target not in instructions or instructions[touch_target].mode:
                                raise ValueError(f"invalid original touch callback pointer at {slot:#x}")
                            indirect_targets.append(touch_target)
                        trace_points += tuple(touch_target for _, touch_target in touch_callbacks)
                    if 0x71a72 in instructions:
                        trace_points += (0x71a72, 0x7175c)
                    if 0x32b8 in instructions and 0x70e2a in instructions:
                        # AudioManager tail-calls the vtable slot for a sampled sound.
                        target = word(0x8d63c)
                        if word(0x32ac) != 0xe5913014 or word(0x32b8) != 0xe12fff13 or \
                                target != word(0x8d578) or target != 0x70e2b:
                            raise ValueError("unexpected original sound frequency dispatch")
                        computed_branches[0x32b8] = (target & ~1,)
                        trace_points += (0x32b8, 0x70e2a)
                    if 0x4f004 in instructions:
                        media = word(0x8dd70)
                        media_record = word(media + 16)
                        if string(word(media_record + 16)) != "iMediaPlayer" or word(media_record + 8) != 12:
                            raise ValueError("unexpected iMediaPlayer layout")
                        for name, macro, target in (
                            ("getStatus", "STATUS", 0x4eee0), ("stopMovie", "STOP", 0x4eef4),
                            ("myMovieFinishedCallback:", "FINISH", 0x4ef34), ("playMovie:", "PLAY", 0x4f004),
                        ):
                            selector, _, entry = methods(media_record)[name]
                            if entry != target or target not in instructions:
                                raise ValueError(f"unexpected iMediaPlayer method {name}")
                            selectors["MOVIE_" + macro] = selector
                            bundle_macros["MOVIE_" + macro + "_ENTRY"] = entry
                            entries += (entry,)
                        for slot, macro, name in (
                            (0x8dc68, "STOP_PLAYER", "stop"), (0x8dc6c, "REMOVE_OBSERVER", "removeObserver:name:object:"),
                            (0x8dc70, "PLAY_PLAYER", "play"), (0x8dc74, "ADD_OBSERVER", "addObserver:selector:name:object:"),
                            (0x8dc7c, "DEFAULT_CENTER", "defaultCenter"), (0x8dc80, "BACKGROUND", "setBackgroundColor:"),
                            (0x8dc84, "WHITE", "whiteColor"), (0x8dc88, "SCALING", "setScalingMode:"),
                            (0x8dc8c, "CONTENT_URL", "initWithContentURL:"), (0x8dc90, "FILE_URL", "initFileURLWithPath:"),
                            (0x8dc94, "APPEND", "stringByAppendingString:"), (0x8dc98, "CSTRING", "initWithCString:"),
                            (0x8dc9c, "RESOURCE", "resourcePath"), (0x8dca0, "BUNDLE", "mainBundle"),
                            (0x8dcac, "RELEASE", "release"), (0x8dcb0, "INIT", "init"),
                        ):
                            selector = word(slot)
                            if string(selector) != name:
                                raise ValueError(f"unexpected movie selector {slot:#x}")
                            selectors["MOVIE_" + macro] = selector
                        for index, (slot, macro, name) in enumerate((
                            (0x8dd74, "BUNDLE", "NSBundle"), (0x8dd78, "STRING", "NSString"),
                            (0x8dd7c, "URL", "NSURL"), (0x8dd80, "CONTROLLER", "MPMoviePlayerController"),
                            (0x8dd84, "COLOR", "UIColor"), (0x8dd88, "CENTER", "NSNotificationCenter"),
                        )):
                            symbol, addend = external[slot]
                            if symbol.name != "_OBJC_CLASS_$_" + name or addend:
                                raise ValueError(f"unexpected movie class relocation {name}")
                            address = (BUNDLE_CLASS + class_delta if index == 0 else guest_base + 0x3180 if index == 1
                                       else guest_base + 0x3a40 + 0x20 * (index - 2))
                            readonly += ((slot, struct.pack("<I", address)),)
                            bundle_macros["MOVIE_" + macro + "_CLASS"] = address
                        if indirect[0x8b038][1].name != "_MPMoviePlayerPlaybackDidFinishNotification":
                            raise ValueError("unexpected movie completion notification relocation")
                        note_offset = 0x3880
                        # Resolve the import ahead of the raw non-lazy pointer section.
                        readonly = ((0x8b038, struct.pack("<I", guest_base + note_offset)),) + readonly
                        readonly += ((0x8dc68, image.read_guest(0x8dc68, 0x4c)),
                                     (0x8dd70, image.read_guest(0x8dd70, 4)),
                                     (0x8de8c, image.read_guest(0x8de8c, 8)),
                                     (0x4eef0, image.read_guest(0x4eef0, 4)))
                        for source, offset, size in ((0x8e47c, 0x3860, 8), (0x8e3dc, 0x3868, 4)):
                            if any(image.read_guest(source, size)):
                                raise ValueError("unexpected initial movie globals")
                            mappings += ((source, offset, size),)
                        bundle_macros.update({"HAS_MOVIE": 1, "MEDIA_CLASS": media, "MEDIA_SIZE": 12,
                                              "MOVIE_NOTIFICATION_OFFSET": note_offset,
                                              "MOVIE_NOTIFICATION_CLASS": guest_base + 0x3ac0})
                        movie_name = word(0x4bb04)
                        if string(movie_name) != "/cbnkintroconv.mp4":
                            raise ValueError("unexpected original title movie path")
                        resource_paths += ((movie_name, string(movie_name)),)
                        trace_points += (0x4f2d0, 0x4bacc, 0x4bae0, 0x4ef34, 0x4f004, 0x4f1a4)
                    if 0x4e7f4 in instructions:
                        tutorial_callbacks = (0x47198, 0x4729c, 0x49fb4, 0x4a050, 0x4a4f4,
                                              0x4e664, 0x4e788, 0x4e86c)
                        indirect_targets.extend(pc for pc in tutorial_callbacks if pc in instructions)
                        trace_points += (0x4800c, 0x318e4, 0x318ec, 0x4e7f4, 0x47198, 0x17d94, 0x18240,
                                         0x262f8, 0x264c4, 0x180bc, 0x182d4, 0x25a10, 0x273f0)
                    if 0x3190c in instructions:
                        trace_points += (0x3190c, 0x31918, 0x472b4)
                    if 0x1acc8 in instructions:
                        trace_points += (0x1acc8, 0x262e4, 0x1b030, 0x24ff4, 0x25d44)
                        # Game's ARM wrappers tail-branch through the engine object in r0.
                        engine_vtables = (0x8bf88, 0x8c044, 0x8c0d0, 0x8c15c, 0x8c1d8)
                        for site in range(0x17d64, 0x1849c, 4):
                            if site not in instructions or instructions[site].mode:
                                continue
                            opcode = word(site)
                            reg = opcode & 15
                            if opcode & 0xfffffff0 != 0xe12fff10 or reg >= 13:
                                continue
                            load_pc = site - 4
                            restore = word(load_pc)
                            if (word(site - 8) == 0xe247d00c and restore & 0xffff0000 == 0xe8bd0000
                                    and not restore & (1 << reg)):
                                # Game::Render restores its frame before the virtual tail call.
                                load_pc -= 8
                            slot_load = word(load_pc)
                            field = slot_load & 0xfff
                            table_reg = (slot_load >> 16) & 15
                            table_pc = load_pc - 4
                            receiver_reg = 0
                            move = word(table_pc)
                            if move & 0xfffffff0 == 0xe1a00000:
                                receiver_reg = move & 15
                                table_pc -= 4
                            if (table_reg >= 13 or receiver_reg >= 13 or
                                    word(table_pc) != 0xe5900000 | (receiver_reg << 16) | (table_reg << 12) or
                                    slot_load & 0xfff0f000 != 0xe5900000 | (reg << 12) or
                                    field > 0x40 or field & 3):
                                continue
                            pointers = {word(vptr + field) for vptr in engine_vtables}
                            targets = tuple(sorted({value & ~1 for value in pointers
                                                    if value & ~1 in instructions
                                                    and instructions[value & ~1].mode == value & 1}))
                            if targets:
                                computed_branches[site] = targets
                    if 0x1f988 in instructions:
                        trace_points += (0x1f988, 0x1f59c, 0x2012c, 0x1f0ac, 0x1f230, 0x1e658, 0x1ff50)
                    if 0xcc18 in instructions:
                        trace_points += (0xcc18, 0x3634c, 0x49fd0, 0x4a88c)
                    if 0x1a600 in instructions:
                        # These update wrappers tail-call the engine's current member function.
                        updates = {
                            0x25da4: (0x1a600, 0x273f0, 0x25c1c),
                            0x1f278: (0x1a600, 0x1fbd0, 0x1f27c, 0x1f29c, 0x1f518, 0x1e1e4, 0x1e24c),
                        }
                        # GameEngine::setState loads a pair of member-pointer words from each 16-byte entry.
                        for wrapper, literal, expected_table in ((0x20e38, 0x21844, 0x8c088),
                                                                 (0x24040, 0x24998, 0x8c114)):
                            if wrapper not in instructions:
                                continue
                            if word(literal) != expected_table:
                                raise ValueError(f"unexpected engine state table at {literal:#x}")
                            rows = tuple(struct.iter_unpack("<4I", image.read_guest(expected_table, 64)))
                            if any(adjust or entry & 3 for entry, adjust, _, _ in rows):
                                raise ValueError(f"unexpected engine state member pointer at {expected_table:#x}")
                            updates[wrapper] = tuple(entry for entry, _, _, _ in rows)
                        for site, targets in updates.items():
                            if site in instructions:
                                if word(site) != 0xe12fff1c or any(
                                        target not in instructions or instructions[target].mode for target in targets):
                                    raise ValueError(f"unexpected original engine update dispatch at {site:#x}")
                                computed_branches[site] = targets
                        trace_points += (0x1a600, 0x6d4c, 0x6a88, 0xab68)
                    if 0x5c0f0 in instructions:
                        trace_points += (0x5c0f0, 0x5bb04, 0x5e7e8, 0x5e566)
                    if 0x64e08 in instructions:
                        trace_points += (0x64e08, 0x63d96)
                    if 0x58200 in instructions:
                        font_vtables = (0x8cfe8, 0x8d020)
                        for site, field in ((0x14934, 8), (0x1497c, 8), (0x14a50, 12), (0x14a98, 12)):
                            if site not in instructions:
                                continue
                            if word(site - 4) != 0xe1a0e00f or word(site) != 0xe59cf000 | field:
                                raise ValueError(f"unexpected original aligned font call at {site:#x}")
                            pointers = {word(vptr + field) for vptr in font_vtables}
                            targets = tuple(sorted({value & ~1 for value in pointers
                                                    if value & ~1 in instructions
                                                    and instructions[value & ~1].mode == value & 1}))
                            if len(targets) != len(pointers):
                                raise ValueError(f"untranslated font width method at {site:#x}")
                            computed_branches[site] = targets
                            computed_calls += (site,)
                        trace_points += (0x58200, 0x14938, 0x14980)
                    if 0x66f54 in instructions:
                        trace_points += (0x66f54,)
                    if 0x7dd4e in instructions and 0x823c in instructions:
                        target = word(0x8dac8 + 0x24)
                        if (word(0x8238) != 0xe1a0e00f or word(0x823c) != 0xe59cf024
                                or target != 0x7dd4f or not instructions[target & ~1].mode):
                            raise ValueError("unexpected original CiJoystick::GetPos dispatch")
                        computed_branches[0x823c] = (target & ~1,)
                        computed_calls += (0x823c,)
                        trace_points += (target & ~1, 0x8240)
                    if 0x10440 in instructions:
                        trace_points += (0x10440, 0xfa04, 0xf490, 0xf2ac)
                    if 0x65104 in instructions:
                        trace_points += (0x65104, 0x63a28, 0x61462, 0x65140)
                    if 0x5c04c in instructions and 0x38a94 in instructions:
                        mesh_targets = {word(vptr + 0x18) for vptr in (0x8d058, 0x8d4b4)}
                        if (word(0x38a94) != 0xe12fff13 or word(0x38a84) != 0xe5933018
                                or word(0x38a7c) != 0xe5903000 or mesh_targets != {0x5c04d}
                                or not instructions[0x5c04c].mode):
                            raise ValueError("unexpected original dynamic mesh render dispatch")
                        computed_branches[0x38a94] = (0x5c04c,)
                        trace_points += (0x5c04c, 0x0f648, 0x5b374)
                    if 0x4ad4c in instructions:
                        trace_points += (0x4ac44, 0x4ad4c, 0x4adf0, 0x4ae18, 0x46738, 0x46764, 0x46af8)
                    title_callbacks = (0x2d93c, 0x2e008, 0x4b9d8, 0x4b9dc, 0x4ba74, 0x4be44, 0x4c0dc)
                    indirect_targets.extend(target for target in title_callbacks if target in instructions)
                    if 0x2d93c in instructions:
                        trace_points += (0x2d93c,)
                    if 0x31154 in instructions:
                        if word(0x31288) != 0x8c260 or word(0x8c260) != 0x31154 or word(0x8c264):
                            raise ValueError("unexpected original Menu::DoMove member pointer")
                        indirect_targets.append(0x31154)
                        trace_points += (0x31154, 0x33b80)
                    if 0x31298 in instructions:
                        if word(0x341a0) != 0xe12fff3c:
                            raise ValueError("unexpected original menu movement dispatch")
                        indirect_targets.extend(target for target in (0x31290, 0x31298) if target in instructions)
                        trace_points += (0x31298, 0x341a4)
                    if 0x69330 in instructions:
                        bundle_macros["HAS_GL_ROM_DATA"] = 1
                    if 0x312d0 in instructions:
                        indirect_targets.append(0x312d0)
                        trace_points += (0x312d0, 0x33bf0)
                    if 0x2e008 in instructions:
                        trace_points += (0x33ff0, 0x2e008, 0x33ff4, 0x4b9dc, 0x4be44, 0x7f6dc)
                        if 0x48ca4 in instructions:
                            callbacks = (0x48ca4, 0x48fc8, 0x49b84, 0x4ca88, 0x4d7e8)
                            if any(pc not in instructions or instructions[pc].mode for pc in callbacks):
                                raise ValueError("incomplete original Options callbacks")
                            indirect_targets.extend(callbacks)
                            bundle_macros["HAS_OPTIONS_MENU"] = 1
                        for name, _, code in units:
                            require_complete = name.startswith(("session_skin_title_loop_", "session_skin_language_",
                                                               "session_skin_tutorial_", "session_skin_race_objects_",
                                                               "session_skin_options_"))
                            for pc, insn in code.items():
                                if insn.mode or (opcode := int.from_bytes(insn.code, "little")) & 0xfffffff0 != 0x979ff100:
                                    continue
                                compare = word(pc - 4)
                                if compare & 0xfff00f00 != 0xe3500000 or (compare >> 16) & 15 != opcode & 15:
                                    if require_complete:
                                        raise ValueError(f"unsupported original menu switch at {pc:#x}")
                                    continue
                                base, count = pc + 8, (compare & 255) + 1
                                table = image.read_guest(base, 4 * count)
                                targets = tuple(sorted({target for target, in struct.iter_unpack("<I", table)}))
                                if any(target not in instructions or instructions[target].mode for target in targets):
                                    if require_complete:
                                        raise ValueError(f"untranslated original menu switch at {pc:#x}")
                                    continue
                                readonly += ((base, table),)
                                computed_branches[pc] = targets
                    if 0x7f150 in instructions:
                        for suffix, macro, expected in (
                            ("Began", "TOUCH_BEGIN", 0x7f151), ("Moved", "TOUCH_MOVE", 0x7f00d),
                            ("Ended", "TOUCH_END", 0x7eed1), ("Cancelled", "TOUCH_CANCEL", 0x7e831),
                        ):
                            selector, _, entry = methods(view_record)[f"touches{suffix}:withEvent:"]
                            if entry != expected or (entry & ~1) not in instructions:
                                raise ValueError(f"unexpected original touch IMP for {suffix}")
                            selectors[macro] = selector
                            entries += (entry & ~1,)
                            bundle_macros[macro + "_ENTRY"] = entry
                        for macro, selector, slot in (
                            ("TOUCH_LOCATION", "locationInView:", 0x8dcdc),
                            ("TOUCH_ENUMERATE", "countByEnumeratingWithState:objects:count:", 0x8dce0),
                        ):
                            if string(word(slot)) != selector:
                                raise ValueError(f"unexpected touch selector {selector}")
                            selectors[macro] = word(slot)
                        for addr, size in ((0x8dcd8, 12), (0x8e06c, 8), (0x885d4, 48)):
                            readonly += ((addr, image.read_guest(addr, size)),)
                        for slot, target in ((0x14, 0x2abfc), (0x18, 0x2abd0), (0x1c, 0x2abb4)):
                            if word(skeleton_vptr + slot) != target or target not in instructions:
                                raise ValueError(f"unexpected guest touch dispatcher slot {slot:#x}")
                            indirect_targets.append(target)
                        bundle_macros.update({"HAS_TOUCH": 1, "TOUCH_SET_CLASS": guest_base + 0x39e0,
                                              "TOUCH_CLASS": guest_base + 0x3a00})
                        trace_points += (0x7f150, 0x7f00c, 0x7eed0, 0x7e23c, 0x2abd0, 0x2abb4)
    stops = ()
    if display:
        end = (0x2b450 if vfs_title else 0x2b440 if vfs_mesh else 0x2b288 if vfs_png_decode else 0x2b270 if vfs_effects else 0x2b254 if vfs_preferences else 0x2b1dc if vfs_settings else 0x2b180 if vfs_engine else 0x2b0f4 if vfs
               else 0x2b0d8 if p3d else 0x2b074 if render_init else 0x2b02c)
        stops = ((0x2b500, 0), (end, 0))
        if vfs_preferences:
            stops += ((0x2b4d0, 0),)
        if vfs_png_decode:
            if not vfs_mesh:
                stops += ((0x144a0, 0),)
            if vfs_model:
                stops += ((0x67208, 1),)
                if not vfs_skin:
                    stops += ((0x3b764, 0),)
                if not vfs_mesh:
                    stops += ((0x14458, 0),)
        elif vfs_effects:
            stops += tuple((pc, 1) for pc in (0x6ea90, 0x6ea4c, 0x6e9b4))
        if vfs_png_header:
            stops += ((0x56b14, 1),)
            if not vfs_png_decode:
                stops += ((0x5718a, 1),)
        if vfs_iff and not vfs_mesh:
            stops += ((0x5d184, 1), (0x5d35c, 1))
        if vfs_mesh:
            stops += ((0x2b4cc, 0), (0x2b30c, 0), (0x2b518, 0))
            if vfs_title:
                if vfs_karts and 0x32028 not in instructions:
                    stops += ((0x32028, 0), (0x32104, 0))
                elif not vfs_karts:
                    stops += ((0x3200c, 0), (0x31dd4, 0), (0x31de8, 0), (0x31f74, 0))
            else:
                stops += ((0x32698, 0),)
        if not eagl:
            stops += ((0x7e8ee, 1),)
        if render_init and not p3d:
            stops += ((0x5ade2, 1),)
        if vfs_members:
            if not vfs_fonts:
                stops += ((0x158ac, 0),)
        if vfs_decode:
            stops += tuple((pc, 1) for pc in (
                0x77964, 0x7a5e4, 0x7a796, 0x7a968, 0x7ab84, 0x7af64, 0x7b338, 0x7b70c,
            ))
            if not vfs_texture:
                stops += ((0x5a926 if vfs_font else 0x58556, 1),)
        if vfs_atlas:
            stops += tuple((pc, 1) for pc in (0x5644e, 0x554b6, 0x57a2c))
        if vfs_engine:
            stops += ((0x35028, 0),)
            if not vfs_settings:
                stops += ((0x435b8, 0),)
        if vfs_skin and 0x2b450 in instructions:
            startup_tail = {0x2b450, 0x2b4cc, 0x2b4d0, 0x2b500, 0x2b518, 0x35028}
            stops = tuple((pc, mode) for pc, mode in stops if pc not in startup_tail or pc not in instructions)
    phases = (0x182d4, 0x4a88c, 0x180bc, 0x49fd0, 0x48390, 0x33bc4)
    profile_phases = fast_memory and all(pc in instructions for pc in phases)
    compatibility_points = []
    if vfs_skin and 0x7524a in instructions and 0x7527a in instructions:
        # Pause → Quit confirms the original system-manager notification. The
        # iOS manager inherits this Thumb slot from PGameSystemManager.
        slot = pi_vptr + 0xc
        if (slot != 0x8db4c or word(slot) != 0x7524b or word(0x8d744) != 0x7524b or
                word(0x7527a) & 0xffff != 0x4798 or word(0x7524a) & 0xffff != 0x4770 or
                not instructions[0x7524a].mode or not instructions[0x7527a].mode):
            raise ValueError('unexpected original PGameDispatcher::Exit virtual call')
        computed_branches[0x7527a] = (0x7524a,)
        compatibility_points.extend((0x75266, 0x7524a, 0x7527c))
        if 0x71440 in instructions:
            audio_stop = virtual_stream_calls(word, instructions, (0x3680,), (0x8d5fc, 0x8d9e4))
            if audio_stop[0x3680] != (0x71440,):
                raise ValueError('unexpected original AudioManager::Disable stop target')
            computed_branches.update(audio_stop)
            compatibility_points.extend((0x3680, 0x71440))
        if 0x147d0 in instructions and 0x5a6fc in instructions:
            if (word(0x147c8) != 0xe5933020 or word(0x147cc) != 0xe8bd4090 or
                    word(0x147d0) != 0xe12fff13 or word(font_vptr + 0x20) != 0x5a6fd or
                    not instructions[0x5a6fc].mode):
                raise ValueError('unexpected original Fonts::Release tail call')
            computed_branches[0x147d0] = (0x5a6fc,)
            compatibility_points.append(0x147d0)
        if 0x7dfcc in instructions:
            computed_branches.update(virtual_stream_calls(word, instructions, (0x7e3d8,), (pi_vptr,)))
            if (computed_branches[0x7e3d8] != (0x7dfcc,) or calls.get(0x7f6e2) != exit_stub or
                    instructions[0x7f6e2].next != 0x7f6e6):
                raise ValueError('unexpected original runFrame exit path')
            bundle_macros.update({'APPLICATION_EXIT': exit_stub, 'APPLICATION_EXIT_RETURN': 0x7f6e7})
            compatibility_points.extend(pc for pc in (0x48198, 0x7e3d8, 0x7dfcc, 0x7e02c, 0x7d538,
                                                       0x753b8, 0x753d0, 0x753dc, 0x2aeb4, 0x7f6e2)
                                        if pc in instructions)
    if 0x1b8f8 in computed_branches and 0x1f5bc in instructions:
        compatibility_points.extend((0x4eea0, 0x1f5bc))
    if widescreen:
        if (not vfs_skin or 0x2c858 not in instructions or word(0x2c854) != 0xfa00ee54
                or word(0x2cd34) != 0x0ba7 or word(0x2c84c) != 0xe28d2e12):
            raise ValueError("unexpected original culling projection capture")
        bundle_macros["WIDE_PROJECTION_POINT"] = 0x2c858
        compatibility_points.append(0x2c858)
        for name, pc, opcode in (("WIDE_HUD_RIGHT", 0x1f0f4, 0xebffe920),
                                 ("WIDE_HUD_LEFT", 0x1f104, 0xe1a00004),
                                 ("WIDE_HUD_MINIMAP", 0x1f124, 0xe1a00004),
                                 ("WIDE_HUD_LAST_LAP", 0x1c8f8, 0xebffe677),
                                 ("WIDE_HUD_RESET", 0x1f158, 0xe5940428),
                                 ("WIDE_MENU_FRAME_BEGIN", 0x2f954, 0xe92d40f0),
                                 ("WIDE_MENU_FRAME_END", 0x2fd20, 0xe59d0008),
                                 ("WIDE_PAUSE_VEIL_BEGIN", 0x4a018, 0xebff7bdf),
                                 ("WIDE_PAUSE_VEIL_END", 0x4a01c, 0xe5943334),
                                 ("WIDE_OPTIONS_VEIL_BEGIN", 0x49be4, 0xebff7cec),
                                 ("WIDE_OPTIONS_VEIL_END", 0x49be8, 0xea000000)):
            if name.startswith("WIDE_OPTIONS_") and 0x49b84 not in instructions:
                continue
            if pc not in instructions or word(pc) != opcode:
                raise ValueError(f"unexpected original HUD draw boundary at {pc:#x}")
            bundle_macros[name] = pc
            compatibility_points.append(pc)
        compatibility_points.extend(pc for pc in (0x71b0c, 0x70efc, 0x2b14) if pc in instructions)
        if 0x74104 in instructions:
            compatibility_points.extend((0x74104, 0x74154, 0x74182))
        if 0x6f89c in instructions:
            compatibility_points.extend((0x6f89c, 0x6b57c))
        if 0x6515a in instructions:
            compatibility_points.extend((0x6515a, 0x651d8))
        if 0x625ae in instructions:
            compatibility_points.extend((0x625ae, 0x625c0))
        if wide_map:
            for name, pc, opcode in (("WIDE_MAP_BEGIN", 0x34734, 0xe92d40f0),
                                     ("WIDE_MAP_END", 0x34afc, 0xe247d018)):
                if pc not in instructions or word(pc) != opcode:
                    raise ValueError(f"unexpected original minimap boundary at {pc:#x}")
                bundle_macros[name] = pc
                compatibility_points.append(pc)
        if view_depth_test or wide_course_depth:
            if word(0x1ae4c) != 0xe58d1024 or word(0x1afe8) != 0xe59d2024:
                raise ValueError("unexpected original view depth stack slot")
            points = (("VIEW_DEPTH_TEST_COURSE", 0x1ae50, 0xfa0170ac),
                      ("VIEW_DEPTH_TEST_FRUSTUM", 0x1afb4, 0xfa013660),
                      ("VIEW_DEPTH_TEST_SCENE", 0x1afec, 0xeb008866))
            if view_depth_test:
                points += (("VIEW_DEPTH_TEST_MENU", 0x322e0, 0xfa00d995),
                           ("VIEW_DEPTH_TEST_BUCKET_REJECT", 0x3998, 0xe3a00000))
            if wide_course_depth:
                bundle_macros["WIDE_COURSE_DEPTH"] = 525 * 65536
            for name, pc, opcode in points:
                if pc not in instructions or word(pc) != opcode:
                    raise ValueError(f"unexpected original view depth boundary at {pc:#x}")
                bundle_macros[name] = pc
                compatibility_points.append(pc)
        if portal_view_test:
            for name, pc, opcode in (("WIDE_PORTAL_BEGIN", 0x3dd58, 0xebfffe5c),
                                     ("WIDE_PORTAL_END", 0x3dd5c, 0xe59f30c0)):
                if pc not in instructions or word(pc) != opcode:
                    raise ValueError(f"unexpected original scene portal boundary at {pc:#x}")
                bundle_macros[name] = pc
                compatibility_points.append(pc)
        if wide_visibility:
            points = (("WIDE_VISIBILITY_RESET", 0x540ec, 0xebfebdec),
                      ("WIDE_VISIBILITY_REJECT", 0x3998, 0xe3a00000),
                      ("WIDE_VISIBILITY_REFILL", 0x5020c, 0xe99d1004))
            # Check the saved caller, tree, and last group's cursors against the original frame.
            for pc, opcode in ((0x5009c, 0xe92d40f0), (0x500a4, 0xe92d0d00), (0x500a8, 0xe24dd014),
                               (0x50208, 0xe58d0010), (0x50210, 0xe59d1010), (0x5021c, 0xe593c05c),
                               (0x50228, 0xe28aa001), (0x50244, 0xe98d000a), (0x54194, 0xebffefc0)):
                if word(pc) != opcode:
                    raise ValueError(f"unexpected original visibility consumer at {pc:#x}")
            for name, pc, opcode in points:
                if pc not in instructions or word(pc) != opcode:
                    raise ValueError(f"unexpected original visibility boundary at {pc:#x}")
                bundle_macros[name] = pc
                compatibility_points.append(pc)
        if world_sky:
            for name, pc, opcode in (("WORLD_SKY_BEGIN", 0x43618, 0xe92d40f0),
                                     ("WORLD_SKY_ANGLES", 0x43650, 0xe59f1434),
                                     ("WORLD_SKY_SINGLE_SHIFT", 0x437ec, 0xfa009289),
                                     ("WORLD_SKY_SCALE", 0x438b4, 0xfa0092b9),
                                     ("WORLD_SKY_BOTTOM_SHIFT", 0x43914, 0xfa00923f),
                                     ("WORLD_SKY_TOP_SHIFT", 0x43a10, 0xfa009200)):
                if pc not in instructions or word(pc) != opcode:
                    raise ValueError(f"unexpected original sky boundary at {pc:#x}")
                bundle_macros[name] = pc
                compatibility_points.append(pc)
            for name, address, indices in (("WORLD_SKY_SINGLE_INDICES", 0x82250, bytes(range(6))),
                                            ("WORLD_SKY_BOTTOM_INDICES", 0x82256, bytes(range(8))),
                                            ("WORLD_SKY_TOP_INDICES", 0x8225e, bytes(range(8, 14)))):
                if image.read_guest(address, len(indices)) != indices:
                    raise ValueError(f"unexpected original sky strip at {address:#x}")
                bundle_macros[name] = address
    ir = Lower(meta, instructions, memory_size=guest_size, readonly=readonly,
               indirect_entries=indirect_targets, stop_calls=calls, resume_entries=entries,
               memory_aliases=mappings, save_vfp=bundle_startup, memory_base=guest_base,
               computed_branches=computed_branches, computed_calls=computed_calls,
               diagnose_memory=audio, root_return=session,
               trace_points=(*(() if release else trace_points), *compatibility_points),
               stop_addresses=stops, compact_rom=render_init, shared_returns=vfs_karts,
               shared_indirect_calls=vfs_skin, export_readonly_ranges=bool(bundle_macros.get("HAS_GL_ROM_DATA")),
               return_pc=HOST_RETURN_PC, fast_memory=fast_memory,
               phase_points=phases if profile_phases else (), local_ssa=local_ssa, indexed_rom=indexed_rom,
               indexed_dispatch=indexed_dispatch, indexed_ranges=indexed_ranges).render()
    macros = {"BASE": guest_base, "SIZE": guest_size, "START_ENTRY": meta[0], "HOST_RETURN": HOST_RETURN_PC,
              "OBJC_STUB": OBJC_STUB, "STRET_STUB": STRET_STUB, "UIKIT_STUB": UIKIT_STUB,
              "DELEGATE_CLASS": delegate, "DELEGATE_SIZE": word(record + 8), "DELEGATE_ENTRY": callback,
              "DELEGATE_STRING": cfstring, "POOL_CLASS": POOL_CLASS + class_delta,
              "SCREEN_CLASS": SCREEN_CLASS + class_delta, "WINDOW_CLASS": WINDOW_CLASS + class_delta,
              "BUNDLE_CLASS": BUNDLE_CLASS + class_delta,
              "WINDOW_GLOBAL_OFFSET": mappings[0][1], "DELEGATE_GLOBAL_OFFSET": mappings[1][1],
              **({"RELEASE": 1} if release else {}),
              **({"FRAME_PROFILE": 1} if profile_phases else {}),
              **bundle_macros,
              **{("SEL_" + name): address for name, address in selectors.items()}}
    (out / "startup.ll").write_text(ir, encoding="utf-8")
    (out / "ifuse_bindings.h").write_text(
        "// Generated from the checked Mach-O and prior startup export.\n"
        + "".join(f"#define GUEST_{name} 0x{value:x}u\n" for name, value in macros.items())
        + ("#define GUEST_STARTUP_RESOURCE_PATHS {" + ", ".join(
            f"{{0x{address:x}u, {json.dumps(path)}}}" for address, path in resource_paths) + "}\n" if resource_paths else "")
        + ("#define GUEST_FRAME_MATRICES {" + ", ".join(
            f"{{0x{address:x}u, {{{', '.join(map(str, matrix))}}}}}" for address, matrix in frame_matrices)
           + "}\n" if frame_matrices else ""),
        encoding="ascii")
    summary = {"source_sha256": prior["input_sha256"], "ipa_sha256": IPA_SHA256,
               "delegate": delegate_name, "launch_method": encoding, "nib": nib,
               "nib_present": False, "instructions": len(instructions),
               "call_boundaries": {hex(k): hex(v) for k, v in calls.items()},
               "mapped_globals": {hex(k): hex(v) for k, v, _ in mappings},
               "bindings": {key: hex(value) for key, value in macros.items()}}
    if bundle_startup:
        summary["functions"] = [{"name": name, "start": hex(region[0]), "end": hex(region[2]),
                                 "instructions": len(code)} for name, region, code in units]
    if personality_details:
        summary["personality"] = personality_details
    if audio:
        summary["audio_call_graph"] = audio_edges
    (out / "objc-bindings.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("output", type=Path)
    cli.add_argument("--bundle", action="store_true")
    cli.add_argument("--cpp", action="store_true")
    cli.add_argument("--audio", action="store_true")
    cli.add_argument("--session", action="store_true")
    cli.add_argument("--display", action="store_true")
    cli.add_argument("--eagl", action="store_true")
    cli.add_argument("--render-init", action="store_true")
    cli.add_argument("--p3d", action="store_true")
    cli.add_argument("--vfs", action="store_true")
    cli.add_argument("--vfs-members", action="store_true")
    cli.add_argument("--vfs-inflate", action="store_true")
    cli.add_argument("--vfs-decode", action="store_true")
    cli.add_argument("--vfs-font", action="store_true")
    cli.add_argument("--vfs-atlas", action="store_true")
    cli.add_argument("--vfs-texture", action="store_true")
    cli.add_argument("--vfs-fonts", action="store_true")
    cli.add_argument("--vfs-engine", action="store_true")
    cli.add_argument("--vfs-settings", action="store_true")
    cli.add_argument("--vfs-preferences", action="store_true")
    cli.add_argument("--vfs-effects", action="store_true")
    cli.add_argument("--vfs-png-header", action="store_true")
    cli.add_argument("--vfs-png-decode", action="store_true")
    cli.add_argument("--vfs-model", action="store_true")
    cli.add_argument("--vfs-iff", action="store_true")
    cli.add_argument("--vfs-mesh", action="store_true")
    cli.add_argument("--vfs-title", action="store_true")
    cli.add_argument("--vfs-karts", action="store_true")
    cli.add_argument("--vfs-skin", action="store_true")
    cli.add_argument("--release", action="store_true")
    cli.add_argument("--fast-memory", action="store_true")
    cli.add_argument("--local-ssa", action="store_true")
    cli.add_argument("--indexed-rom", action="store_true")
    cli.add_argument("--indexed-dispatch", action="store_true")
    cli.add_argument("--indexed-ranges", action="store_true")
    cli.add_argument("--widescreen", action="store_true")
    cli.add_argument("--wide-map", action="store_true")
    cli.add_argument("--view-depth-test", action="store_true")
    cli.add_argument("--wide-course-depth", action="store_true")
    cli.add_argument("--wide-visibility", action="store_true")
    cli.add_argument("--portal-view-test", action="store_true")
    cli.add_argument("--world-sky", action="store_true")
    args = cli.parse_args()
    vfs_karts = args.vfs_karts or args.vfs_skin
    vfs_title = args.vfs_title or vfs_karts
    vfs_mesh = args.vfs_mesh or vfs_title
    vfs_iff = args.vfs_iff or vfs_mesh
    vfs_model = args.vfs_model or vfs_iff
    vfs_png_decode = args.vfs_png_decode or vfs_model
    vfs_png_header = args.vfs_png_header or vfs_png_decode
    vfs_effects = args.vfs_effects or vfs_png_header
    vfs_preferences = args.vfs_preferences or vfs_effects
    vfs_settings = args.vfs_settings or vfs_preferences
    vfs_engine = args.vfs_engine or vfs_settings
    vfs_fonts = args.vfs_fonts or vfs_engine
    vfs_texture = args.vfs_texture or vfs_fonts
    vfs_atlas = args.vfs_atlas or vfs_texture
    vfs_font = args.vfs_font or vfs_atlas
    vfs_decode = args.vfs_decode or vfs_font
    vfs_inflate = args.vfs_inflate or vfs_decode
    vfs_members = args.vfs_members or vfs_inflate
    vfs = args.vfs or vfs_members
    p3d = args.p3d or vfs
    render_init = args.render_init or p3d
    eagl = args.eagl or render_init
    display = args.display or eagl
    session = args.session or display
    audio = args.audio or session
    main(args.output, args.bundle or args.cpp or audio, args.cpp or audio, audio, session, display,
         eagl, render_init, p3d, vfs, vfs_members, vfs_inflate, vfs_decode, vfs_font, vfs_atlas, vfs_texture,
         vfs_fonts, vfs_engine, vfs_settings, vfs_preferences, vfs_effects, vfs_png_header, vfs_png_decode,
         vfs_model, vfs_iff, vfs_mesh, vfs_title, vfs_karts, args.vfs_skin,
         release=args.release, fast_memory=args.fast_memory, local_ssa=args.local_ssa, indexed_rom=args.indexed_rom,
         indexed_dispatch=args.indexed_dispatch, indexed_ranges=args.indexed_ranges, widescreen=args.widescreen,
         wide_map=args.wide_map, view_depth_test=args.view_depth_test, portal_view_test=args.portal_view_test,
         world_sky=args.world_sky, wide_course_depth=args.wide_course_depth, wide_visibility=args.wide_visibility)
