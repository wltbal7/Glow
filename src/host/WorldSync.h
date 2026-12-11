#pragma once

#include "core/ClientStyleConfig.h"
#include "core/MarkTypes.h"
#include "core/SyncCodec.h"
#include "glow/api_v1.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>

class Level;
class Player;

namespace glow::sync {

void enable();
void disable();

GlowContextV1 remoteContext();
uint32_t      readRemoteMark(GlowPlayerKeyV1, GlowTargetKeyV1, GlowRgbV1*);
uint32_t      readRemoteMarkInfo(GlowPlayerKeyV1, GlowTargetKeyV1, GlowMarkInfoV1*);
uint32_t      requestRemoteMark(core::MarkKey, std::optional<GlowRgbV1>, uint64_t*);
uint32_t      requestRemoteMarkWithTtl(core::MarkKey, GlowRgbV1, uint64_t durationMs, uint64_t*);
uint32_t      pollRemoteResult(uint64_t, uint32_t*);

uint32_t      readRemoteBlockMarkInfo(GlowPlayerKeyV1, GlowBlockPosV1, GlowMarkInfoV1*);
uint32_t      requestRemoteBlockMark(
    GlowPlayerKeyV1,
    GlowBlockPosV1,
    std::optional<GlowRgbV1>,
    uint64_t  durationMs,
    uint64_t* outRequestId
);

#ifdef GLOW_CLIENT
std::shared_ptr<core::RuntimeWorldView const>                         updateClient(Level const&, Player const&);
std::map<int64_t, std::chrono::steady_clock::time_point>              currentClientDeadlines();
std::shared_ptr<core::BlockWorldView const>                           updateClientBlocks(Level const&, Player const&);
std::map<core::BlockCoordKey, std::chrono::steady_clock::time_point>  currentClientBlockDeadlines();
bool                                                                  requestStyleUiOpen(core::ClientStyleConfig const&, bool fromChat);
#endif

} // namespace glow::sync
