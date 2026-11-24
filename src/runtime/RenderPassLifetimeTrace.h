#pragma once

namespace rock_emitters::render_pass_trace
{
    // Crash research probe. FO4VR's render submission thread replays the
    // frame's render passes while game code keeps running; a pass returned to
    // its pool during that replay is drawn freed (the 0x28912C7 and
    // falloutvresl ValidateMaterial crashes). The probe logs each distinct
    // caller that releases a pass while the submission thread holds the
    // renderer lock. Hooks are installed once at plugin load and stay inert
    // until the RenderPassTrace setting is on.
    void install() noexcept;
    void setEnabled(bool enabled) noexcept;
    // Rate-limited totals; called from ROCK's frame callback.
    void report() noexcept;
}
