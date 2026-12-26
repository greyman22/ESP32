"""Discover and build locally edited Nano ESP32 sketches with Arduino IDE's toolchain."""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

from build import BOARD as PROJECT_BOARD, CORE, DATA, SKETCHES, TOOLS, digest, flash_image, inputs, validate
from deploy_ide import image_digest, store_snapshot

BOARD = "arduino:esp32:nano_nora"
BUILD_ROOT = TOOLS / "arbete" / "emulator-builds"
SEGMENTS = ("app.bin", "bootloader.bin", "partitions.bin", "otadata.bin")


def projects():
    return {
        path.name: path
        for path in sorted(SKETCHES.iterdir(), key=lambda p: p.name.casefold())
        if path.name != "SolarEdgeEmulatortest" and re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,62}", path.name)
        and path.is_dir() and path.resolve().parent == SKETCHES.resolve()
        and (path / f"{path.name}.ino").is_file()
    }


def source_files(sketch):
    return {path.relative_to(sketch).as_posix(): digest(path.read_bytes()) for path in inputs(sketch)}


def source_digest(files):
    return digest(json.dumps(list(files.items())).encode())


def previous_source_files(folder):
    try:
        with zipfile.ZipFile(folder / "latest.zip") as package:
            files = json.loads(package.read("manifest.json")).get("files")
        return files if isinstance(files, dict) else None
    except (OSError, ValueError, KeyError, zipfile.BadZipFile):
        return None


def show_source_changes(previous, current):
    if previous is None:
        print("Källfiler: ingen tidigare fillista. Det här bygget blir nästa jämförelsepunkt.", flush=True)
        return
    if previous == current:
        print("Källfiler: oförändrade sedan senaste lyckade bygge.", flush=True)
        return
    for name in sorted(previous.keys() | current.keys(), key=str.casefold):
        if name not in previous:
            print(f"Tillagd: {name}", flush=True)
        elif name not in current:
            print(f"Borttagen: {name}", flush=True)
        elif previous[name] != current[name]:
            print(f"Ändrad: {name}", flush=True)


def read_ide_artifacts(build_dir, name):
    base = f"{name}.ino"
    blobs = {
        "app.bin": (build_dir / f"{base}.bin").read_bytes(),
        "bootloader.bin": (build_dir / f"{base}.bootloader.bin").read_bytes(),
        "partitions.bin": (build_dir / f"{base}.partitions.bin").read_bytes(),
        "otadata.bin": (CORE / "tools/partitions/boot_app0.bin").read_bytes(),
    }
    bootloader = blobs["bootloader.bin"]
    if bootloader[:1] != b"\xe9" or bootloader[12:14] != b"\x09\x00":
        raise ValueError("Bootloadern är inte byggd för ESP32-S3.")
    validate(blobs["partitions.bin"], blobs["app.bin"], require_ota_service=False)
    flash_image(blobs)
    return blobs


def cached_build(sketch, files=None):
    try:
        with (BUILD_ROOT / sketch.name / "latest.zip").open("rb") as file:
            timestamp = os.fstat(file.fileno()).st_mtime_ns
            with zipfile.ZipFile(file) as package:
                manifest = json.loads(package.read("manifest.json"))
                if manifest["source"] != source_digest(source_files(sketch) if files is None else files):
                    return None
                blobs = {name: package.read(name) for name in SEGMENTS}
                if manifest["sha256"] != {name: digest(blob) for name, blob in blobs.items()}:
                    return None
                return timestamp, blobs
    except (OSError, ValueError, KeyError, zipfile.BadZipFile):
        return None


def save_build(folder, files, blobs):
    manifest = {"source": source_digest(files), "files": files,
                "sha256": {name: digest(blob) for name, blob in blobs.items()}}
    with tempfile.NamedTemporaryFile(dir=folder, suffix=".tmp", delete=False) as file:
        pending = Path(file.name)
    try:
        with zipfile.ZipFile(pending, "w", zipfile.ZIP_DEFLATED) as package:
            package.writestr("manifest.json", json.dumps(manifest))
            for name, blob in blobs.items():
                package.writestr(name, blob)
        os.replace(pending, folder / "latest.zip")
    finally:
        pending.unlink(missing_ok=True)


