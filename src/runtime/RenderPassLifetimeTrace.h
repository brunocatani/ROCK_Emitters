#pragma once

#include <cstdint>

namespace rock_emitters::render_pass_trace
{
    // Crash research probe. FO4VR's render submission thread replays the
    // frame's render passes while game code keeps running; a pass returned to
    // its pool before that replay is drawn freed (the 0x28912C7 and
    // falloutvresl ValidateMaterial crashes). The probe keys every caller that
    // releases a pass, remembers released passes until the pool hands them out
    // again, and names the releaser when a replayed batch still holds one.
    // Hooks are installed once at plugin load and stay inert until the
    // RenderPassTrace setting is on.
    void install() noexcept;
    void setEnabled(bool enabled) noexcept;
    // Rate-limited totals; called from ROCK's frame callback.
    void report() noexcept;
    [[nodiscard]] bool watching() noexcept;
    // Replaying thread, after the native packet wait, with the batch's
    // borrowed pass array.
    void checkReplay(void* const* passes, std::uint32_t count) noexcept;
}
