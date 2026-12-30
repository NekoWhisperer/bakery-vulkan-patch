#!/bin/bash
# Downloads the two official Open Image Denoise builds and puts the files that the package needs into third_party/.
# They are not in the repository, because they are 150 MB.
set -e
cd "$(dirname "$0")/.."
mkdir -p third_party
get() {
    local zip=third_party/oidn-$1.zip
    [ -f "$zip" ] || curl -fL -o "$zip" "https://github.com/RenderKit/oidn/releases/download/v$1/oidn-$1.x64.windows.zip"
    echo "$2  $zip" | sha256sum -c
    mkdir -p "third_party/oidn-$1"
    unzip -qoj "$zip" -d "third_party/oidn-$1" "*/bin/OpenImageDenoise.dll" "*/bin/OpenImageDenoise_core.dll" \
        "*/bin/OpenImageDenoise_device_cpu.dll" "*/bin/OpenImageDenoise_device_hip.dll" \
        "*/bin/OpenImageDenoise_device_cuda.dll" "*/bin/tbb12.dll"
}
get 2.4.1 682d94ba57525ed177d73412e0ed903f576867bd048f830a5c6f63c56b25e8b8
get 2.5.1 f11f91bc072a5e3a564515724cb72ab8fcfbc445c84a84c197ff9b16cc01396f
