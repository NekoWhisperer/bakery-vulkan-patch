#!/bin/bash
# Cross-compiles optix.6.0.0.dll and OIDN2.dll on Linux with MinGW-w64 (posix threads).
# Needs: glslang 15.1.0 sources in $GLSLANG, its static MinGW build in $GLSLANG_BUILD,
# and Vulkan-Headers 1.3.296 in $VULKAN_HEADERS.
set -e
cd "$(dirname "$0")"
CXX=x86_64-w64-mingw32-g++-posix
x86_64-w64-mingw32-windres version.rc version.o
x86_64-w64-mingw32-windres version_oidn2.rc version_oidn2.o
for f in ptx gpu optix6; do
    $CXX -std=c++17 -O2 -fstack-protector-strong -c $f.cpp -o $f.o -I"$GLSLANG" -I"$GLSLANG_BUILD/include" -I"$VULKAN_HEADERS/include"
done
G=$GLSLANG_BUILD
$CXX -shared -static -s -Wl,--no-insert-timestamp -o optix.6.0.0.dll ptx.o gpu.o optix6.o version.o $G/glslang/libglslang-default-resource-limits.a $G/SPIRV/libSPIRV.a \
    $G/glslang/libglslang.a $G/glslang/libMachineIndependent.a $G/glslang/libGenericCodeGen.a $G/glslang/OSDependent/Windows/libOSDependent.a
$CXX -std=c++17 -O2 -fstack-protector-strong -shared -static -s -Wl,--no-insert-timestamp -o OIDN2.dll oidn2.cpp version_oidn2.o
