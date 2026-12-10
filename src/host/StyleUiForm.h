#pragma once

#include "core/ClientStyleConfig.h"
#include "glow/api_v1.h"

#include <functional>

class Level;

namespace glow::host {

using StyleUiApplyCallback = std::function<void(core::ClientStyleConfig const&)>;

void scheduleStyleUiForm(
    GlowPlayerKeyV1          viewer,
    core::ClientStyleConfig  initialCfg,
    StyleUiApplyCallback     onApplied,
    int                      initialDelayMs = 150
);

void tickStyleUiForms(Level& level);
void clearStyleUiForms();

} // namespace glow::host
