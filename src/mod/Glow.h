#pragma once

#include "ll/api/mod/NativeMod.h"

namespace glow {

class Glow {
public:
    static Glow& getInstance();

    Glow() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    bool load();
    bool enable();
    bool disable();

private:
    ll::mod::NativeMod& mSelf;
};

} // namespace glow
