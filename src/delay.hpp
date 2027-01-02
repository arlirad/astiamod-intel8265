#pragma once

// Prefer the kernel's coroutine delay helper when the kernel provides it.
// The fallback keeps this module buildable against kernels predating
// <astia/core/delay.hpp>.
#if __has_include(<astia/core/delay.hpp>)
#include <astia/core/delay.hpp>
#else
#include <astia/arch/timer.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/task.hpp>
#include <astia/core/timer.hpp>

namespace astia::core {
    namespace detail {
        inline void intel8265_delay_fire(void* owner) {
            static_cast<completion<u8>*>(owner)->complete_deferred(1);
        }
    } // namespace detail

    inline task<void> delay(u64 nanoseconds) {
        if (nanoseconds == 0 || arch::timer_hz() == 0)
            co_return error_t::enone;

        completion<u8> done;

        if (!detail::arm_timer_callback(&done, &detail::intel8265_delay_fire,
                                        nanoseconds))
            co_return error_t::enone;

        (void) co_await done;

        co_return error_t::enone;
    }
} // namespace astia::core
#endif
