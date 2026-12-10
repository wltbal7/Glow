#include "mod/Glow.h"

#include "host/WorldMarks.h"
#include "host/WorldSync.h"
#include "ll/api/mod/RegisterHelper.h"

#ifdef GLOW_CLIENT
#include "ClientRuntime.h"
#endif

#ifdef GLOW_SERVER
#include "ServerRuntime.h"
#endif

namespace glow {

Glow& Glow::getInstance() {
    static Glow instance;
    return instance;
}

bool Glow::load() {
    getSelf().getLogger().info("Glow {} loading ({}; LeviLamina SDK 26.60.8)", GLOW_VERSION, GLOW_TARGET_TYPE);
    host::enable();
    return true;
}

bool Glow::enable() {
    sync::enable();
#ifdef GLOW_CLIENT
    if (!client::enable()) {
        getSelf().getLogger().error("Failed to enable Glow client rendering");
        return false;
    }
#endif
#ifdef GLOW_SERVER
    if (!server::enable()) {
        getSelf().getLogger().error("Failed to enable Glow server runtime");
        return false;
    }
#endif
    getSelf().getLogger().info("Glow enabled");
    return true;
}

bool Glow::disable() {
    sync::disable();
    host::disable();
#ifdef GLOW_CLIENT
    client::disable();
#endif
#ifdef GLOW_SERVER
    server::disable();
#endif
    getSelf().getLogger().debug("Disabling...");
    return true;
}

} // namespace glow

LL_REGISTER_MOD(glow::Glow, glow::Glow::getInstance());
