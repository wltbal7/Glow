#pragma once

#include "core/MarkTypes.h"
#include "glow/api_v1.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

class Actor;
class Level;
class Player;

namespace glow::host {

std::optional<GlowRgbV1> parseColor(std::string_view input);
GlowPlayerKeyV1          playerKey(Player const&);
GlowTargetKeyV1          targetKey(Actor const&);

void enable();
void disable();

core::OutlineSettings outlineSettings();
uint64_t              worldRevision();
uint64_t              blockWorldRevision();
GlowContextV1         localContext();
bool                  hasWorld();

uint32_t setMark(GlowPlayerKeyV1, GlowTargetKeyV1, GlowRgbV1);
uint32_t setMarkWithTtl(GlowPlayerKeyV1, GlowTargetKeyV1, GlowRgbV1, uint64_t durationMs);
uint32_t clearMark(GlowPlayerKeyV1, GlowTargetKeyV1);
uint32_t readMark(GlowPlayerKeyV1, GlowTargetKeyV1, GlowRgbV1*);
uint32_t readMarkInfo(GlowPlayerKeyV1, GlowTargetKeyV1, GlowMarkInfoV1*);
uint32_t setAutoRule(GlowAutoRuleV1 const* rule);
uint32_t clearAutoRule(GlowAutoRuleV1 const* rule);

uint32_t setBlockMark(GlowPlayerKeyV1, GlowBlockPosV1, GlowRgbV1, uint64_t durationMs);
uint32_t clearBlockMark(GlowPlayerKeyV1, GlowBlockPosV1);
uint32_t readBlockMarkInfo(GlowPlayerKeyV1, GlowBlockPosV1, GlowMarkInfoV1*);
uint32_t setBlockAutoRule(GlowBlockAutoRuleV1 const* rule);
uint32_t clearBlockAutoRule(GlowBlockAutoRuleV1 const* rule);

std::optional<std::vector<core::StoredMark>> loadMarks(Level&, GlowPlayerKeyV1);
std::vector<core::ResolvedMark>              resolveMarks(Level&, std::span<core::StoredMark const>, Player const*);
std::vector<core::ResolvedMark> resolveEffectiveMarks(
    Level&,
    GlowPlayerKeyV1,
    std::span<core::StoredMark const>,
    Player const* dimensionObserver = nullptr
);
std::vector<core::ResolvedMark> resolveMarks(Level&, GlowPlayerKeyV1, Player const* dimensionObserver = nullptr);

std::optional<std::vector<core::StoredBlockMark>> loadBlockMarks(Level&, GlowPlayerKeyV1);
std::vector<core::ResolvedBlockMark>              resolveEffectiveBlockMarks(
    Level&,
    GlowPlayerKeyV1,
    std::span<core::StoredBlockMark const>,
    Player const* dimensionObserver = nullptr
);
std::vector<core::ResolvedBlockMark> resolveBlockMarks(
    Level&,
    GlowPlayerKeyV1,
    Player const* dimensionObserver = nullptr
);

} // namespace glow::host
