"""Builds the .unitypackage, and a zip with the same files for installing by hand.

usage: make_package.py <output .unitypackage> <output .zip>
       make_package.py --record        before a release, after build_release.py --version <x.y.z>: adds this version's
                                       files to tools/shipped.txt
Needs the DLLs in Assets/BakeryVulkan/Files and third_party (see build_release.py). Needs no file of Bakery.
Every asset ID (GUID) is fixed: either listed here, or made from the path. tools/shipped.txt has every file of every
release. Files in it that this version no longer has go into old_files.txt, and the editor script deletes them after an update.
"""
import hashlib
import os
import re
import struct
import sys
import time
import zipfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OWN = "Assets/BakeryVulkan/"
BAKERY = "Assets/Editor/x64/Bakery/"
FILES = {
    OWN + "README.md": "README.md",
    OWN + "CHANGELOG.md": "CHANGELOG.md",
    OWN + "LICENSE.txt": "LICENSE",
    OWN + "NOTICE.txt": "NOTICE",
    OWN + "LICENSE-glslang.txt": "licenses/glslang.txt",
    OWN + "LICENSE-Vulkan-Headers.txt": "licenses/Vulkan-Headers-Apache-2.0.txt",
    OWN + "LICENSE-SPIRV-Headers.txt": "licenses/SPIRV-Headers.txt",
    OWN + "LICENSE-GCC-runtime.txt": "licenses/gcc-runtime.txt",
    OWN + "LICENSE-MinGW-w64.txt": "licenses/mingw-w64-runtime.txt",
    OWN + "LICENSE-OpenImageDenoise.txt": "licenses/OpenImageDenoise-Apache-2.0.txt",
    OWN + "LICENSE-OpenImageDenoise-third-party.txt": "licenses/OpenImageDenoise-third-party.txt",
    OWN + "LICENSE-oneTBB-third-party.txt": "licenses/oneTBB-third-party.txt",
}
# made by build_release.py
for version in ("2.4.1", "2.5.1"):
    for part in ("OpenImageDenoise", "OpenImageDenoise_core", "OpenImageDenoise_device_cpu", "OpenImageDenoise_device_hip",
                 "OpenImageDenoise_device_cuda", "tbb12"):
        FILES[OWN + "Files/oidn-%s/%s.dll" % (version, part)] = "third_party/oidn-%s/%s.dll" % (version, part)
# Unity puts these into Bakery's folder itself, after it has saved the original files
UNITY_ONLY = {OWN + p: OWN + p for p in ("Editor/BakeryVulkanFiles.cs", "Editor/BakeryVulkanWindow.cs", "Editor/BakeryVulkan.Editor.asmdef",
                                      "Files/optix.bytes", "Files/oidn2.bytes")}
SHIPPED = "tools/shipped.txt"
OLD_FILES = OWN + "Files/old_files.txt"
CHECK_LIST = OWN + "Files/files.txt"
# The zip for installing by hand has these folders in Bakery's folder. Up to version 0.11.0 the package had them there too.
MOVED = (OWN + "Files/oidn-", BAKERY + "oidn-")
# for installing by hand, under Bakery's names
ZIP_ONLY = {
    BAKERY + "optix.6.0.0.dll": OWN + "Files/optix.bytes",
    BAKERY + "optix.1.dll": OWN + "Files/optix.bytes",
    BAKERY + "OIDN2.dll": OWN + "Files/oidn2.bytes",
    BAKERY + "cudart64_91.dll": OWN + "Files/oidn2.bytes",
    BAKERY + "nvcuda.dll": OWN + "Files/oidn2.bytes",
}
# The first packages gave these files other IDs than the ones made from the path.
IDS = {
    OWN[:-1]: "cd452d8a894d58b083f1b52e2b5e69c4",
    OWN + "LICENSE-Vulkan-Headers.txt": "c2d07270c3bc5f5e95074c0e5c9eac9b",
    OWN + "LICENSE-glslang.txt": "289ee957d78f57ad8aea2ad13d8469fd",
    OWN + "README.md": "945b320b1252521fa9756d35777d04f6",
}

END = "  userData: \n  assetBundleName: \n  assetBundleVariant: \n"
ASMDEF_META = "AssemblyDefinitionImporter:\n  externalObjects: {}\n" + END
TEXT_META = "TextScriptImporter:\n  externalObjects: {}\n" + END
FOLDER_META = "folderAsset: yes\nDefaultImporter:\n  externalObjects: {}\n" + END
SCRIPT_META = """MonoImporter:
  externalObjects: {}
  serializedVersion: 2
  defaultReferences: []
  executionOrder: 0
  icon: {instanceID: 0}
""" + END
# Off for the editor and for every build: only Bakery's denoiser loads these, and both versions use the same file names.
PLUGIN_OFF_META = """PluginImporter:
  serializedVersion: 2
  iconMap: {}
  executionOrder: {}
  isPreloaded: 0
  isOverridable: 0
  platformData:
    data:
      first:
        Any: 
      second:
        enabled: 0
        settings: {}
    data:
      first:
        Editor: Editor
      second:
        enabled: 0
        settings:
          DefaultValueInitialized: true
""" + END


def header(name, size, kind, mode):
    b = bytearray(512)
    b[0:len(name)] = name.encode()
    b[100:108] = b"%06o\0\0" % mode
    b[108:116] = b[116:124] = b"001750\0\0"
    b[124:136] = b"%11o\0" % size
    b[136:148] = b"%011o\0" % date()
    b[148:156] = b" " * 8
    b[156:157] = kind
    b[257:265] = b"ustar\x0000"
    b[265:270] = b[297:302] = b"unity"
    b[329:345] = b"000000\0\0" * 2
    b[148:156] = b"%6o\0 " % sum(b)
    return bytes(b)


