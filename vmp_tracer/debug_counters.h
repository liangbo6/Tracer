#pragma once

#ifdef VMPTRACER_DEBUG

#include <cstdio>
#include <cstdint>
#include <cstddef>

struct DebugCounters {
    uint64_t blocks_compiled;
    uint64_t blocks_evicted;
    uint64_t cache_hits;
    uint64_t nb_calls;
    uint64_t nb_exits;
    size_t   peak_cache_size;
    size_t   peak_jit_compiled;
};

extern DebugCounters g_dbg;

#define DBG_INC(field)       (++g_dbg.field)
#define DBG_MAX(field, v)    do { if ((v) > g_dbg.field) g_dbg.field = (v); } while(0)
#define DBG_PRINT(...)       std::printf(__VA_ARGS__)
#define DBG_DUMP()           DebugDump()
#define DBG_INIT()           do { g_dbg = DebugCounters{}; } while(0)

void DebugDump();

#else

#define DBG_INC(field)       ((void)0)
#define DBG_MAX(field, v)    ((void)0)
#define DBG_PRINT(...)       ((void)0)
#define DBG_DUMP()           ((void)0)
#define DBG_INIT()           ((void)0)

#endif
