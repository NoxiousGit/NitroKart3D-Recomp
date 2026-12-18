"""Build the original Android runtime from the authorized local source recipe."""
import argparse
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import plistlib
import shutil
import sys
import tempfile
import zipfile
from contextlib import nullcontext

sys.path.insert(0, str(Path(__file__).resolve().parent))
from NativeTools import check, invoke, run_tool, sha

EXPECTED = {
    "startup.ll": "24884583019ac5dd4da0577eb4de9434f9c3a09ca8c42422280d9c18c78b3bfd",
    "ifuse_bindings.h": "331c9168383bdf4f94891b7a8dc1b2337c2fc5dcc835e843f726069624f780b8",
    "objc-bindings.json": "4648feffad057bebbaeffc38a0906757a9f20dc58b414ef3c1b326e45c8bb6ca",
    "graphics-menu-rc105.o": "1eb3481379fce4c8eddabce237e793c7e6775d8a111618b8e9dbffb8ca91466c",
}
ELF = "25f459bfe71f9c469acd3306f35ca9bc64a08553e26359096eabd4763996e1e9"
IMAGE = Path("out/ios-analysis/CBNK1/iFuse")
IPA_SHA = "1694c8a249be4c062e2664b649ada70ee4fc18b4aed4db086b4ce392eff181e1"
DEX = "84ddc633697145a52425283a7cad8852e2b1a0161a1aa471b62cde57f5ffc4f3"
APK = "NitroKart3D-Android.apk"
LIBRARY = "libifuse_startup.so"
IMAGE_SHA = "fd8efeb2abe0ef1fc477fc4e7340f7c8ec46db2d0b25dc9f61b4d283044056b5"
RECIPE_SHA = "972ee506454aee3f9fea49976446b740c8873d21f5d4f31aaa5806e4fe5ab012"
NDK_TOOLS = {
    "clang.exe": "f2e1b93d9dd27b847773e7de61b00f1b49ae27eb20ba434297cc020f768a1dfb",
    "clang++.exe": "3da8eb6f49b741ab885854665f10d3793822232f133f8c0233a8a4cb32c97dc0",
    "ld.lld.exe": "1260f9d6e0522bd476d040203998fa03406607971c13a9aa74f3f66f1e6d1c5d",
}
INDEXED = Path("static-recomp/out/hd-performance-regression/aot-indexed")
FLAGS = ("--vfs-skin --release --fast-memory --local-ssa --indexed-rom --indexed-dispatch "
         "--widescreen --wide-map --portal-view-test --wide-course-depth --wide-visibility --world-sky").split()

SUPPLIED_TOOLS = {
    "static-recomp/lower.py": "historical-lower.py",
    "static-recomp/check_release_aot.py": "check_release_aot.py",
    "static-recomp/index_rom_pages.py": "index_rom_pages.py",
    "static-recomp/relax_aarch64_branches.py": "relax_aarch64_branches.py",
}
LEGACY_RUNNER = "static-recomp/convert_local_alchemy.py"
SUPPORT_LIBRARY = "out/reference-ios/touchHLE/touchHLE_dylibs/libstdc++.6.0.9.dylib"
SUPPORT_ARCHIVE_SHA = "a8663197dcd13d8fa4dcac3ff7d105b8cf54f0161e38d5d64b2b8ebd0df5a3d7"
SUPPORT_MEMBER = "touchHLE_dylibs/libstdc++.6.0.9.dylib"
KIT = Path(__file__).resolve().parent / "native-kit"


def phase(number, detail):
    print(f"PHASE\t{number}", flush=True)
    print(detail, flush=True)


