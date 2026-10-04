#pragma once

#include <Windows.h>
#include <cstdint>

namespace rock_emitters::crash_capture
{
    enum class RenderActivity : LONG { Idle, QualificationReset, Qualification, Drawing };

    // Opt-in at build time. The helper waits on a crash event or process exit;
    // no polling, debugger attachment, scheduler, or game-thread worker exists.
    [[nodiscard]] DWORD start(const wchar_t* helper, const wchar_t* directory) noexcept;
    void weaponChanged(std::uint64_t generation) noexcept;
    void renderActivity(RenderActivity activity, std::uintptr_t geometry = 0) noexcept;
}
