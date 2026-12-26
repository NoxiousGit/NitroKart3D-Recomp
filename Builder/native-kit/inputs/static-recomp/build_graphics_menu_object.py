"""Add two Options callbacks to the verified, statically lifted 1.8 module."""

import argparse
import hashlib
import re
from pathlib import Path
import subprocess

from relax_aarch64_branches import relax
from check_release_aot import check_release_ir
from index_rom_pages import index_rom_pages


IR_SHA256 = "327e7bf0963a74302c7abbdcbe9599c42ccdf550c3c22263b98b9c09564f76ab"


def menu_ir(source, release_no_profile=False, adaptive_controls=False, hd_motion=False, updated_aot=False,
            replay_probe=False, hd_exhaust=False):
    if replay_probe and (not updated_aot or release_no_profile):
        raise ValueError("HD replay probe requires updated AOT with frame hooks")
    if hd_exhaust and not (updated_aot and adaptive_controls and hd_motion):
        raise ValueError("Exhaust hooks require the current adaptive HUD and model callbacks")
    if not updated_aot and hashlib.sha256(source).hexdigest() != IR_SHA256:
        raise ValueError("Expected the checked tick-probe LLVM module")
    check_release_ir(source)
    source = source.replace(b"\r\n", b"\n")
    if updated_aot:
        if b"\npc7524a: ; bx\n" not in source or b"\npc7dfcc: ; push\n" not in source:
            raise ValueError("Expected newly translated shutdown routines")
        required_indexes = (
            b"\n@resume_dispatch_index =", b"\n@return_dispatch_index =", b"\n@virtual_dispatch_index =",
            *(f"\n@guest_ro_index{width} =".encode() for width in (1, 2, 4, 8)),
        )
        if any(index not in source for index in required_indexes):
            raise ValueError("Updated graphics AOT must use --indexed-dispatch and --indexed-rom")
    if release_no_profile:
        source, count = re.subn(rb"  call void @guest_frame_phase\(i32 \d+\)\n", b"", source)
        if count != 6:
            raise ValueError(f"Expected six profiling calls, found {count}")
    # In this translation the entry register bank maps r0 to %s2 and r6 to %s30.
    # At OptionsInitDisplay r0 is the menu. At the GetMenuDataCurrent return
    # r6 is the menu and r0 is the selected row; native actions rejoin PlayFx.
    additions = {
        b"pc48ca4: ; stmdb": b"""
  %graphics_menu = load i32, ptr %s2, align 1
  call void @graphics_options_prepare(i32 %graphics_menu)""",
        b"pc49000: ; ldr": b"""
  %graphics_slot = load i32, ptr %s2, align 1
  %graphics_owner = load i32, ptr %s30, align 1
  %graphics_action = call i32 @graphics_options_select(i32 %graphics_owner, i32 %graphics_slot)
  %graphics_handled = icmp ne i32 %graphics_action, 0
  br i1 %graphics_handled, label %pc491bc, label %graphics_original_selection
graphics_original_selection:""",
    }
    if replay_probe:
        additions[b"pc788b8: ; ldr"] = b"""
  %rng_object = load i32, ptr %s2, align 1
  call void @guest_replay_rng(i32 %rng_object)"""
    if hd_exhaust:
        for pc, cone in (('68b8', 1), ('68d8', 1), ('6910', 0), ('6934', 0)):
            # The render-only origin and direction references are in r2/r3.
            additions[f'pc{pc}: ; bl'.encode()] = f'''
  %exhaust_origin_{pc} = load i32, ptr %s19, align 1
  %exhaust_direction_{pc} = load i32, ptr %s21, align 1
  %exhaust_cart_{pc} = load i32, ptr %s34, align 1
  %exhaust_args_{pc} = call i64 @hd_exhaust_args(i32 %exhaust_cart_{pc}, i32 %exhaust_origin_{pc}, i32 %exhaust_direction_{pc}, i32 {cone})
  %exhaust_new_origin_{pc} = trunc i64 %exhaust_args_{pc} to i32
  %exhaust_high_{pc} = lshr i64 %exhaust_args_{pc}, 32
  %exhaust_new_direction_{pc} = trunc i64 %exhaust_high_{pc} to i32
  store i32 %exhaust_new_origin_{pc}, ptr %s19, align 1
  store i32 %exhaust_new_direction_{pc}, ptr %s21, align 1'''.encode()
    if adaptive_controls:
        for pc, opcode, control, x, y, item_relative_y in (
            ("18c68", "blx", 0, 12, 19, None),  # Pause arrow: r1, r2
            ("1cd24", "bl", 1, 19, 21, 0), ("1cd54", "bl", 1, 19, 21, -1),  # Item and count
            ("255fc", "bl", 2, 19, 21, 0), ("25610", "bl", 2, 19, 21, 32),  # Tutorial and halo
        ):
            y_transform = f"""
  %control_y_{pc} = call i32 @adaptive_control_offset(i32 {control}, i32 1)
  %control_new_y_{pc} = add i32 %control_old_y_{pc}, %control_y_{pc}"""
            if item_relative_y is not None:
                y_transform = f"""
  %control_new_y_{pc} = call i32 @adaptive_item_draw_y(i32 %control_old_y_{pc}, i32 {item_relative_y})"""
            additions[f"pc{pc}: ; {opcode}".encode()] = (f"""
  %control_x_{pc} = call i32 @adaptive_control_offset(i32 {control}, i32 0)
  %control_old_x_{pc} = load i32, ptr %s{x}, align 1
  %control_old_y_{pc} = load i32, ptr %s{y}, align 1
  %control_new_x_{pc} = add i32 %control_old_x_{pc}, %control_x_{pc}""" + y_transform + f"""
  store i32 %control_new_x_{pc}, ptr %s{x}, align 1
  store i32 %control_new_y_{pc}, ptr %s{y}, align 1""").encode()
        # Both sprites in Menu::DrawButtons use r1 for the animated x position.
        for pc in ("2f834", "2f87c"):
            additions[f"pc{pc}: ; blx".encode()] = f"""
  %menu_button_x_{pc} = load i32, ptr %s12, align 1
  %menu_button_y_{pc} = load i32, ptr %s19, align 1
  %menu_button_new_x_{pc} = call i32 @adaptive_menu_button_xy(i32 %menu_button_x_{pc}, i32 %menu_button_y_{pc})
  store i32 %menu_button_new_x_{pc}, ptr %s12, align 1""".encode()
        additions[b"pc48558: ; bl"] = b"""
  %main_footer_x = call i32 @adaptive_control_offset(i32 4, i32 0)
  %main_footer_old_x = load i32, ptr %s19, align 1
  %main_footer_new_x = add i32 %main_footer_old_x, %main_footer_x
  store i32 %main_footer_new_x, ptr %s19, align 1"""
        additions[b"pc445d0: ; stmdb"] = b"""
  %control_screen_add = load i32, ptr %s2, align 1
  call void @adaptive_control_screen(i32 %control_screen_add)"""
        if updated_aot:
            # Time trial uses separate call sites from the normal race HUD.
            # Keep the split-time with the timer and restore before centered messages.
            additions[b"pc24da4: ; bl"] = b'\n  call void @adaptive_time_trial_hud_anchor(i32 1)'
            additions[b"pc24dd4: ; bl"] = b'\n  call void @adaptive_time_trial_hud_anchor(i32 -1)'
            additions[b"pc24dd8: ; cpy"] = b'\n  call void @adaptive_time_trial_hud_anchor(i32 0)'
            additions[b"pc1c0ac: ; bl"] = b"""
  %rank_x = load i32, ptr %s21, align 1
  %rank_anchored_x = call i32 @adaptive_rank_draw_x(i32 %rank_x)
  store i32 %rank_anchored_x, ptr %s21, align 1"""
        for pc, after, opcode in (("44ad4", "44ad8", "ldr"), ("44bc8", "44bcc", "cmn")):
            additions[f"pc{pc}: ; bl".encode()] = f"""
  %control_screen_{pc} = load i32, ptr %s2, align 1
  call void @adaptive_control_triggers(i32 %control_screen_{pc})""".encode()
            additions[f"pc{after}: ; {opcode}".encode()] = b"""
  call void @adaptive_control_restore()"""
    if hd_motion:
        for pc, opcode, after, after_opcode, kind, owner in (
            ('1906c', 'blx', '19070', 'ldrsh', 1, 15),
            ('190c8', 'blx', '190cc', 'sub', 2, 15),
            ('1c8f8', 'bl', '1c8fc', 'mov', 3, 30),
            ('3a880', 'bl', '3a884', 'mov', 4, 2),
            ('3a8cc', 'bl', '3a8d0', 'ldr', 5, 2),
            ('3559c', 'bl', '355a0', 'ldr', 6, 2),
            ('18d78', 'blx', '18d7c', 'mov', 7, 30),
            ('18da8', 'blx', '18dac', 'ldr', 7, 30),
            ('18dcc', 'blx', '18dd0', 'ldr', 7, 30),
            ('18de8', 'blx', '18dec', 'sub', 7, 30),
        ):
            x, y = (12, 19) if kind in (1, 2, 7) else (19, 21)
            additions[f'pc{pc}: ; {opcode}'.encode()] = f'''
  %hud_owner_{pc} = load i32, ptr %s{owner}, align 1
  %hud_x_{pc} = load i32, ptr %s{x}, align 1
  %hud_y_{pc} = load i32, ptr %s{y}, align 1
  call void @hd_hud_motion(i32 {kind}, i32 %hud_owner_{pc}, i32 %hud_x_{pc}, i32 %hud_y_{pc})'''.encode()
            additions[f'pc{after}: ; {after_opcode}'.encode()] = b'\n  call void @hd_hud_motion_end()'
        additions[b'pc3a7d8: ; str'] = b'''
  %podium_position = load i32, ptr %s27, align 1
  call void @hd_podium_position(i32 %podium_position)'''
        additions[b'pc5c0ca: ; bl'] = b'''
  %hd_mesh = load i32, ptr %s33, align 1
  %hd_batch = load i32, ptr %s15, align 1
  call void @hd_model_scope(i32 %hd_mesh, i32 %hd_batch)'''
        additions[b'pc5c0ce: ; mov'] = b'\n  call void @hd_model_scope(i32 0, i32 0)'
        if updated_aot:
            additions[b'pc5bb6a: ; bl'] = b'''
  %hd_state_mesh = load i32, ptr %s33, align 1
  %hd_state_batch = load i32, ptr %s15, align 1
  call void @hd_model_scope(i32 %hd_state_mesh, i32 %hd_state_batch)'''
            additions[b'pc5bb6e: ; mov'] = b'\n  call void @hd_model_scope(i32 0, i32 0)'
            # Set scope around renderData. The first GL draw flushes the
            # guest's pending matrix and material before using the replacement.
            additions[b'pc4ff1c: ; bl'] = b'''
  %scene_owner = load i32, ptr %s2, align 1
  %scene_instance = load i32, ptr %s15, align 1
  %scene_first = load i32, ptr %s19, align 1
  %scene_count = load i32, ptr %s21, align 1
  call void @hd_scene_object(i32 %scene_owner, i32 %scene_instance, i32 %scene_first, i32 %scene_count)'''
            additions[b'pc4ff20: ; cpy'] = b'\n  call void @hd_scene_object_end()'
            additions[b'pc42674: ; stmdb'] = b'''
  %scene_releasing = load i32, ptr %s2, align 1
  call void @hd_scene_object_release(i32 %scene_releasing)'''
            additions[b'pc41fa8: ; blx'] = b'''
  %hd_scene = load i32, ptr %s33, align 1
  %hd_leaf_batch = load i32, ptr %s31, align 1
  call void @hd_scene_model_scope(i32 %hd_scene, i32 %hd_leaf_batch)'''
            additions[b'pc41fac: ; ldrb'] = b'\n  call void @hd_model_scope(i32 0, i32 0)'
            for pc, after, owner in (('6c6c', '6c70', 31), ('6f80', '6f84', 34)):
                additions[f'pc{pc}: ; bl'.encode()] = f'''
  %hd_cart_{pc} = load i32, ptr %s{owner}, align 1
  %hd_cart_data_{pc} = load i32, ptr %s2, align 1
  call void @hd_vehicle_owner(i32 %hd_cart_{pc}, i32 %hd_cart_data_{pc})'''.encode()
                additions[f'pc{after}: ; ldr'.encode()] = b'\n  call void @hd_vehicle_owner(i32 0, i32 0)'
            # Only CartData::Render's detail argument, after the guest visibility checks.
            additions[b'pc6f80: ; bl'] += b'''
  %cart_level = load i32, ptr %s19, align 1
  %draw_level = call i32 @hd_visible_vehicle_level(i32 %cart_level)
  store i32 %draw_level, ptr %s19, align 1'''
            for wheel, (pc, after) in enumerate((('d8a0', 'd8a4'), ('d958', 'd95c'),
                                                ('d9d4', 'd9d8'), ('da6c', 'da70')), 1):
                additions[f'pc{pc}: ; bl'.encode()] = f'\n  call void @hd_vehicle_wheel(i32 {wheel})'.encode()
                additions[f'pc{after}: ; cpy'.encode()] = b'\n  call void @hd_vehicle_wheel(i32 0)'
        additions[b'pc6b0cc: ; push'] = b'''
  %hd_skin = load i32, ptr %s2, align 1
  %hd_matrices = load i32, ptr %s12, align 1
  call void @hd_model_pose(i32 %hd_skin, i32 %hd_matrices)'''
    for label, callback in additions.items():
        if source.count(label + b"\n") != 1:
            raise ValueError(f"Unexpected translated block {label!r}")
        source = source.replace(label + b"\n", label + callback + b"\n")
    declarations = b"\ndeclare void @graphics_options_prepare(i32)\ndeclare i32 @graphics_options_select(i32, i32)\n"
    if adaptive_controls:
        declarations += b"""declare i32 @adaptive_control_offset(i32, i32)
declare i32 @adaptive_item_draw_y(i32, i32)
declare i32 @adaptive_menu_button_x(i32)
declare i32 @adaptive_menu_button_xy(i32, i32)
declare void @adaptive_control_screen(i32)
declare void @adaptive_control_triggers(i32)
declare void @adaptive_control_restore()
"""
        if updated_aot:
            declarations += b'declare i32 @adaptive_rank_draw_x(i32)\n'
            declarations += b'declare void @adaptive_time_trial_hud_anchor(i32)\n'
    if hd_motion:
        declarations += b'''declare void @hd_hud_motion(i32, i32, i32, i32)
declare void @hd_hud_motion_end()
declare void @hd_podium_position(i32)
declare void @hd_model_scope(i32, i32)
declare void @hd_model_pose(i32, i32)
'''
        if updated_aot:
            declarations += b'declare void @hd_scene_model_scope(i32, i32)\n'
            declarations += b'declare void @hd_scene_object(i32, i32, i32, i32)\ndeclare void @hd_scene_object_end()\ndeclare void @hd_scene_object_release(i32)\n'
            declarations += b'declare i32 @hd_visible_vehicle_level(i32)\ndeclare void @hd_vehicle_owner(i32, i32)\ndeclare void @hd_vehicle_wheel(i32)\n'
    if replay_probe:
        declarations += b"declare void @guest_replay_rng(i32)\n"
    if hd_exhaust:
        declarations += b"declare i64 @hd_exhaust_args(i32, i32, i32, i32)\n"
    return source + declarations


