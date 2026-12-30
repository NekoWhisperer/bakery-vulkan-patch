// The speed test for memtest.cpp, which does not see the DLL's own types.
#include "gpu.hpp"

double runSpeedTest() {
    return speedTest(Gpu::devices()[0]);
}
