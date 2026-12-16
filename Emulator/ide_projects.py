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

from build import CORE, DATA, SKETCHES, TOOLS, digest, flash_image, inputs, validate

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
        return
    show_source_changes(previous, files)
    ide_cli = DATA.parent / "Programs/Arduino IDE/resources/app/lib/backend/resources/arduino-cli.exe"
    cli = str(ide_cli) if ide_cli.is_file() else shutil.which("arduino-cli")
    if not cli:
        raise ValueError("Arduino CLI hittades inte. Installera Arduino IDE med kortpaketet för Nano ESP32.")
    folder.mkdir(parents=True, exist_ok=True)
    build_dir = folder / "cache"
    config = Path.home() / ".arduinoIDE/arduino-cli.yaml"
    command = [cli]
    if config.is_file():
        command.extend(["--config-file", str(config)])
    command.extend(["compile", "--fqbn", BOARD, "--build-path", str(build_dir), "--verbose", str(sketch)])
    print(f"Bygger {sketch.name} för Arduino Nano ESP32 …", flush=True)
    subprocess.run(command, env=dict(os.environ, ARDUINO_DIRECTORIES_DATA=str(DATA)), check=True)
    blobs = read_ide_artifacts(build_dir, sketch.name)
    if source_files(sketch) != files:
        raise ValueError("Skissen ändrades under bygget. Starta ett nytt bygge.")
    print("Kontrollerar och sparar programfilen …", flush=True)
    save_build(folder, files, blobs)
    print("Bygget är klart och kan köras i emulatorn.", flush=True)


if __name__ == "__main__":
    try:
        compile_project(projects()[sys.argv[1]])
    except (IndexError, KeyError, OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Bygget misslyckades: {error}", file=sys.stderr)
        raise SystemExit(1)
