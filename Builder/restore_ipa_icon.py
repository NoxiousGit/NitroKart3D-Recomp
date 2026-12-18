"""Restore the icon from the user's supported IPA and export private Android resources."""

import argparse
import hashlib
import json
import math
import os
import plistlib
import statistics
import subprocess
import sys
from pathlib import Path, PurePosixPath
from zipfile import ZipFile

if pillow_dir := os.environ.get("NITRO_BUILDER_PILLOW"):
    sys.path.insert(0, str(Path(pillow_dir).resolve(strict=True)))

from PIL import Image, ImageChops, ImageDraw, ImageFont, ImageOps


IPA_SHA256 = "1694c8a249be4c062e2664b649ada70ee4fc18b4aed4db086b4ce392eff181e1"
ICON_SHA256 = "c77e5eada6ee10ecbdd66fd33aaadf2f8337c557989b0bee81c50838534680c0"
SIZES = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}
ENGINE_PINS = {
    "realesrgan-ncnn-vulkan.exe": "07e49f7cbb4ede01ae4dd4c399d3a7e5846e3d2085c3128eff881e55cb7b1a0c",
    "models/realesrgan-x4plus.param": "35330ececcea33b6c397a72548e788d5d53becee4734c50b7fada36e89f10a86",
    "models/realesrgan-x4plus.bin": "713ee713b0353afaa27976f0563a64a5043bd70b9bd8936c2e26e25ebcdbcddf",
}
LANCZOS = Image.Resampling.LANCZOS


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def read_icon(ipa):
    if sha(ipa) != IPA_SHA256:
        raise ValueError("L’IPA ne correspond pas à la version 1.7.7 prise en charge.")
    with ZipFile(ipa) as archive:
        plist_name, = (member for member in archive.namelist()
                       if member.startswith("Payload/") and member.endswith(".app/Info.plist"))
        bundle = PurePosixPath(plist_name).parent
        info = plistlib.loads(archive.read(plist_name))
        icon_name = info["CFBundleIconFile"]
        icon_member = str(bundle / icon_name)
        original = archive.read(icon_member)
        if hashlib.sha256(original).hexdigest() != ICON_SHA256:
            raise ValueError("L’icône ne correspond pas au fichier référencé dans cette IPA.")
        return original, plist_name, icon_member


def restore(raw, original):
    # Keep the input's chroma and use the SR output only for bounded luminance detail.
    reference = original.resize(raw.size, LANCZOS).convert("RGB")
    luminance, cb, cr = reference.convert("YCbCr").split()
    estimate = raw.convert("YCbCr").getchannel("Y")
    merged = Image.new("L", raw.size)
    merged.putdata([
        min(255, max(0, source + round(max(-24, min(24, new - source)) * .5)))
        for source, new in zip(luminance.getdata(), estimate.getdata())
    ])
    result = Image.merge("YCbCr", (merged, cb, cr)).convert("RGB")
    hd = result.resize((1024, 1024), LANCZOS)
    hd.putalpha(original.getchannel("A").resize(hd.size, LANCZOS))
    return hd


def paste_square(canvas, icon, fraction):
    edge = round(canvas.width * fraction)
    corner = (canvas.width - edge) // 2
    square = icon.resize((edge, edge), LANCZOS).convert("RGBA")
    canvas.alpha_composite(square, (corner, corner))


def android_icons(icon, output):
    resources = output / "personal-res"
    nodpi = resources / "drawable-nodpi"
    nodpi.mkdir(parents=True)
    foreground = Image.new("RGBA", (432, 432))
    # The diagonal of the entire source fits the Android 66/108 dp safe circle.
    paste_square(foreground, icon, .43)
    foreground.save(nodpi / "nitro_foreground.png", optimize=True)
    shade = ImageOps.autocontrast(icon.convert("L"))
    mono = Image.new("RGBA", icon.size, "white")
    mono.putalpha(ImageChops.multiply(shade, icon.getchannel("A")))
    monochrome = Image.new("RGBA", (432, 432))
    paste_square(monochrome, mono, .43)
    monochrome.save(nodpi / "nitro_monochrome.png", optimize=True)
    for density, size in SIZES.items():
        folder = resources / f"mipmap-{density}"
        folder.mkdir()
        icon.resize((size, size), LANCZOS).save(folder / "nitro_launcher.png", optimize=True)
        round_icon = Image.new("RGBA", (size * 3, size * 3))
        ImageDraw.Draw(round_icon).ellipse((0, 0, round_icon.width - 1, round_icon.height - 1),
                                          fill="#1b1718")
        paste_square(round_icon, icon, .69)
        round_icon.resize((size, size), LANCZOS).save(folder / "nitro_launcher_round.png", optimize=True)
    for api in (26, 33):
        folder = resources / f"mipmap-anydpi-v{api}"
        folder.mkdir()
        mono_tag = '    <monochrome android:drawable="@drawable/nitro_monochrome" />\n' if api == 33 else ""
        adaptive = ('<?xml version="1.0" encoding="utf-8"?>\n'
                    '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
                    '    <background android:drawable="@color/nitro_icon_plate" />\n'
                    '    <foreground android:drawable="@drawable/nitro_foreground" />\n'
                    + mono_tag + '</adaptive-icon>\n')
        for variant in ("nitro_launcher", "nitro_launcher_round"):
            (folder / f"{variant}.xml").write_text(adaptive, encoding="utf-8")