def read(path):
    with open(os.path.join(ROOT, path), "rb") as f:
        return f.read()


def version():
    return re.search(r'BAKERYVK_VERSION "(.*)"', read("source/version.h").decode()).group(1)


def date():
    return int(re.search(r"BAKERYVK_DATE (\d+)", read("source/version.h").decode()).group(1))


def content(path):
    """What goes into the package. The scripts get the version that build_release.py gave to the DLLs."""
    data = read(path)
    if path.endswith("/BakeryVulkanFiles.cs"):
        if data.count(b'"@VERSION@"') != 1:
            sys.exit(path + " has no place for the version")
        data = data.replace(b"@VERSION@", version().encode())
    return data


def guid_of(asset):
    asset = asset.replace(*MOVED)
    return IDS.get(asset) or hashlib.md5(asset.encode()).hexdigest()


def shipped():
    """Every released file as (checksum, GUID, path)."""
    return [tuple(line.split(" ", 2)) for line in read(SHIPPED).decode().splitlines()]


def current():
    return [(hashlib.sha256(content(own)).hexdigest(), guid_of(asset), asset) for asset, own in sorted({**FILES, **UNITY_ONLY}.items())]


def old_files():
    """The text of old_files.txt. Stops if a file is not recorded, or would get another GUID than in an earlier release."""
    known, now = shipped(), current()
    paths = {asset for _, _, asset in known}
    for entry in now:
        if entry[2] not in paths:
            sys.exit("%s is not in %s. Run make_package.py --record." % (entry[2], SHIPPED))
        if entry not in known and "-" not in version():
            print("warning: this version of %s is not in %s, so a later update could not delete it" % (entry[2], SHIPPED), file=sys.stderr)
    guids = {asset: guid for _, guid, asset in now}
    guids.update({asset.replace(*MOVED): guid for asset, guid in guids.items()})
    for _, guid, asset in known:
        if guids.get(asset, guid) != guid:
            sys.exit("the GUID of %s has changed" % asset)
    text = "Files that only older versions had. The editor script deletes them if their SHA-256 matches.\n"
    gone = {(sha, path) for sha, _, asset in known if asset not in guids for path in (asset, asset.replace(*MOVED))}
    return (text + "".join("%s %s\n" % entry for entry in sorted(gone, key=lambda e: (e[1], e[0])))).encode()


def check_list():
    """The text of files.txt: what the editor script needs to find missing and damaged files"""
    text = "BakeryVulkan needs these files. Each line has the SHA-256, the size and the path in this folder.\n"
    for asset, own in sorted({**FILES, **UNITY_ONLY}.items()):
        if asset.startswith(OWN + "Files/"):
            data = content(own)
            text += "%s %d %s\n" % (hashlib.sha256(data).hexdigest(), len(data), asset[len(OWN + "Files/"):])
    return text.encode()


def record():
    lines = {" ".join(e) for e in shipped()} | {" ".join(e) for e in current()}
    with open(os.path.join(ROOT, SHIPPED), "w", newline="\n") as f:
        f.write("".join(line + "\n" for line in sorted(lines, key=lambda line: line.split(" ", 2)[::-1])))


def unity_package(path):
    made = {OLD_FILES: old_files(), CHECK_LIST: check_list()}
    z = zlib.compressobj(9, zlib.DEFLATED, -15)
    crc = size = 0
    with open(path, "wb") as f:
        f.write(b"\x1f\x8b\x08\0" + struct.pack("<I", date()) + b"\x02\x03")

        def put(data):
            nonlocal crc, size
            crc = zlib.crc32(data, crc)
            size += len(data)
            f.write(z.compress(data))

        def member(name, data):
            put(header(name, len(data), b"0", 0o644) + data + b"\0" * (-len(data) % 512))

        for asset, own in [(OWN[:-1], None)] + sorted({**FILES, **UNITY_ONLY, OLD_FILES: OLD_FILES, CHECK_LIST: CHECK_LIST}.items()):
            guid = guid_of(asset)
            meta = FOLDER_META if own is None else SCRIPT_META if asset.endswith(".cs") else PLUGIN_OFF_META if asset.endswith(".dll") else ASMDEF_META if asset.endswith(".asmdef") else TEXT_META
            put(header(guid, 0, b"5", 0o755))
            if own:
                member(guid + "/asset", made.get(asset) or content(own))
            member(guid + "/asset.meta", ("fileFormatVersion: 2\nguid: %s\n%s" % (guid, meta)).encode())
            member(guid + "/pathname", asset.encode() + b"\n00")
        put(b"\0" * 1024)
        put(b"\0" * (-size % 10240))
        f.write(z.flush() + struct.pack("<II", crc, size & 0xffffffff))


def plain_zip(path):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name, own in sorted({**{k.replace(*MOVED).replace(OWN, ""): v for k, v in FILES.items()}, **ZIP_ONLY}.items()):
            info = zipfile.ZipInfo(name, time.gmtime(date())[:6])
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            z.writestr(info, content(own))


if __name__ == "__main__":
    if sys.argv[1:] == ["--record"]:
        record()
        sys.exit()
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    unity_package(sys.argv[1])
    plain_zip(sys.argv[2])
