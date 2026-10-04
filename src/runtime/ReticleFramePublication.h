#pragma once

#include <atomic>
#include <cstdint>

namespace rock_emitters
{
    // One ROCK callback owns this transaction. Preparing a successful next
    // frame must not revoke the current copied target from the render thread.
    // A failed/abandoned callback revokes on exit; an asynchronous lifecycle
    // clear also prevents this transaction from resurrecting its old target.
    class ReticleFramePublication final
    {
    public:
        explicit ReticleFramePublication(std::atomic_uint64_t& epoch) noexcept :
            _epoch(epoch), _captured(epoch.load(std::memory_order_acquire)) {}

        ~ReticleFramePublication()
        {
            if (!_accepted) _epoch.fetch_add(1, std::memory_order_acq_rel);
        }

        ReticleFramePublication(const ReticleFramePublication&) = delete;
        ReticleFramePublication& operator=(const ReticleFramePublication&) = delete;

        [[nodiscard]] std::uint64_t epoch() const noexcept { return _captured; }
        [[nodiscard]] bool current() const noexcept
        {
            return _captured == _epoch.load(std::memory_order_acquire);
        }

        [[nodiscard]] bool accept() noexcept
        {
            _accepted = current();
            return _accepted;
        }

    private:
        std::atomic_uint64_t& _epoch;
        const std::uint64_t _captured;
        bool _accepted{};
    };
}
