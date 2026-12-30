#!/bin/bash
# Builds the DLLs from source and makes the release files in out/. Runs on Ubuntu 24.04 and downloads what it needs
# into third_party/. Packages: g++-mingw-w64-x86-64-posix binutils-mingw-w64-x86-64 cmake ninja-build git curl unzip python3
set -e
cd "$(dirname "$0")/.."
ROOT=$PWD
VERSION=$(sed -n 's/^const char\* const kVersion = "\(.*\)";$/\1/p' source/optix6.cpp)
[ -n "$VERSION" ]
TOOL=$(sed -n 's/^ *const string kToolVersion = "\(.*\)";$/\1/p' Assets/BakeryVulkan/Editor/BakeryVulkanFiles.cs)
for f in source/version.rc source/version_oidn2.rc; do
    grep -q "\"ProductVersion\", \"$TOOL\"" $f || { echo "BakeryVulkanFiles.cs has version $TOOL, but not $f"; exit 1; }
done
mkdir -p third_party out

# exactly these commits, whatever happens to the tags
fetch() {
    if [ ! -d "third_party/$1" ]; then
        git -c advice.detachedHead=false clone -q --depth 1 --branch "$3" "$2" "third_party/$1"
    fi
    [ "$(git -C "third_party/$1" rev-parse HEAD)" = "$4" ] || { echo "$1: not the expected commit"; exit 1; }
}
fetch glslang https://github.com/KhronosGroup/glslang 15.1.0 1062752a891c95b2bfeed9e356562d88f9df84ac
fetch Vulkan-Headers https://github.com/KhronosGroup/Vulkan-Headers v1.3.296 29f979ee5aa58b7b005f805ea8df7a855c39ff37
tools/get_oidn.sh

export GLSLANG=$ROOT/third_party/glslang GLSLANG_BUILD=$ROOT/third_party/glslang-build VULKAN_HEADERS=$ROOT/third_party/Vulkan-Headers
cmake -S "$GLSLANG" -B "$GLSLANG_BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Windows \
    -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc-posix -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++-posix -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres \
    -DBUILD_SHARED_LIBS=OFF -DENABLE_OPT=OFF -DENABLE_HLSL=OFF -DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_TESTS=OFF > /dev/null
cmake --build "$GLSLANG_BUILD" > /dev/null
source/build.sh
mkdir -p Assets/BakeryVulkan/Files
cp source/optix.6.0.0.dll Assets/BakeryVulkan/Files/optix.bytes
cp source/OIDN2.dll Assets/BakeryVulkan/Files/oidn2.bytes

python3 tools/make_package.py "out/BakeryVulkan-AMD-v$VERSION.unitypackage" "out/BakeryVulkan-AMD-v$VERSION.zip"
(cd out && sha256sum "BakeryVulkan-AMD-v$VERSION.unitypackage" "BakeryVulkan-AMD-v$VERSION.zip" > "SHA256SUMS-v$VERSION.txt")
echo "$VERSION" > out/version.txt
ls -l out
