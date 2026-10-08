#pragma once

namespace rock_emitters::reticle_cache
{
    enum class State { Empty, Pending, Ready, Rejected };
    enum class Action { Reload, ReadPending, Refit, Reuse, KeepRejected };

    // Target-publication epochs do not identify geometry. Missing one aim
    // sample must not discard completed mesh readback. Changed resources
    // invalidate it; changed local transforms only require a new frame fit.
    constexpr Action choose(State state, bool sameResources, bool samePose, bool buffersReady,
        bool retryReadback=false) noexcept
    {
        if (state==State::Empty || !sameResources) return Action::Reload;
        if (state==State::Rejected && retryReadback) return Action::Reload;
        if (state==State::Pending) return Action::ReadPending;
        if (!samePose) return buffersReady ? Action::Refit : Action::Reload;
        return state==State::Ready ? Action::Reuse : Action::KeepRejected;
    }
}
