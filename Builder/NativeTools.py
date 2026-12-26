"""File fingerprints and local build-tool orchestration."""

import ctypes
from hashlib import file_digest
import os
from pathlib import Path
import subprocess


def sha(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def check(path, expected):
    actual = sha(path)
    if actual != expected:
        raise ValueError(f"{path.name}: expected SHA-256 {expected}, got {actual}")


class PerformanceInformation(ctypes.Structure):
    _fields_ = [("size", ctypes.c_ulong)] + [
        (name, ctypes.c_size_t)
        for name in ("committed", "limit", "peak", "physical", "available", "cache",
                     "kernel", "paged", "nonpaged", "page_size")
    ] + [(name, ctypes.c_ulong) for name in ("handles", "processes", "threads")]


def memory_status():
    stats = PerformanceInformation()
    stats.size = ctypes.sizeof(stats)
    if not ctypes.windll.psapi.GetPerformanceInfo(ctypes.byref(stats), stats.size) or not stats.limit:
        raise OSError("GetPerformanceInfo failed")
    return (stats.committed / stats.limit, stats.available * stats.page_size,
            max(0, stats.limit - stats.committed) * stats.page_size)


def run_tool(command, log, *, workload="heavy", **options):
    """Guard absolute memory reserves, with a smaller budget for lightweight tools."""
    if workload not in ("light", "heavy"):
        raise ValueError("Unknown workload class")
    initial, available, headroom = memory_status()
    mib = 1024 * 1024
    min_available, min_commit = (192 * mib, 256 * mib) if workload == "light" else (1024 * mib, 2048 * mib)
    running_available, running_commit = (96 * mib, 128 * mib) if workload == "light" else (256 * mib, 512 * mib)
    def insufficient(physical, commit, physical_min, commit_min):
        return physical < physical_min or commit < commit_min
    def failure(physical, commit):
        return RuntimeError("Mémoire disponible insuffisante pour cette étape. Fermez des applications puis réessayez. "
                            "Les dépendances et la clé sont conservées. / Insufficient available memory for this step; "
                            "close applications and retry. Dependencies and signing key are preserved. "
                            f"(physical {physical // mib} MiB, commit headroom {commit // mib} MiB)")
    if insufficient(available, headroom, min_available, min_commit):
        raise failure(available, headroom)
    if workload == "heavy" and (available < 2 * 1024 * mib or headroom < 4 * 1024 * mib):
        env = dict(options.get("env") or os.environ)
        env["NITRO_BUILDER_LOW_MEMORY"] = "1"
        options["env"] = env
    peak = initial
    with log.open("w", encoding="utf-8") as stream:
        stream.write(f"Initial system commit: {initial:.2%}; physical available: {available // mib} MiB; "
                     f"commit headroom: {headroom // mib} MiB; workload: {workload}\n")
        stream.flush()
        with subprocess.Popen(list(map(str, command)), stdout=stream, stderr=subprocess.STDOUT,
                              **options) as child:
            try:
                while True:
                    fraction, available, headroom = memory_status()
                    peak = max(peak, fraction)
                    if insufficient(available, headroom, running_available, running_commit):
                        raise failure(available, headroom)
                    try:
                        status = child.wait(timeout=0.25)
                    except subprocess.TimeoutExpired:
                        continue
                    break
            finally:
                if child.poll() is None:
                    taskkill = Path(os.environ["SystemRoot"]) / "System32/taskkill.exe"
                    subprocess.run([taskkill, "/T", "/F", "/PID", str(child.pid)],
                                   stdout=stream, stderr=subprocess.STDOUT, check=False)
                    if child.poll() is None:
                        child.kill()
                    child.wait()
                stream.write(f"\nPeak system commit: {peak:.2%}\n")
    if status:
        raise RuntimeError(f"{Path(command[0]).name} exited with {status}")


def invoke(builder, operation, stage, source, extra=None, *, env=None, checkpoint=None):
    log = stage / (operation + ".log")
    products = (checkpoint if checkpoint is not None else stage) / operation
    command = [builder, "--cli", operation, log, source, products]
    if extra is not None:
        command.append(extra)
    try:
        run_tool(command, stage / (operation + "-process.log"), env=env)
    except RuntimeError as error:
        if log.is_file():
            raise RuntimeError(log.read_text(encoding="utf-8", errors="replace")[-8000:]) from error
        raise
    if checkpoint is not None:
        results = [line.split(" RESULT ", 1)[1] for line in log.read_text(encoding="utf-8").splitlines() if " RESULT " in line]
        if not results:
            raise RuntimeError("Cached operation did not report a result: " + operation)
        result = Path(results[-1]).resolve(strict=True)
        if not result.is_relative_to(products.resolve()) or not result.is_dir():
            raise RuntimeError("Cached operation result is outside its checkpoint directory")
        return result
    result, = (entry for entry in (products / "NitroKart3D-Builder-1.1.7").iterdir() if entry.is_dir())
    return result
