// Stand-in when the Metal renderer (gs_metal.mm) isn't part of the build:
// every non-iPhone build unless it defines PS2_HAS_METAL (the macOS Metal probe does).
#include "ps2core/gs_gpu.h"
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if !defined(PS2_HAS_METAL) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
namespace ps2 {
std::unique_ptr<GpuRenderer> GpuRenderer::create(uint32_t*, size_t, std::string* why) {
    if (why) *why = "no GPU renderer on this platform";
    return nullptr;
}
}
#endif
