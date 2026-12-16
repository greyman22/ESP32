"""Bygg och verifiera ett paket per Nano ESP32-skiss."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import struct
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
SKETCHES = ROOT / "Skisser"
OTA = ROOT / "Emulator/ota.cpp"
DATA = Path.home() / "AppData/Local/Arduino15"
BOARD = "esp32:esp32:nano_nora"
TOOLS = ROOT / "Verktyg"
CORE = TOOLS / "board/hardware/esp32/esp32"
KEY = ROOT / "Verktyg/ota-losenord.txt"
MARK = b"ESP32-PROJEKT OTA/1"
def digest(data):
    return hashlib.sha256(data).hexdigest()

def inputs(path):
    files = sorted(p for p in path.rglob("*") if p.is_file() and p.suffix.lower() not in (".zip",".tmp"))
    if list(path.glob("*.ino")) != [path / (path.name+".ino")]:
        raise ValueError("Skissmappen ska innehålla en .ino med mappens namn.")
    return files

def fingerprint(path):
    return digest(json.dumps([(p.relative_to(path).as_posix(), digest(p.read_bytes())) for p in inputs(path)]
               + [("ota.cpp", digest(OTA.read_bytes()))]).encode())

def validate(parts, app, *, require_ota_service=True):
    entries = [struct.unpack_from("<HBBII",parts,i) for i in range(0,len(parts)-31,32)
               if parts[i:i+2]==b"\xaa\x50"]
    slots = {sub:(offset,size) for _,typ,sub,offset,size in entries if typ==0}
    if not any(t==1 and s==0 and off==0xe000 and size>=8192 for _,t,s,off,size in entries):
        raise ValueError("OTA-datapartition saknas.")
    if not all(s in slots and slots[s][1]>=len(app) for s in (16,17)) or slots[16][0]!=0x10000:
        raise ValueError("OTA-partitionerna passar inte programmet.")
    if app[:1]!=b"\xe9" or app[12:14]!=b"\x09\x00":
        raise ValueError("Programfilen är inte byggd för ESP32-S3.")
    if require_ota_service and MARK not in app:
        raise ValueError("Programfilen saknar projektets OTA-tjänst.")

def verified(path):
    with zipfile.ZipFile(path/(path.name+".zip")) as z:
        manifest=json.loads(z.read("manifest.json"))
        if manifest["board"]!=BOARD or manifest["source"]!=fingerprint(path):
            raise ValueError("Koden har ändrats. Bygg skissen igen.")
        blobs={n:z.read(n) for n in ("app.bin","bootloader.bin","partitions.bin","otadata.bin")}
        if {n:digest(b) for n,b in blobs.items()} != manifest["sha256"]:
            raise ValueError("Paketets kontrollsummor stämmer inte.")
        validate(blobs["partitions.bin"],blobs["app.bin"])
        return blobs

def build(path, *, verbose=False, log_file=None):
    before=fingerprint(path)
    cli=shutil.which("arduino-cli") or str(Path.home()/"AppData/Local/Programs/Arduino IDE/resources/app/lib/backend/resources/arduino-cli.exe")
    KEY.parent.mkdir(exist_ok=True)
    if not KEY.exists():
        try:
            with KEY.open("x") as f: f.write(secrets.token_urlsafe(24))
        except FileExistsError: pass
    password=KEY.read_text().strip()
    if not password: raise ValueError("Tom OTA-nyckel")
    env=dict(os.environ,ARDUINO_DIRECTORIES_DATA=str(DATA),ARDUINO_DIRECTORIES_USER=str(TOOLS/"board"))
    work=TOOLS/"arbete"
    work.mkdir(exist_ok=True)
    env.update(TEMP=str(work),TMP=str(work),ARDUINO_BUILD_CACHE_PATH=str(work/"cache"))
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        tmp=Path(tmp)
        stage=tmp/path.name
        stage.mkdir()
        for p in inputs(path):
            dest=stage/p.relative_to(path)
            dest.parent.mkdir(parents=True,exist_ok=True)
            shutil.copyfile(p,dest)
        shutil.copyfile(OTA,stage/"project_ota.cpp")
        (stage/"ota_config.h").write_text('#define OTA_PASSWORD_HASH "'+digest(password.encode())+'"\n#define PROJECT_NAME '+json.dumps(path.name)+'\n')
        out=tmp/"build"
        args=[cli,"compile","--fqbn",BOARD,"--jobs","4","--build-path",str(out),"--build-property","compiler.c.elf.extra_flags=-Wl,--wrap=_Z5setupv"]
        if verbose:
            args.append("--verbose")
        if log_file:
            args.extend(["--log-file", str(log_file.resolve()), "--log-level", "debug"])
        compiler=TOOLS/"esp-x32/bin"
        for key,directory in [("runtime.tools.esp-x32.path",compiler.parent),("runtime.tools.esptool_py.path",TOOLS/"esptool_py"),("runtime.tools.esp32s3-libs.path",TOOLS/"esp32s3-libs")]:
            args.extend(["--build-property",key+"="+str(directory)])
        subprocess.run(args+[str(stage)],env=env,check=True)
        base=path.name+".ino"
        blobs={"app.bin":(out/(base+".bin")).read_bytes(),"bootloader.bin":(out/(base+".bootloader.bin")).read_bytes(),
               "partitions.bin":(out/(base+".partitions.bin")).read_bytes(),"otadata.bin":(CORE/"tools/partitions/boot_app0.bin").read_bytes()}
        validate(blobs["partitions.bin"],blobs["app.bin"])
        nm=compiler/"xtensa-esp-elf-nm.exe"
        symbols=subprocess.check_output([nm,"-C",str(out/(base+".elf"))],text=True,errors="replace")
        for sym in ("__wrap__Z5setupv","ArduinoOTAClass::begin()","ArduinoOTAClass::handle()","otaService(void*)"):
            if not re.search(r" [Tt] "+re.escape(sym)+r"(?:$| \[)",symbols,re.M): raise ValueError("OTA-symbol saknas: "+sym)
        manifest=dict(board=BOARD,source=before,sha256={n:digest(b) for n,b in blobs.items()})
        with tempfile.NamedTemporaryFile(dir=path,suffix=".tmp",delete=False) as f: pending=Path(f.name)
        try:
            with zipfile.ZipFile(pending,"w",zipfile.ZIP_DEFLATED) as z:
                for n,b in blobs.items(): z.writestr(n,b)
                z.writestr("manifest.json",json.dumps(manifest,indent=2))
            if before!=fingerprint(path): raise ValueError("Skissen ändrades under bygget.")
            os.replace(pending,path/(path.name+".zip"))
        finally: pending.unlink(missing_ok=True)

def flash_image(blobs):
    segments=[(0,"bootloader.bin"),(0x8000,"partitions.bin"),(0xe000,"otadata.bin"),(0x10000,"app.bin")]
    data=bytearray()
    for offset,name in segments:
        if len(data)>offset: raise ValueError("Överlappande flash-segment")
        data.extend(b"\xff"*(offset-len(data)))
        data.extend(blobs[name])
    return bytes(data)

if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("skiss",choices=sorted(p.name for p in SKETCHES.iterdir() if p.is_dir()))
    parser.add_argument("--verbose", "-v", action="store_true")
    parser.add_argument("--log-file", type=Path)
    args=parser.parse_args()
    build(SKETCHES/args.skiss, verbose=args.verbose, log_file=args.log_file)
    print("Paket verifierat:",args.skiss)
