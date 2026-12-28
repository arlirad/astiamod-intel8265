#include <astia/core/task.hpp>
#include <astia/log.hpp>
#include <astia/module.hpp>

#include "driver.hpp"

namespace {
    using logs = astia::log::context<"intel8265">;
} // namespace

astia::core::task<void> module_main() {
    logs::info("enter");
    astia::log::flush();

    if (!astia::intel8265::init()) {
        logs::error("driver registration failed");
        astia::log::flush();

        co_return astia::error_t::eio;
    }

    logs::info("driver registered");
    astia::log::flush();

    co_return astia::error_t::enone;
}
