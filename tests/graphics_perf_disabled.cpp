// Rendering harnesses normally disable statistics. A native transport test
// opts in only to check the backend's bounded submit/poll timing records.
#include <graphics/perf.h>

GraphicsPerfStamp graphics_perf_begin(GraphicsPerfStage)
{
    return {};
}

void graphics_perf_end(GraphicsPerfStage, GraphicsPerfStamp, uint64_t, bool) {}
void graphics_perf_cancel(GraphicsPerfStage, GraphicsPerfStamp) {}
void graphics_perf_commands(GraphicsPerfStamp, uint64_t, uint64_t) {}
bool graphics_perf_test_enabled{};
bool graphics_perf_enabled() { return graphics_perf_test_enabled; }

#include <graphics/cadence_policy.h>
uint8_t graphics_cadence_test_policy{};
uint8_t graphics_cadence_policy_requested() { return graphics_cadence_test_policy; }
uint8_t graphics_cadence_policy_applied() { return graphics_cadence_test_policy; }
void graphics_cadence_policy_latched(uint8_t, uint64_t) {}
void graphics_cadence_callback_record(uint64_t, uint64_t, bool, uint8_t) {}
void graphics_cadence_service(uint64_t, bool) {}
