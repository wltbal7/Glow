#include "ServerRuntime.h"

#include "mod/Glow.h"

namespace glow::server {

bool enable() {
    Glow::getInstance().getSelf().getLogger().info(
        "Glow {} server runtime active on BDS (authoritative host)",
        GLOW_VERSION
    );
    return true;
}

void disable() {}

} // namespace glow::server
