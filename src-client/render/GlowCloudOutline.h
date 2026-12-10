#pragma once

#include "render/GlowMaskTypes.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace glow::render {

void enableCloudOutline();
void disableCloudOutline();
void setCloudOutlineActive(bool active);
bool hasCloudOutline();

void                       trackCloudVertexUpload(uint64_t destination, std::span<std::byte const> source);
std::vector<CloudIndexRun> cloudIndexRuns(uint64_t vertexAddress, unsigned indexCount);

} // namespace glow::render
