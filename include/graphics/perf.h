#pragma once

#include <graphics/perf_abi.h>

struct GraphicsPerfStamp
{
    uint64_t session, started_ns;
};

// These calls allocate nothing and perform no I/O. Call only outside sheet,
// dock, queue and driver metadata spin locks. Disabled sampling reads no clock.
GraphicsPerfStamp graphics_perf_begin(GraphicsPerfStage stage);
void graphics_perf_end(GraphicsPerfStage stage, GraphicsPerfStamp stamp, uint64_t bytes = 0, bool success = true);
// Discard a probe that discovered no work for this stage. Consumes the stamp;
// a probe from a stopped/replaced session cannot change the next session.
void graphics_perf_cancel(GraphicsPerfStage stage, GraphicsPerfStamp stamp);
void graphics_perf_commands(GraphicsPerfStamp stamp, uint64_t device, uint64_t cpu);
bool graphics_perf_start();
bool graphics_perf_stop();
bool graphics_perf_enabled();
void graphics_perf_snapshot(GraphicsPerfSnapshot *snapshot);
void graphics_perf_output(uint32_t width, uint32_t height, uint32_t vendor, uint32_t device, uint64_t capabilities);
void graphics_perf_initialize(uint32_t width, uint32_t height);
void graphics_perf_service();
void graphics_perf_expire(uint64_t now);

// An early return is a failed attempt unless finish() records its outcome.
// Asynchronous lifetimes use a retained Stamp instead of retaining this scope.
class GraphicsPerfScope {
  public:
    explicit GraphicsPerfScope(GraphicsPerfStage stage) : stage_(stage), stamp_(graphics_perf_begin(stage)) {}
    ~GraphicsPerfScope()
    {
        finish(false);
    }
    void finish(bool success = true, uint64_t bytes = 0)
    {
        graphics_perf_end(stage_, stamp_, bytes, success);
        stamp_ = {};
    }
    void cancel()
    {
        graphics_perf_cancel(stage_, stamp_);
        stamp_ = {};
    }
    GraphicsPerfScope(const GraphicsPerfScope &)            = delete;
    GraphicsPerfScope &operator=(const GraphicsPerfScope &) = delete;

  private:
    GraphicsPerfStage stage_;
    GraphicsPerfStamp stamp_;
};
