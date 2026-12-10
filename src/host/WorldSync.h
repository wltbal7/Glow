#pragma once

#include "core/MarkTypes.h"
#include "core/SyncCodec.h"
#include "glow/api_v1.h"

#include <cstdint>
#include <memory>
#include <optional>

class Level;
class Player;

namespace glow::sync {

void enable();
void disable();

GlowContextV1 remoteContext();
uint32_t      readRemoteMark(GlowPlayerKeyV1, GlowTargetKeyV1, GlowRgbV1*);
uint32_t      requestRemoteMark(core::MarkKey, std::optional<GlowRgbV1>, uint64_t*);
uint32_t      pollRemoteResult(uint64_t, uint32_t*);

#ifdef GLOW_CLIENT
std::shared_ptr<core::RuntimeWorldView const> updateClient(Level const&, Player const&);
#endif

} // namespace glow::sync