def source_recipe(recipe, root, ipa, ndk, support=None):
    raw = recipe.read_bytes()
    doc = json.loads(raw)
    if doc["version"] != 1:
        raise ValueError("Expected the v1 local native recipe")
    pins = {name: row["sha256"] for name, row in doc["sources"].items()}
    canonical = json.dumps([pins, doc["host"], doc["ranges"]], sort_keys=True, separators=(",", ":"))
    if sha256(canonical.encode("ascii")).hexdigest() != RECIPE_SHA:
        raise ValueError("The local source manifest or its 2,192 reviewed ranges differ from the pinned recipe")
    for name, expected in NDK_TOOLS.items():
        check(ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin" / name, expected)
    supplied = Path(__file__).resolve().parent / "native"
    sources = {}
    for name, expected in pins.items():
        if name == LEGACY_RUNNER:
            continue
        relative = Path(name)
        if relative.parts[0] == "inputs" and relative.suffix == ".ipa":
            source = ipa
        elif name == SUPPORT_LIBRARY and support is not None:
            source = support
        elif name in SUPPLIED_TOOLS:
            source = supplied / SUPPLIED_TOOLS[name]
        else:
            source = (root / relative).resolve(strict=True)
            if not source.is_relative_to(root):
                raise ValueError(f"Source escapes the local kit: {name}")
        check(source, expected)
        sources[relative] = (source, expected)
    print(f"Verified {len(pins)} recipe records, {len(sources)} file hashes, "
          f"{len(doc['ranges'])} range definitions and {len(NDK_TOOLS)} NDK tool hashes.", flush=True)
    return sources, doc["host"], doc["ranges"], sha256(raw).hexdigest()


def generate_pcode(stage, builder, ranges, env, checkpoint=None):
    ipa, = (stage / "inputs").glob("*.ipa")
    image = stage / IMAGE
    plan = stage / "ranges.tsv"
    plan.write_text("nitro-ranges\t1\nsha256\t" + IMAGE_SHA + "\n"
                    + "".join("\t".join(row) + "\n" for row in ranges), encoding="utf-8")
    products = invoke(builder, "export-ranges", stage, ipa, plan, env=env, checkpoint=checkpoint)
    # The exporter already accepted a readable, unprotected Mach-O with the pinned hash.
    with zipfile.ZipFile(ipa) as archive:
        info, = (p for p in archive.namelist() if p.startswith("Payload/") and p.endswith(".app/Info.plist")
                 and p.count("/") == 2)
        executable = plistlib.loads(archive.read(info))["CFBundleExecutable"]
        image.parent.mkdir(parents=True, exist_ok=True)
        with archive.open(info.rsplit("/", 1)[0] + "/" + executable) as src, image.open("xb") as dst:
            shutil.copyfileobj(src, dst)
    check(image, IMAGE_SHA)
    with zipfile.ZipFile(products / "pcode.zip") as archive:
        expected_names = {row[0] + ".pcode.tsv" for row in ranges}
        names = archive.namelist()
        if len(names) != len(expected_names) or set(names) != expected_names:
            raise ValueError("The Ghidra archive does not contain the reviewed set of range exports")
        for name, _, _, _, expected in ranges:
            directory = stage / ("static-recomp/out/ifuse-startup" if name == "start" else INDEXED)
            directory.mkdir(parents=True, exist_ok=True)
            path = directory / (name + ".pcode.tsv")
            with archive.open(path.name) as src, path.open("xb") as dst:
                shutil.copyfileobj(src, dst)
            check(path, expected)
    return sha(products / "ranges.tsv")


def clean_environment(ndk):
    env = dict(os.environ, NITRO_BUILDER_NDK=str(ndk), NITRO_BUILDER_PYTHON=sys.executable)
    for key in ("JAVA_TOOL_OPTIONS", "JDK_JAVA_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH", "PYTHONHOME",
                "PYTHONPATH", "GHIDRA_SCRIPT_DIR", "CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH",
                "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "OBJCPLUS_INCLUDE_PATH", "LIBRARY_PATH",
                "GCC_EXEC_PREFIX", "COMPILER_PATH", "SDKROOT", "NITRO_BUILDER_STORE_PASSWORD",
                "NITRO_BUILDER_KEY_PASSWORD"):
        env.pop(key, None)
    return env


def build_runtime(stage, host_plan, builder, ndk, env, checkpoint=None):
    static = stage / "static-recomp"
    output = stage / INDEXED
    bin_dir = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    clang = bin_dir / "clang.exe"

    def call(name, args, cwd):
        log = stage / (name + ".log")
        try:
            run_tool(args, log, cwd=cwd, env=env)
        finally:
            if log.is_file():
                lines = log.read_text(encoding="utf-8", errors="replace").splitlines()[-12:]
                for line in lines:
                    if len(line) <= 1000:
                        print(line, flush=True)

    bootstrap = ("import runpy,sys; sys.argv.pop(0); sys.path.insert(0,sys.argv.pop(1)); "
                 "runpy.run_path(sys.argv[0],run_name='__main__')")

    def script(name, *args):
        return [sys.executable, "-X", "utf8", "-I", "-B", "-c", bootstrap, static / name, static, *args]

    phase(3, "Lowering from verified raw P-code to LLVM IR")
    call("lower", script("ifuse_objc.py", output, *FLAGS), static)
    for name in ("startup.ll", "ifuse_bindings.h", "objc-bindings.json"):
        check(output / name, EXPECTED[name])
    call("verify-aot", script("check_release_aot.py", output / "startup.ll"), static)
    phase(4, "Generating a new ARM64 guest object")
    guest = output / "graphics-menu-rc105.o"
    cached_guest = checkpoint / "graphics-menu-rc105.o" if checkpoint is not None else None
    if cached_guest is not None and cached_guest.is_file():
        check(cached_guest, EXPECTED[guest.name])
        shutil.copyfile(cached_guest, guest)
        check(guest, EXPECTED[guest.name])
        print("Reusing verified AOT object checkpoint", flush=True)
    else:
        call("codegen", script("build_graphics_menu_object.py", clang, output / "startup.ll", guest,
                               "--adaptive-controls", "--hd-motion", "--updated-aot", "--hd-exhaust", "--rom-page-index"),
             static)
        check(guest, EXPECTED[guest.name])
        if cached_guest is not None:
            checkpoint.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(prefix="aot-", suffix=".partial", dir=checkpoint, delete=False) as tmp:
                pending = Path(tmp.name)
            try:
                shutil.copyfile(guest, pending)
                check(pending, EXPECTED[guest.name])
                pending.replace(cached_guest)
            finally:
                if pending.exists(): pending.unlink()
    phase(5, "Compiling and linking the Android runtime")
    host = stage / "host"
    include = host / "runtime/include"
    include.mkdir(exist_ok=True)
    shutil.copyfile(output / "ifuse_bindings.h", include / "ifuse_bindings.h")
    plan = host / "native.tsv"
    plan.write_text("\n".join(host_plan) + "\n", encoding="utf-8")
    products = invoke(builder, "native-host", stage, plan, env=env)
    shutil.copyfile(products / "hd_world_catalog.h", include / "hd_world_catalog.h")
    macros = ["-D" + line.split("\t")[2] + "=1" for line in host_plan
              if line.startswith("define\truntime/objc_startup_runtime.c\t")]
    library = stage / LIBRARY
    call("link", [clang, "--target=aarch64-linux-android28", "-O2", "-fPIC", "-Wall", "-Wextra", "-Werror",
                  "-shared", "-I", include, *macros, guest, "objc_startup_runtime.c", products / "model_visual_override.o",
                  products / "hd_model_runtime.o", "-Wl,-z,max-page-size=16384", "-Wl,--no-undefined",
                  "-landroid", "-llog", "-laaudio", "-lEGL", "-lGLESv1_CM", "-lm", "-lc++_static", "-lc++abi",
                  "-o", library], host / "runtime")
    check(library, ELF)
    return library


def community_launcher(ipa, stage, builder):
    source = KIT / "launcher"
    root = stage / "launcher-input"
    lines = (source / "sources.tsv").read_text(encoding="utf-8").splitlines()
    rows = [line.split("\t") for line in lines[2:]]
    for _, name, expected in rows:
        relative = Path(name)
        if relative.is_absolute() or ".." in relative.parts or ":" in name:
            raise ValueError("Invalid launcher source path")
        target = root / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / relative, target)
        check(target, expected)
    manifest = root / "android/AndroidManifest.xml"
    text = manifest.read_text(encoding="utf-8")
    previous = 'package="org.nitrokart3d.recomp"'
    if text.count(previous) != 1:
        raise ValueError("Unexpected application ID in the launcher template")
    manifest.write_text(text, encoding="utf-8")
    engine = configured(None, "NITRO_BUILDER_REALESRGAN")
    icon_output = stage / "icon-restoration"
    print("Restoring Android launcher icon with the qualified recipe", flush=True)
    icon_log = stage / "icon-restoration.log"
    try:
        run_tool([sys.executable, "-X", "utf8", "-I", "-B", Path(__file__).with_name("restore_ipa_icon.py"),
                  ipa, engine, icon_output, "--resources-only"], icon_log, workload="light")
    except RuntimeError as exc:
        if icon_log.is_file():
            try:
                detail = icon_log.read_text(encoding="utf-8", errors="replace")[-8000:]
            except OSError:
                raise exc
            raise RuntimeError(str(exc) + "\n" + detail) from exc
        raise
    report = json.loads((icon_output / "restauration.json").read_text(encoding="utf-8"))
    print(f"Android icon restoration: {report['method']}", flush=True)
    icon_root = icon_output / "personal-res"
    pngs = sorted(icon_root.rglob("*.png"))
    if len(pngs) != 12:
        raise ValueError("Expected twelve Android icon PNGs")
    for image in pngs:
        name = "android/res/" + image.relative_to(icon_root).as_posix()
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(image, target)
        rows.append(("android", name, ""))
    for adaptive in icon_root.rglob("*.xml"):
        check(root / "android/res" / adaptive.relative_to(icon_root), sha(adaptive))
    name = "android/res/drawable-nodpi/launcher_logo.png"
    log = stage / "launcher-logo.log"
    try:
        run_tool([builder, "--cli", "launcher-logo", log, ipa, root / name], stage / "launcher-logo-tool.log", workload="light")
    finally:
        if log.is_file():
            print(log.read_text(encoding="utf-8"), flush=True)
    rows.append(("android", name, ""))
    launcher = root / "launcher.tsv"
    launcher.write_text("\n".join(lines[:2] + [f"{role}\t{name}\t{sha(root / name)}" for role, name, _ in rows])
                        + "\n", encoding="utf-8")
    return launcher


