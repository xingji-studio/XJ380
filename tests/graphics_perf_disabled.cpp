// Rendering harnesses run with diagnostics disabled. The statistics and device
// themselves are exercised with production sources in test_graphics_perf.py.
#include <graphics/perf.h>

GraphicsPerfStamp graphics_perf_begin(GraphicsPerfStage)
{
    return {};
}

void graphics_perf_end(GraphicsPerfStage, GraphicsPerfStamp, uint64_t, bool) {}
void graphics_perf_cancel(GraphicsPerfStage, GraphicsPerfStamp) {}
void graphics_perf_commands(GraphicsPerfStamp, uint64_t, uint64_t) {}
