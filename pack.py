from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

root = Path(__file__).resolve().parent
mod = root / "module"
module_files = ("module.prop", "service.sh", "action.sh", "customize.sh", "uninstall.sh",
                "LICENSES/musl.txt", "LICENSES/compiler-rt.txt")
sources = ("src/main.c", "src/meter.h", "src/meter.c", "src/sensors.c", "src/storage.c",
           "README.md", "build.sh", "pack.py")


def put(z, file, name):
    info = ZipInfo(name)
    info.create_system = 3
    mode = 0o755 if name.endswith((".sh", "/battmeter")) else 0o644
    info.external_attr = (0o100000 | mode) << 16
    z.writestr(info, file.read_bytes(), compress_type=ZIP_DEFLATED, compresslevel=9)

version = next(line.split("=", 1)[1].strip() for line in (mod / "module.prop").read_text().splitlines() if line.startswith("version="))

for kind in ("arm64", "source"):
    dest = root.parent / f"Battery-Meter-{version}-{kind}.zip"
    with ZipFile(dest, "w") as z:
        if kind == "arm64":
            for path in (*module_files, "bin/battmeter"):
                put(z, mod / path, path)
            put(z, root / "README.md", "README.md")
        else:
            for path in sources:
                put(z, root / path, "battery-meter/" + path)
            for path in module_files:
                put(z, mod / path, "battery-meter/module/" + path)
    print(dest)