def build(recipe_sha, ndk, builder, launcher, dest, sources, host, ranges):
    if dest.exists():
        raise FileExistsError(dest)
    env = clean_environment(ndk)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="native-", dir=dest.parent, ignore_cleanup_errors=True) as scratch:
        stage = Path(scratch)
        for name, (source, expected) in sources.items():
            target = stage / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
            check(target, expected)
        ipa, = (stage / "inputs").glob("*.ipa")
        launcher = launcher or community_launcher(ipa, stage, builder)
        launcher_data = launcher.read_bytes()
        if launcher_data.decode("utf-8").splitlines()[:2] != ["nitro-launcher\t1", "dex-sha256\t" + DEX]:
            raise ValueError("The launcher 129 source plan with the pinned DEX is required")
        launcher_sha = sha256(launcher_data).hexdigest()
        phase(2, f"Exporting {len(ranges)} Ghidra ranges from the selected IPA")
        checkpoint_value = os.environ.get("NITRO_BUILDER_CHECKPOINTS")
        checkpoint = Path(checkpoint_value).resolve() if checkpoint_value else None
        ranges_sha = generate_pcode(stage, builder, ranges, env, checkpoint)
        library = build_runtime(stage, host, builder, ndk, env, checkpoint)
        phase(6, "Compiling the Android launcher and signing the APK locally")
        for key in ("NITRO_BUILDER_STORE_PASSWORD", "NITRO_BUILDER_KEY_PASSWORD"):
            if key in os.environ:
                env[key] = os.environ[key]
        package = invoke(builder, "runtime-android", stage, launcher, library, env=env)
        check(launcher, launcher_sha)
        signed = package / "NitroBuilder-Android.apk"
        with zipfile.ZipFile(signed) as archive:
            with archive.open("lib/arm64-v8a/" + LIBRARY) as member:
                if file_digest(member, "sha256").hexdigest() != ELF:
                    raise ValueError("The APK does not contain the newly linked runtime")
            if sha256(archive.read("classes.dex")).hexdigest() != DEX:
                raise ValueError("The APK does not contain the newly compiled launcher")
        result = stage / "result"
        result.mkdir()
        shutil.copyfile(signed, result / APK)
        receipt = {"recipe_sha256": recipe_sha, "profile_sha256": RECIPE_SHA,
                   "source_pins": {k.as_posix(): v[1] for k, v in sources.items()},
                   "ipa_sha256": IPA_SHA, "macho_sha256": IMAGE_SHA, "range_count": len(ranges),
                   "range_receipt_sha256": ranges_sha, "aot": EXPECTED, "ndk": NDK_TOOLS,
                   "recompiled_runtime_sha256": sha(library), "launcher_plan_sha256": launcher_sha,
                   "dex_sha256": DEX, "signed_apk_sha256": sha(result / APK)}
        if (stage / "icon-restoration/personal-res").is_dir():
            icon_root = stage / "icon-restoration/personal-res"
            report = json.loads((icon_root.parent / "restauration.json").read_text(encoding="utf-8"))
            receipt["android_icon_method"] = report["method"]
            receipt["android_icon_png_sha256"] = {path.relative_to(icon_root).as_posix(): sha(path)
                                                   for path in sorted(icon_root.rglob("*.png"))}
        (result / "native-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
        print(f"Signed APK SHA-256 {receipt['signed_apk_sha256']}", flush=True)
        result.rename(dest)


def configured(value, name):
    setting = value or os.environ.get(name)
    if not setting or not Path(setting).is_absolute():
        raise ValueError(f"Set {name} to an absolute path")
    return Path(setting).resolve(strict=True)


def support_library(archive, directory):
    check(archive, SUPPORT_ARCHIVE_SHA)
    result = directory / "libstdc++.6.0.9.dylib"
    with zipfile.ZipFile(archive) as release:
        with release.open(SUPPORT_MEMBER) as member, result.open("xb") as out:
            shutil.copyfileobj(member, out)
    return result


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("recipe", type=Path)
    cli.add_argument("ipa", type=Path)
    cli.add_argument("output", type=Path, nargs="?")
    cli.add_argument("--check", action="store_true", help="Verify input fingerprints without translating the IPA")
    cli.add_argument("--source-root")
    cli.add_argument("--ndk")
    cli.add_argument("--launcher-plan")
    cli.add_argument("--touchhle-zip")
    cli.add_argument("--builder", type=Path, default=Path(__file__).with_name("NitroKart3D-Recomp-Builder.exe"))
    args = cli.parse_args()
    if sys.flags.optimize:
        cli.error("Run with Python assertions enabled")
    if args.check == (args.output is not None):
        cli.error("Specify either --check or the new output directory")
    recipe = args.recipe.resolve(strict=True)
    ipa = args.ipa.resolve(strict=True)
    check(ipa, IPA_SHA)
    phase(1, "Checking the pinned recipe, local inputs and Android NDK")
    root = configured(args.source_root or os.environ.get("NITRO_BUILDER_SOURCE_ROOT") or str(KIT / "inputs"),
                      "NITRO_BUILDER_SOURCE_ROOT")
    ndk = configured(args.ndk, "NITRO_BUILDER_NDK")
    archive = args.touchhle_zip or os.environ.get("NITRO_BUILDER_TOUCHHLE_ZIP")
    if not archive and not (root / SUPPORT_LIBRARY).is_file():
        raise ValueError("Set NITRO_BUILDER_TOUCHHLE_ZIP to the official touchHLE v0.3.0 Windows ZIP")
    scratch = tempfile.TemporaryDirectory(prefix="nitro-support-") if archive else nullcontext()
    with scratch as directory:
        support = support_library(configured(archive, "NITRO_BUILDER_TOUCHHLE_ZIP"), Path(directory)) if archive else None
        sources, host, ranges, recipe_sha = source_recipe(recipe, root, ipa, ndk, support)
        if not args.check:
            launcher = args.launcher_plan or os.environ.get("NITRO_BUILDER_LAUNCHER_PLAN")
            if launcher:
                launcher = configured(launcher, "NITRO_BUILDER_LAUNCHER_PLAN")
            build(recipe_sha, ndk, args.builder.resolve(strict=True), launcher, args.output.resolve(),
                  sources, host, ranges)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    main()

