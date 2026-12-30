#!/bin/bash
# Builds memtest on Linux. usage: build.sh <output> [extra compiler flags]
# Needs $GLSLANG (glslang 15.1.0 sources), $GLSLANG_NATIVE (its static Linux build), $VULKAN_HEADERS.
set -e
cd "$(dirname "$0")"
OUT=$1
shift
python3 ../../tools/build_release.py --version-only
G=$GLSLANG_NATIVE
g++ -std=c++17 -g "$@" -Wall -Wno-attributes -Wno-unused-function -I. -I../../source -I"$VULKAN_HEADERS/include" -I"$GLSLANG" -I"$G/include" -o "$OUT" \
    memtest.cpp speed.cpp ../../source/ptx.cpp ../../source/gpu.cpp ../../source/optix6.cpp $G/glslang/libglslang-default-resource-limits.a $G/SPIRV/libSPIRV.a \
    $G/glslang/libglslang.a $G/glslang/libMachineIndependent.a $G/glslang/libGenericCodeGen.a -static-libstdc++ -Wl,--exclude-libs,ALL -ldl -lpthread
