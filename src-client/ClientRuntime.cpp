#include "ClientRuntime.h"

#include "ClientStyleStore.h"
#include "render/GlowMaskTypes.h"

namespace glow::client {

bool enable() {
    initClientStyle();
    return render::enableOutlineRendering();
}

void disable() {
    shutdownClientStyle();
    render::disableOutlineRendering();
}

} // namespace glow::client