def comparison(original, hd, output, method):
    width, height, tile = 888, 542, 400
    sheet = Image.new("RGB", (width, height), "#151316")
    draw = ImageDraw.Draw(sheet)
    heading = ImageFont.truetype("C:/Windows/Fonts/seguisb.ttf", 24)
    caption = ImageFont.truetype("C:/Windows/Fonts/segoeui.ttf", 17)
    draw.text((24, 19), "Nitro Kart 3D · icône historique", font=heading, fill="#fff5ec")
    draw.text((24, 57), "Comparaison au même affichage, composition et cadrage inchangés",
              font=caption, fill="#cbbabd")
    for left, title, image, resize in (
        (24, "Original IPA · 57 × 57 · agrandi sans lissage", original, Image.Resampling.NEAREST),
        (464, f"Restauration · {method} · 1024 × 1024", hd, LANCZOS),
    ):
        bitmap = image.resize((tile, tile), resize).convert("RGBA")
        sheet.paste(bitmap, (left, 92), bitmap)
        draw.text((left, 506), title, font=caption, fill="#ffc575")
    sheet.save(output / "comparatif-original-hd.png", optimize=True)


def restore_vulkan(original, engine, output, gpu):
    rgb_file = output / "realesrgan-input.png"
    raw_file = output / "icon-realesrgan-228.png"
    original.convert("RGB").save(rgb_file)
    command = [str(engine / "realesrgan-ncnn-vulkan.exe"), "-i", str(rgb_file.resolve()),
               "-o", str(raw_file.resolve()), "-m", str(engine / "models"), "-n", "realesrgan-x4plus",
               "-s", "4", "-j", "1:1:1", "-f", "png"]
    if gpu is not None:
        command += ["-g", str(gpu)]
    with (output / "realesrgan.log").open("w", encoding="utf-8") as stream:
        try:
            subprocess.run(command, cwd=engine, stdout=stream, stderr=subprocess.STDOUT, check=True)
        except (OSError, subprocess.CalledProcessError) as error:
            stream.write(f"\n{error}\n")
            return None
    try:
        with Image.open(raw_file) as raw:
            if raw.size == (228, 228):
                raw.load()
                return restore(raw, original)
    except OSError:
        return None
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("engine_dir", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--gpu", type=int)
    parser.add_argument("--resources-only", action="store_true", help="Skip the comparison sheet and its Windows font inputs")
    args = parser.parse_args()
    raw_bytes, plist, member = read_icon(args.ipa)
    engine = args.engine_dir.resolve()
    for name, expected in ENGINE_PINS.items():
        if sha(engine / name) != expected:
            raise ValueError(f"Unexpected SHA-256 for {name}")
    args.output.mkdir()
    original_file = args.output / "icon-original-57.png"
    final_file = args.output / "icon-restauree-1024.png"
    original_file.write_bytes(raw_bytes)
    with Image.open(original_file) as decoded:
        original = decoded.convert("RGBA")
        icc = decoded.info.get("icc_profile")
    if original.size != (57, 57):
        raise ValueError("Unexpected source dimensions.")
    force_cpu = os.environ.get("NITRO_BUILDER_ICON_CPU") == "1"
    hd = None if force_cpu else restore_vulkan(original, engine, args.output, args.gpu)
    method = "realesrgan-vulkan" if hd is not None else "cpu-lanczos"
    if hd is None:
        reason = "forced CPU" if force_cpu else "Vulkan inference unavailable or failed"
        print(f"Icon restoration: CPU Lanczos ({reason})", flush=True)
        hd = original.resize((1024, 1024), LANCZOS)
    hd.save(final_file, optimize=True, icc_profile=icc)
    android_icons(hd, args.output)
    if not args.resources_only:
        comparison(original, hd, args.output, method)
    lower = hd.resize(original.size, LANCZOS)
    differences = [abs(a - b) for first, second in zip(original.getdata(), lower.getdata())
                   if first[3] == 255 for a, b in zip(first[:3], second[:3])]
    report = {
        "ipa_sha256": IPA_SHA256, "info_plist": plist, "icon_member": member,
        "method": method, "source_dimensions": [57, 57],
        "model_output_dimensions": [228, 228] if method == "realesrgan-vulkan" else None,
        "target_dimensions": [1024, 1024],
        "engine_sha256": ENGINE_PINS["realesrgan-ncnn-vulkan.exe"],
        "model_param_sha256": sha(engine / "models/realesrgan-x4plus.param"),
        "model_bin_sha256": sha(engine / "models/realesrgan-x4plus.bin"),
        "mean_absolute_channel_difference_after_reduction": round(statistics.mean(differences), 4),
        "psnr_after_reduction_db": round(20 * math.log10(255 / math.sqrt(
            statistics.mean(value * value for value in differences))), 2),
    }
    (args.output / "restauration.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    files = sorted(file for file in args.output.rglob("*") if file.is_file())
    sums = "".join(f"{sha(file)}  {file.relative_to(args.output).as_posix()}\n" for file in files)
    (args.output / "SHA256SUMS.txt").write_text(sums, encoding="utf-8")


if __name__ == "__main__":
    main()