def build(clang, source, output, release_no_profile=False, adaptive_controls=False, hd_motion=False, updated_aot=False,
          replay_probe=False, hd_exhaust=False, rom_page_index=False):
    if output.exists():
        raise FileExistsError(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    target = [str(clang), "--target=aarch64-linux-android28"]
    ir = menu_ir(source.read_bytes(), release_no_profile, adaptive_controls, hd_motion, updated_aot, replay_probe,
                 hd_exhaust)
    if rom_page_index:
        ir = index_rom_pages(ir)
    print("Compiling static ARM64 menu callbacks", flush=True)
    command = [*target, "-S", "-O0", "-fPIC", "-fno-global-isel",
               "-Wno-override-module", "-mllvm", "-aarch64-min-jump-table-entries=4",
               "-x", "ir", "-", "-o", "-"]
    output.with_suffix(".clang-args.txt").write_text(subprocess.list2cmdline(command) + "\n", encoding="utf-8")
    assembly = subprocess.run(command, input=ir, stdout=subprocess.PIPE, check=True)
    del ir
    print("Assembling the translated module", flush=True)
    relaxed = relax(assembly.stdout.decode().replace("\r\n", "\n"))
    del assembly
    subprocess.run([*target, "-c", "-x", "assembler", "-", "-o", str(output)],
                   input=relaxed.encode(), check=True)
    print(hashlib.sha256(output.read_bytes()).hexdigest(), output)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("clang", type=Path)
    cli.add_argument("ir", type=Path)
    cli.add_argument("output", type=Path)
    cli.add_argument("--release-no-profile", action="store_true")
    cli.add_argument("--adaptive-controls", action="store_true")
    cli.add_argument("--hd-motion", action="store_true")
    cli.add_argument("--updated-aot", action="store_true")
    cli.add_argument("--replay-probe", action="store_true")
    cli.add_argument("--hd-exhaust", action="store_true")
    cli.add_argument("--rom-page-index", action="store_true")
    args = cli.parse_args()
    build(args.clang, args.ir, args.output, args.release_no_profile, args.adaptive_controls, args.hd_motion,
          args.updated_aot, args.replay_probe, args.hd_exhaust, args.rom_page_index)