def incremental_compile_args(folder, board, env):
    """Let Arduino CLI own the persistent sketch and core caches.

    Since Arduino CLI 1.0.4, --build-path bypasses the shared build cache.
    --output-dir exports the finished binaries without setting the build path.
    """
    cache_dir = BUILD_ROOT / "core-cache"
    cache_dir.mkdir(parents=True, exist_ok=True)
    env["ARDUINO_BUILD_CACHE_PATH"] = str(cache_dir)
    env["ARDUINO_BUILD_CACHE_COMPILATIONS_BEFORE_PURGE"] = "0"
    env["ARDUINO_SKETCH_ALWAYS_EXPORT_BINARIES"] = "false"
    # Keep exported images separate from Arduino's reusable object files.
    output_dir = folder / ("project-output" if board == PROJECT_BOARD else "ide-output")
    output_dir.mkdir(parents=True, exist_ok=True)
    args = ["compile", "--fqbn", board, "--jobs", "4", "--output-dir", str(output_dir), "--verbose"]
    return args, output_dir


def compile_project(sketch):
    folder = BUILD_ROOT / sketch.name
    files = source_files(sketch)
    previous = previous_source_files(folder)
    existing = cached_build(sketch, files)
    if existing is not None:
        show_source_changes(files, files)
        if previous is None:
            save_build(folder, files, existing[1])
        print("Använder det befintliga bygget.", flush=True)
        return existing[1]
    show_source_changes(previous, files)
    ide_cli = DATA.parent / "Programs/Arduino IDE/resources/app/lib/backend/resources/arduino-cli.exe"
    cli = str(ide_cli) if ide_cli.is_file() else shutil.which("arduino-cli")
    if not cli:
        raise ValueError("Arduino CLI hittades inte. Installera Arduino IDE med kortpaketet för Nano ESP32.")
    folder.mkdir(parents=True, exist_ok=True)
    config = Path.home() / ".arduinoIDE/arduino-cli.yaml"
    command = [cli]
    if config.is_file():
        command.extend(["--config-file", str(config)])
    temp_dir = folder / "temp"
    temp_dir.mkdir(exist_ok=True)
    env = dict(os.environ, ARDUINO_DIRECTORIES_DATA=str(DATA), TEMP=str(temp_dir), TMP=str(temp_dir))
    tool_names = ("esp-x32", "esptool_py", "esp32s3-libs")
    project_tools = CORE.is_dir() and all((TOOLS / name).is_dir() for name in tool_names)
    board = PROJECT_BOARD if project_tools else BOARD
    compile_args, output_dir = incremental_compile_args(folder, board, env)
    print("Arduino CLI cache: " + env["ARDUINO_BUILD_CACHE_PATH"], flush=True)
    if project_tools:
        print(f"Bygger {sketch.name} för Arduino Nano ESP32 med projektets ESP32-verktyg …", flush=True)
        env["ARDUINO_DIRECTORIES_USER"] = str(TOOLS / "board")
        for tool in tool_names:
            compile_args.extend(["--build-property", f"runtime.tools.{tool}.path={TOOLS / tool}"])
    else:
        print(f"Bygger {sketch.name} för Arduino Nano ESP32 med Arduino IDE:s kortpaket …", flush=True)
    # Never package a leftover binary if a later export is incomplete.
    # These are generated exports only; the working object cache and latest.zip stay intact.
    for suffix in (".bin", ".bootloader.bin", ".partitions.bin"):
        (output_dir / (sketch.name + ".ino" + suffix)).unlink(missing_ok=True)
    subprocess.run(command + compile_args + [str(sketch)], env=env, check=True)
    blobs = read_ide_artifacts(output_dir, sketch.name)
    if source_files(sketch) != files:
        raise ValueError("Skissen ändrades under bygget. Starta ett nytt bygge.")
    print("Kontrollerar och sparar programfilen …", flush=True)
    save_build(folder, files, blobs)
    print("Bygget är klart och kan köras i emulatorn.", flush=True)
    return blobs


if __name__ == "__main__":
    try:
        sketch = projects()[sys.argv[1]]
        blobs = compile_project(sketch)
        if sketch.name == "SolarEdgeMonitor":
            program = blobs["app.bin"]
            snapshot = store_snapshot(program)
            print(f"OTA-firmware: {snapshot} {image_digest(program) or '-'}", flush=True)
    except (IndexError, KeyError, OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Bygget misslyckades: {error}", file=sys.stderr)
        raise SystemExit(1)
