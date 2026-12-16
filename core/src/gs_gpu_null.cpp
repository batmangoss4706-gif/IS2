// No GPU renderer outside Apple platforms (Metal is in gs_metal.mm).
#include "ps2core/gs_gpu.h"

#ifndef __APPLE__
namespace ps2 {
std::unique_ptr<GpuRenderer> GpuRenderer::create(uint32_t*, size_t, std::string* why) {
    if (why) *why = "no GPU renderer on this platform";
    return nullptr;
}
}
#endif
