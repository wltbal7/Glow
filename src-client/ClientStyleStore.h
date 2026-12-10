#pragma once

#include "core/ClientStyleConfig.h"

#include <filesystem>

namespace glow::client {

void initClientStyle();
void shutdownClientStyle();
void ensureClientStyleCommandRegistered();

core::ClientStyleConfig currentClientStyle();
std::filesystem::path   clientStylePath();

bool reloadClientStyle();
bool resetClientStyle();
bool setClientStyleWidth(float widthScale);
bool setClientStyleHaloIntensity(float haloIntensity);
bool setClientStyleDarkEdge(core::StyleOverride mode);
bool setClientStyleHalo(core::StyleOverride mode);

} // namespace glow::client
