// Host-test log backend: module sources log through astia::log, which has no
// sink in a host unit test.  Units that link a logging module source also
// compile this file to supply the backend hooks.
#include <astia/log.hpp>

namespace astia::log::detail {
    void emit(level, const char*, u32) {}

    void prefix(record_builder& record, level, const char* context, u32 length) {
        record.append(context, length);
        record.append(": ", 2);
    }
} // namespace astia::log::detail

namespace astia::log {
    void flush() {}
} // namespace astia::log
