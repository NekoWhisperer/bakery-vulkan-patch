"""Builds the .unitypackage in the same tar and gzip layout as Bakery's own package.

usage: make_package.py <existing BakeryVulkan .unitypackage> <output .unitypackage>
Asset IDs and .meta files come from the existing package; file contents come from this repository.
Files that the existing package does not have get an ID made from their path, so it is the same in every build.
"""
import hashlib
import os
import struct
import sys
import tarfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MTIME = 1767000000
FILES = {
    "Assets/Editor/x64/Bakery/optix.6.0.0.dll": "Assets/Editor/x64/Bakery/optix.6.0.0.dll",
    "Assets/Editor/x64/Bakery/optix.1.dll": "Assets/Editor/x64/Bakery/optix.1.dll",
    "Assets/Editor/x64/Bakery/OIDN2.dll": "Assets/Editor/x64/Bakery/OIDN2.dll",
    "Assets/Editor/x64/Bakery/cudart64_91.dll": "Assets/Editor/x64/Bakery/cudart64_91.dll",
    "Assets/BakeryVulkan/README.md": "README.md",
    "Assets/BakeryVulkan/LICENSE-glslang.txt": "licenses/glslang.txt",
    "Assets/BakeryVulkan/LICENSE-Vulkan-Headers.txt": "licenses/Vulkan-Headers-Apache-2.0.txt",
    "Assets/BakeryVulkan/LICENSE-SPIRV-Headers.txt": "licenses/SPIRV-Headers.txt",
    "Assets/BakeryVulkan/LICENSE-GCC-runtime.txt": "licenses/gcc-runtime.txt",
    "Assets/BakeryVulkan/LICENSE-MinGW-w64.txt": "licenses/mingw-w64-runtime.txt",
    "Assets/BakeryVulkan/LICENSE-OpenImageDenoise.txt": "licenses/OpenImageDenoise-Apache-2.0.txt",
    "Assets/BakeryVulkan/LICENSE-OpenImageDenoise-third-party.txt": "licenses/OpenImageDenoise-third-party.txt",
    "Assets/BakeryVulkan/LICENSE-oneTBB-third-party.txt": "licenses/oneTBB-third-party.txt",
}
# made by tools/get_oidn.sh
for version in ("2.4.1", "2.5.1"):
    for part in ("OpenImageDenoise", "OpenImageDenoise_core", "OpenImageDenoise_device_cpu", "OpenImageDenoise_device_hip",
                 "OpenImageDenoise_device_cuda", "tbb12"):
        FILES["Assets/Editor/x64/Bakery/oidn-%s/%s.dll" % (version, part)] = "third_party/oidn-%s/%s.dll" % (version, part)
# files of Bakery that this package replaces keep Bakery's IDs
BAKERY_IDS = {
    "Assets/Editor/x64/Bakery/optix.1.dll": "c02dbbbfa50b4d24bb80c38630c51d64",
    "Assets/Editor/x64/Bakery/OIDN2.dll": "c633e674fadeb1b49ae5667d4c15eaea",
    "Assets/Editor/x64/Bakery/cudart64_91.dll": "76bf0bd45bbd4f34598f7ce6ac52f5e9",
}
# Off for the editor and for every build: only Bakery's denoiser loads these, and both versions use the same file names.
PLUGIN_OFF_META = """fileFormatVersion: 2
guid: %s
PluginImporter:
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
  userData: 
  assetBundleName: 
  assetBundleVariant: 
"""
TEXT_META = """fileFormatVersion: 2
guid: %s
TextScriptImporter:
  externalObjects: {}
  userData: 
  assetBundleName: 
  assetBundleVariant: 
"""


def header(name, size, kind, mode):
    b = bytearray(512)
    b[0:len(name)] = name.encode()
    b[100:108] = b"%06o\0\0" % mode
    b[108:116] = b[116:124] = b"001750\0\0"
    b[124:136] = b"%11o\0" % size
    b[136:148] = b"%011o\0" % MTIME
    b[148:156] = b" " * 8
    b[156:157] = kind
    b[257:265] = b"ustar\x0000"
    b[265:270] = b[297:302] = b"unity"
    b[329:345] = b"000000\0\0" * 2
    b[148:156] = b"%6o\0 " % sum(b)
    return bytes(b)


def main():
    source = tarfile.open(sys.argv[1])
    members = [(m.name.rstrip("/"), None if m.isdir() else source.extractfile(m).read()) for m in source]
    paths = {n.split("/")[0]: d.split(b"\n")[0].decode() for n, d in members if n.endswith("/pathname")}
    for path in FILES:
        if path not in paths.values():
            guid = BAKERY_IDS.get(path) or hashlib.md5(path.encode()).hexdigest()
            meta = (TEXT_META % guid).encode()
            if "/oidn-" in path:
                meta = (PLUGIN_OFF_META % guid).encode()
            elif path.endswith(".dll"):
                # the same import settings as for the DLL that is in the package already
                model = [n for n, p in paths.items() if p.endswith(".dll")][0]
                meta = dict(members)[model + "/asset.meta"].replace(model.encode(), guid.encode())
            paths[guid] = path
            members += [(guid, None), (guid + "/asset", b""), (guid + "/asset.meta", meta),
                        (guid + "/pathname", path.encode() + b"\n00")]
    out = b""
    for name, data in members:
        if data is None:
            out += header(name, 0, b"5", 0o755)
            continue
        own = FILES.get(paths[name.split("/")[0]])
        if name.endswith("/asset") and own:
            with open(os.path.join(ROOT, own), "rb") as f:
                data = f.read()
        out += header(name, len(data), b"0", 0o644) + data + b"\0" * (-len(data) % 512)
    out += b"\0" * 1024
    out += b"\0" * (-len(out) % 10240)
    z = zlib.compressobj(9, zlib.DEFLATED, -15)
    with open(sys.argv[2], "wb") as f:
        f.write(b"\x1f\x8b\x08\0" + struct.pack("<I", MTIME) + b"\x02\x03" + z.compress(out) + z.flush())
        f.write(struct.pack("<II", zlib.crc32(out), len(out)))


main()
