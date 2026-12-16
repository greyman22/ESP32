"""Send the exact SolarEdgeMonitor program selected in the emulator over Wi-Fi."""
import argparse
import os
import re
import runpy
import tempfile

from build import CORE, KEY, TOOLS, digest

SNAPSHOTS = TOOLS / "arbete" / "ota-ide"
BOARD_IP = "192.168.1.198"
PROFILE_PROMPT = b"SolarEdge: emulatorprofil?"


def image_digest(program):
    # ESP32-S3 images built by the IDE append the SHA-256 of the preceding bytes.
    if len(program) > 56 and program[23] == 1:
        candidate = program[-32:].hex()
        if digest(program[:-32]) == candidate:
            return candidate
    return None


def store_snapshot(program):
    build_id = digest(program)
    SNAPSHOTS.mkdir(parents=True, exist_ok=True)
    path = SNAPSHOTS / f"{build_id}.bin"
    if path.is_file() and digest(path.read_bytes()) == build_id:
        return build_id
    with tempfile.NamedTemporaryFile(dir=SNAPSHOTS, suffix=".tmp", delete=False) as pending:
        pending.write(program)
        temporary = SNAPSHOTS / os.path.basename(pending.name)
    try:
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)
    return build_id


def find_snapshot(build_id):
    if re.fullmatch(r"[0-9a-f]{12,64}", build_id) is None:
        raise ValueError("Ange bygg-ID:t som visas i emulatorn.")
    matches = list(SNAPSHOTS.glob(f"{build_id}*.bin"))
    if len(matches) != 1:
        raise ValueError("Bygg-ID:t matchar inte ett entydigt sparat emulatorbygge.")
    program = matches[0].read_bytes()
    if (digest(program) != matches[0].stem or program[:1] != b"\xe9"
            or program[12:14] != b"\x09\x00" or PROFILE_PROMPT not in program):
        raise ValueError("Den sparade filen för det här bygg-ID:t är ogiltig.")
    return matches[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_id", help="Bygg-ID:t från emulatorn")
    args = parser.parse_args()
    try:
        image = find_snapshot(args.build_id)
        password = KEY.read_text(encoding="ascii").strip()
        if not password:
            raise ValueError("Projektets OTA-lösenord saknas.")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")

    print(f"Laddar upp bygg-ID {image.stem[:12]} till {BOARD_IP} via Wi-Fi.", flush=True)
    send = runpy.run_path(str(CORE / "tools/espota.py"))["main"]
    return send(["--ip", BOARD_IP, "--file", str(image), "--auth", password, "--progress"])


if __name__ == "__main__":
    raise SystemExit(main())
