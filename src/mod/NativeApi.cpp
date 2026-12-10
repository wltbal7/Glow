#include "glow/api_v1.h"

#include "host/WorldMarks.h"
#include "host/WorldSync.h"

namespace {

uint32_t getContext(GlowContextV1* output) {
    if (!output) return GLOW_INVALID_ARGUMENT;
    *output = glow::host::localContext();
    if (output->role == GLOW_ROLE_NONE) *output = glow::sync::remoteContext();
    return GLOW_OK;
}

uint32_t getMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1* output) {
    const auto status = glow::host::readMark(viewer, target, output);
    return status == GLOW_NO_WORLD ? glow::sync::readRemoteMark(viewer, target, output) : status;
}

uint32_t getMarkInfo(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowMarkInfoV1* output) {
    const auto status = glow::host::readMarkInfo(viewer, target, output);
    return status == GLOW_NO_WORLD ? glow::sync::readRemoteMarkInfo(viewer, target, output) : status;
}

uint32_t requestSet(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1 color, uint64_t* id) {
    return glow::sync::requestRemoteMark({viewer, target}, color, id);
}

uint32_t requestSetWithTtl(
    GlowPlayerKeyV1 viewer,
    GlowTargetKeyV1 target,
    GlowRgbV1       color,
    uint64_t        durationMs,
    uint64_t*       id
) {
    return glow::sync::requestRemoteMarkWithTtl({viewer, target}, color, durationMs, id);
}

uint32_t requestClear(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, uint64_t* id) {
    return glow::sync::requestRemoteMark({viewer, target}, std::nullopt, id);
}

} // namespace

extern "C" GlowApiV1 const* glowGetApiV1(void) {
    static const GlowApiV1 api{
        1,
        sizeof(GlowApiV1),
        &glow::host::setMark,
        &glow::host::clearMark,
        &getMark,
        &getContext,
        &requestSet,
        &requestClear,
        &glow::sync::pollRemoteResult,
        &glow::host::setMarkWithTtl,
        &getMarkInfo,
        &requestSetWithTtl,
        &glow::host::setAutoRule,
        &glow::host::clearAutoRule
    };
    return &api;
}
