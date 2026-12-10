#include "ClientRuntime.h"

#include "render/GlowMaskTypes.h"

namespace glow::client {

bool enable() {
    return render::enableOutlineRendering();
}

void disable() {
    render::disableOutlineRendering();
}

} // namespace glow::client
