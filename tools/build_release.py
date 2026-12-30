"""Builds the DLLs from source and makes the release files in out/.

usage: build_release.py [--version <name>]
       build_release.py --version-only        only writes source/version.h
The file VERSION has the version that is being worked on, such as 1.1.0. Only a commit with the tag v1.1.0 or v1.1.0-beta.1
is built under that name. Every other build is a test build: 1.1.0-dev.<number of commits>+<commit>. If 1.1.0
is released already, that is 1.1.1-dev. --version sets the name by hand.
Runs on Ubuntu 24.04 (packages: see README.md) and on Windows 10/11, and downloads what it needs into third_party/.
On Windows it needs only Git and Python. The compiler is downloaded too: the same version as in Ubuntu 24.04.
"""
import glob
import hashlib
import os
import re
import shutil
import subprocess
import sys
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WINDOWS = os.name == "nt"
OIDN_FILES = {"OpenImageDenoise.dll", "OpenImageDenoise_core.dll", "OpenImageDenoise_device_cpu.dll", "OpenImageDenoise_device_hip.dll",
              "OpenImageDenoise_device_cuda.dll", "tbb12.dll"}
FLAGS = ["-std=c++17", "-O2", "-fstack-protector-strong"]


def run(*command, **options):
    subprocess.run(command, check=True, **options)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def ask_git(*arguments):
    try:
        return subprocess.run(["git", *arguments], check=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ""


def next_patch(base):
    major, minor, patch = base.split(".")
    return "%s.%s.%d" % (major, minor, int(patch) + 1)


def version_name(base):
    if "--version" in sys.argv[1:-1]:
        return sys.argv[sys.argv.index("--version") + 1]
    if os.environ.get("GITHUB_REF_TYPE") == "tag":
        return os.environ["GITHUB_REF_NAME"][1:]
    # A folder without its own .git can still be inside another repository.
    commit = ask_git("rev-parse", "HEAD") if os.path.exists(".git") else ""
    changed = ask_git("status", "--porcelain")
    tags = [tag[1:] for tag in ask_git("tag", "--points-at", "HEAD").split() if tag[1:].split("-")[0] == base] if commit else []
    if tags and not changed:
        return base if base in tags else sorted(tags)[-1]
    if not commit:
        return base + "-dev"
    # A test build counts as older than the release with the same numbers. So after the release, it gets the next ones.
    released = ask_git("tag", "--merged", "HEAD").split()
    while "v" + base in released:
        base = next_patch(base)
    # The number shows which test build is newer. A shallow clone has only the last commits, so it cannot count them.
    count = "" if ask_git("rev-parse", "--is-shallow-repository") == "true" else ask_git("rev-list", "--count", "HEAD")
    return base + "-dev" + (count and "." + count) + "+" + commit[:7] + (".changed" if changed else "")


def write_version():
    """Writes source/version.h, which gives the version to the DLLs and to make_package.py."""
    base = read("VERSION").strip()
    if not re.fullmatch(r"\d+\.\d+\.\d+", base):
        sys.exit("The file VERSION must have three numbers such as 1.2.3, not \"%s\"" % base)
    version = version_name(base)
    if "-dev" in version:
        base = version.split("-")[0]        # can be after the one in VERSION
    if not re.fullmatch(re.escape(base) + r"(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?(\+[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?", version):
        sys.exit("This build would be version \"%s\", but the file VERSION says %s" % (version, base))
    # The date of all files in the packages. Unity takes a script for unchanged if a new version has the date of the old one.
    # It is the date of the commit, so that two builds of the same commit give identical files.
    clean = os.path.exists(".git") and not ask_git("status", "--porcelain")
    date = int(clean and ask_git("log", "-1", "--format=%ct") or time.time())
    # Windows has a second field, only for numbers.
    numbers = base.replace(".", ",") + ",0"
    with open("source/version.h", "w", newline="\n") as f:
        f.write("// made by tools/build_release.py\n#define BAKERYVK_VERSION \"%s\"\n#define BAKERYVK_NUMBERS %s\n#define BAKERYVK_DATE %d\n" % (version, numbers, date))
    return version


def clone(name, url, tag, commit):
    """Exactly this commit, whatever happens to the tag"""
    folder = "third_party/" + name
    if not os.path.isdir(folder):
        run("git", "-c", "advice.detachedHead=false", "clone", "-q", "-c", "core.autocrlf=false", "--depth", "1", "--branch", tag, url, folder)
    if subprocess.run(["git", "-C", folder, "rev-parse", "HEAD"], check=True, stdout=subprocess.PIPE, text=True).stdout.strip() != commit:
        sys.exit("%s: not the expected commit. Delete the folder %s and try again." % (name, folder))


def checksum(path):
    sha = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            sha.update(block)
    return sha.hexdigest()


def download(path, url, sha):
    if not os.path.isfile(path):
        print("Downloading", url, flush=True)
        run("curl", "-fL", "--retry", "3", "-o", path + ".part", url)
        os.replace(path + ".part", path)
    if checksum(path) != sha:
        sys.exit("%s: not the expected file. Delete it and try again." % path)


def get_oidn(version, sha):
    """The official build of Open Image Denoise. Not in the repository, because both are 150 MB."""
    path = "third_party/oidn-%s.zip" % version
    download(path, "https://github.com/RenderKit/oidn/releases/download/v%s/oidn-%s.x64.windows.zip" % (version, version), sha)
    folder = "third_party/oidn-" + version
    os.makedirs(folder, exist_ok=True)
    with zipfile.ZipFile(path) as z:
        for name in z.namelist():
            directory, _, file = name.rpartition("/")
            if directory.endswith("/bin") and file in OIDN_FILES:
                with z.open(name) as source, open(folder + "/" + file, "wb") as target:
                    shutil.copyfileobj(source, target)


def get_compiler():
    """GCC 13.2 and MinGW-w64 11.0.1 like in Ubuntu 24.04, with CMake and Ninja. An unofficial build from https://winlibs.com"""
    path = "third_party/winlibs.zip"
    download(path, "https://github.com/brechtsanders/winlibs_mingw/releases/download/13.2.0posix-17.0.6-11.0.1-msvcrt-r5/"
             "winlibs-x86_64-posix-seh-gcc-13.2.0-mingw-w64msvcrt-11.0.1-r5.zip", "675f79b6fba8d3c8165bd9b5fb8e96ab73370dd8611f13e520cb185357d3dafc")
    folder = "third_party/winlibs"
    if not os.path.isdir(folder):
        print("Unpacking the compiler", flush=True)
        shutil.rmtree(folder + ".part", ignore_errors=True)
        with zipfile.ZipFile(path) as z:
            z.extractall(folder + ".part")
        os.replace(folder + ".part", folder)
    os.environ["PATH"] = os.path.abspath(folder + "/mingw64/bin") + os.pathsep + os.environ["PATH"]


def build_glslang(prefix, suffix):
    options = ["-DCMAKE_C_COMPILER=%sgcc%s" % (prefix, suffix), "-DCMAKE_CXX_COMPILER=%sg++%s" % (prefix, suffix), "-DCMAKE_RC_COMPILER=%swindres" % prefix]
    if not WINDOWS:
        options.append("-DCMAKE_SYSTEM_NAME=Windows")
    print("Building glslang", flush=True)
    run("cmake", "-S", "third_party/glslang", "-B", "third_party/glslang-build", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", *options,
        "-DBUILD_SHARED_LIBS=OFF", "-DENABLE_OPT=OFF", "-DENABLE_HLSL=OFF", "-DENABLE_GLSLANG_BINARIES=OFF", "-DGLSLANG_TESTS=OFF", stdout=subprocess.DEVNULL)
    run("cmake", "--build", "third_party/glslang-build", stdout=subprocess.DEVNULL)


def build_dlls(prefix, suffix):
    print("Building the DLLs", flush=True)
    cxx, windres = prefix + "g++" + suffix, prefix + "windres"
    glslang, build = "../third_party/glslang", "../third_party/glslang-build"
    link = ["-shared", "-static", "-s", "-Wl,--no-insert-timestamp"]
    run(windres, "version.rc", "version.o", cwd="source")
    run(windres, "version_oidn2.rc", "version_oidn2.o", cwd="source")
    for name in ("ptx", "gpu", "optix6"):
        run(cxx, *FLAGS, "-c", name + ".cpp", "-o", name + ".o", "-I" + glslang, "-I" + build + "/include", "-I../third_party/Vulkan-Headers/include", cwd="source")
    libraries = ["glslang/libglslang-default-resource-limits.a", "SPIRV/libSPIRV.a", "glslang/libglslang.a", "glslang/libMachineIndependent.a",
                 "glslang/libGenericCodeGen.a", "glslang/OSDependent/Windows/libOSDependent.a"]
    run(cxx, *link, "-o", "optix.6.0.0.dll", "ptx.o", "gpu.o", "optix6.o", "version.o", *[build + "/" + name for name in libraries], cwd="source")
    run(cxx, *FLAGS, *link, "-o", "OIDN2.dll", "oidn2.cpp", "version_oidn2.o", cwd="source")
    os.makedirs("Assets/BakeryVulkan/Files", exist_ok=True)
    shutil.copyfile("source/optix.6.0.0.dll", "Assets/BakeryVulkan/Files/optix.bytes")
    shutil.copyfile("source/OIDN2.dll", "Assets/BakeryVulkan/Files/oidn2.bytes")


def main():
    os.chdir(ROOT)
    version = write_version()
    print("Version", version, flush=True)
    if sys.argv[1:] == ["--version-only"]:
        return
    os.makedirs("third_party", exist_ok=True)
    os.makedirs("out", exist_ok=True)
    clone("glslang", "https://github.com/KhronosGroup/glslang", "15.1.0", "1062752a891c95b2bfeed9e356562d88f9df84ac")
    clone("Vulkan-Headers", "https://github.com/KhronosGroup/Vulkan-Headers", "v1.3.296", "29f979ee5aa58b7b005f805ea8df7a855c39ff37")
    get_oidn("2.4.1", "682d94ba57525ed177d73412e0ed903f576867bd048f830a5c6f63c56b25e8b8")
    get_oidn("2.5.1", "f11f91bc072a5e3a564515724cb72ab8fcfbc445c84a84c197ff9b16cc01396f")
    if WINDOWS:
        get_compiler()
    names = ("", "") if WINDOWS else ("x86_64-w64-mingw32-", "-posix")
    build_glslang(*names)
    build_dlls(*names)
    print("Making the package", flush=True)
    files = ["BakeryVulkan-%s.%s" % (version, kind) for kind in ("unitypackage", "zip")]
    run(sys.executable, "tools/make_package.py", *["out/" + name for name in files])
    with open("out/SHA256SUMS-%s.txt" % version, "w", newline="\n") as f:
        f.write("".join("%s  %s\n" % (checksum("out/" + name), name) for name in files))
    with open("out/version.txt", "w", newline="\n") as f:
        f.write(version + "\n")
    for path in sorted(glob.glob("out/*")):
        print("%11d  %s" % (os.path.getsize(path), path.replace("\\", "/")))


if __name__ == "__main__":
    try:
        main()
    except FileNotFoundError as e:
        sys.exit("A program or file is missing: %s. See \"Building it\" in README.md." % e)
    except subprocess.CalledProcessError as e:
        sys.exit("This command failed: " + " ".join(e.cmd))
