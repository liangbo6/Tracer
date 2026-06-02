#include "debug_counters.h"

#ifdef VMPTRACER_DEBUG

DebugCounters g_dbg = {};

void DebugDump() {
    std::printf(
        "\n[DEBUG] JIT blocks: compiled=%llu  evicted=%llu  active=%llu\n"
        "[DEBUG] Cache:     hits=%llu  peak=%zu\n"
        "[DEBUG] NativeBridge: calls=%llu  exits=%llu\n"
        "[DEBUG] Peak JIT compiled: %zu\n",
        (unsigned long long)g_dbg.blocks_compiled,
        (unsigned long long)g_dbg.blocks_evicted,
        (unsigned long long)(g_dbg.blocks_compiled - g_dbg.blocks_evicted),
        (unsigned long long)g_dbg.cache_hits,
        g_dbg.peak_cache_size,
        (unsigned long long)g_dbg.nb_calls,
        (unsigned long long)g_dbg.nb_exits,
        g_dbg.peak_jit_compiled);
}

#endif
