"""Build a local CMake Android runtime, optional translated guest, Java launcher and signed APK."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from NativeTools import check, invoke, sha


def local(root, name):
    path = (root / name).resolve()
    if not path.is_relative_to(root) or path == root or ":" in name or "\\" in name or Path(name).is_absolute():
        raise ValueError(f"Invalid project-relative path {name}")
    return path


def compile_guest(builder, stage, root, spec, inspector):
    guest = local(root, spec["image"])
    products = invoke(builder, "export-ranges", stage, guest, local(root, spec["ranges"]))
    module = stage / "guest.ll"
    if "frontend" in spec:
        # User-selected local tool. It receives the exact Ghidra exports, the image and its profile.
        subprocess.run([sys.executable, "-I", "-B", local(root, spec["frontend"]), guest,
                        products / "pcode.zip", local(root, spec["profile"]), module], check=True)
    else:
        sys.path.insert(0, str(Path(__file__).resolve().parent / "aot"))
        from lower import Lower, parse
        profile = json.loads(local(root, spec["profile"]).read_bytes())
        code, entries = {}, {}
        with zipfile.ZipFile(products / "pcode.zip") as archive:
            for unit in archive.namelist():
                raw = stage / "unit.tsv"
                raw.write_bytes(archive.read(unit))
                meta, instructions = parse(raw)
                if code.keys() & instructions.keys():
                    raise ValueError("Overlapping guest instructions")
                code.update(instructions)
                entries[unit.removesuffix(".pcode.tsv")] = meta
        first = entries[profile["entry"]]
        size, base = profile.get("memory_size", 64), profile.get("memory_base", 0x20000)
        if not (0 < size <= 1 << 30 and 0 <= base <= (1 << 32) - size):
            raise ValueError("Invalid guest RAM")
        rom = [(item["address"], local(root, item["file"]).read_bytes()) for item in profile.get("rom", [])]
        spans = sorted([(base, base + size)] + [(addr, addr + len(data)) for addr, data in rom])
        if any(lo < 0 or hi <= lo or hi > 2**32 for lo, hi in spans) or any(
                current[0] < prev[1] for prev, current in zip(spans, spans[1:])):
            raise ValueError("Invalid or overlapping guest RAM/ROM")
        addresses = [m[0] for m in entries.values()]
        llvm = Lower(first, code, root_return=True, memory_base=base, memory_size=size, readonly=rom,
                     resume_entries=[a for a in addresses if a != first[0]], indirect_entries=addresses,
                     fast_memory=True, local_ssa=True, indexed_rom=True, compact_rom=True,
                     indexed_dispatch=True, shared_returns=True).render()
        module.write_text(llvm, encoding="ascii")
    if not module.is_file() or module.stat().st_size == 0:
        raise ValueError("Guest frontend produced no LLVM module")
    shutil.copyfile(products / "ranges.tsv", inspector / "ranges.tsv")
    return module


def build(plan, dest, builder):
    if dest.exists():
        raise FileExistsError(dest)
    raw_plan = plan.read_bytes()
    doc = json.loads(raw_plan)
    target = doc["target"]
    if doc["version"] != 1 or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", target):
        raise ValueError("Expected a v1 project and a CMake shared library target")
    sdk = Path(os.environ["NITRO_BUILDER_NDK"]).resolve()
    bin_dir = Path(os.environ["NITRO_BUILDER_CMAKE_BIN"]).resolve()
    cmake = bin_dir / "cmake.exe"
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="and-", dir=dest.parent) as scratch:
        stage = Path(scratch)
        root = stage / "inputs"
        result = stage / "result"
        result.mkdir()
        for name, expected in doc["inputs"].items():
            src, dst = local(plan.parent, name), local(root, name)
            if dst.suffix.lower() in (".so", ".a", ".o", ".obj", ".apk", ".dex", ".class"):
                raise ValueError(f"Compiled input is not a project source: {name}")
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dst)
            check(dst, expected)
        output = stage / "cmake"
        toolchain = sdk / "build/cmake/android.toolchain.cmake"
        api = doc.get("api", 28)
        if type(api) != int or not 21 <= api <= 36:
            raise ValueError("Invalid Android platform")
        args = [cmake, "-S", local(root, doc["cmake"]), "-B", output, "-G", "Ninja",
                f"-DCMAKE_MAKE_PROGRAM={bin_dir / 'ninja.exe'}", f"-DCMAKE_TOOLCHAIN_FILE={toolchain}",
                "-DANDROID_ABI=arm64-v8a", f"-DANDROID_PLATFORM=android-{api}", "-DANDROID_STL=c++_static",
                "-DFETCHCONTENT_FULLY_DISCONNECTED=ON", "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384"]
        inputs = dict(doc["inputs"])
        if "guest" in doc:
            module = compile_guest(builder, stage, root, doc["guest"], result)
            ndk_bin = sdk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
            obj = stage / "guest.o"
            subprocess.run([ndk_bin / "clang.exe", f"--target=aarch64-linux-android{api}", "-fPIC",
                            "-Wno-override-module", "-O0", "-c", module, "-o", obj], check=True)
            # Schedule after add_library so an existing runtime can consume the freshly generated object.
            hook = stage / "guest.cmake"
            hook.write_text(f'if(CMAKE_SOURCE_DIR STREQUAL "{local(root, doc["cmake"]).as_posix()}" AND CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)\n'
                            f'  cmake_language(DEFER CALL target_sources {target} PRIVATE "{obj.as_posix()}")\nendif()\n',
                            encoding="utf-8")
            args.append(f"-DCMAKE_PROJECT_INCLUDE={hook}")
            shutil.copyfile(module, result / module.name)
            inputs["generated:guest.o"] = sha(obj)
        subprocess.run(args, check=True)
        subprocess.run([cmake, "--build", output, "--target", target, "--parallel", "1"], check=True)
        lib, = output.rglob("lib" + target + ".so")
        android = invoke(builder, "runtime-android", stage, local(root, doc["launcher"]), lib)
        apk = android / "NitroBuilder-Android.apk"
        with zipfile.ZipFile(apk) as archive:
            from hashlib import sha256
            packed = archive.read("lib/arm64-v8a/" + lib.name)
            if sha256(packed).hexdigest() != sha(lib):
                raise ValueError("Signed APK native payload differs from link output")
            dex_hash = sha256(archive.read("classes.dex")).hexdigest()
        shutil.copyfile(apk, result / apk.name)
        shutil.copyfile(lib, result / lib.name)
        for log in stage.glob("*.log"):
            shutil.copyfile(log, result / log.name)
        receipt = {"plan": sha256(raw_plan).hexdigest(), "inputs": inputs, "runtime": sha(lib), "apk": sha(apk),
                   "dex": dex_hash, "builder": sha(builder), "cmake": sha(cmake), "ndk": sha(sdk / "source.properties")}
        (result / "build.json").write_text(json.dumps(receipt, indent=2), encoding="utf-8")
        result.rename(dest)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("plan", type=Path)
    cli.add_argument("output", type=Path)
    cli.add_argument("--builder", type=Path, default=Path(__file__).with_name("NitroKart3D-Recomp-Builder.exe"))
    arguments = cli.parse_args()
    build(arguments.plan.resolve(), arguments.output.resolve(), arguments.builder.resolve(strict=True))
