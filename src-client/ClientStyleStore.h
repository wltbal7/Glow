#pragma once

#include "core/ClientStyleConfig.h"

#include <filesystem>
#include <string_view>

namespace glow::client {

void initClientStyle();
void shutdownClientStyle();
void ensureClientStyleCommandRegistered();

core::ClientStyleConfig currentClientStyle();
std::filesystem::path   clientStylePath();

bool reloadClientStyle();
bool resetClientStyle();
bool setClientStyleEnabled(bool enabled);
bool toggleClientStyleEnabled();
bool setClientStyleWidth(float widthScale);
bool setClientStyleHaloIntensity(float haloIntensity);
bool setClientStyleDarkEdge(core::StyleOverride mode);
bool setClientStyleHalo(core::StyleOverride mode);
bool setClientStyleToggleKey(std::string_view keyName);
bool setClientStyleUiKey(std::string_view keyName);
bool applyClientStyleFromUi(core::ClientStyleConfig const& updated);
void openClientStyleUi(bool fromChatCommand);

} // namespace glow::client
