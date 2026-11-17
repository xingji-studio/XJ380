#include <dlinker.h>
#include <graphics/accel2d.h>
#include <graphics/accel2d_driver.h>

EXPORT_SYMBOL(g2d_surface_wrap);
EXPORT_SYMBOL(g2d_view_init_packed);
EXPORT_SYMBOL(g2d_surface_create);
EXPORT_SYMBOL(g2d_surface_retain);
EXPORT_SYMBOL(g2d_surface_release);
EXPORT_SYMBOL(g2d_cpu_begin);
EXPORT_SYMBOL(g2d_cpu_end);
EXPORT_SYMBOL(g2d_surface_content_version);
EXPORT_SYMBOL(g2d_surface_describe);
EXPORT_SYMBOL(g2d_query_cpu);
EXPORT_SYMBOL(g2d_execute);
EXPORT_SYMBOL(g2d_fill_rect);
EXPORT_SYMBOL(g2d_blit);
EXPORT_SYMBOL(g2d_composite);
EXPORT_SYMBOL(g2d_blend_coverage);
EXPORT_SYMBOL(g2d_register_driver);
EXPORT_SYMBOL(g2d_unregister_driver);
EXPORT_SYMBOL(g2d_runtime_start);
EXPORT_SYMBOL(g2d_submit);
EXPORT_SYMBOL(g2d_fence_retain);
EXPORT_SYMBOL(g2d_fence_release);
EXPORT_SYMBOL(g2d_fence_poll);
EXPORT_SYMBOL(g2d_fence_info);
EXPORT_SYMBOL(g2d_fence_wait);
EXPORT_SYMBOL(g2d_fence_cancel);
EXPORT_SYMBOL(g2d_cpu_wait_begin);
EXPORT_SYMBOL(g2d_service);
EXPORT_SYMBOL(g2d_queue_stats);
