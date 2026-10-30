#pragma once

#include <task/pcb.h>

static constexpr const char *XJ380_CTRLMENU_PATH = "/apps/system/ctrlmenu/ctrlmenu.elf";

int xj380_launch_control_center(pcb_t parent, char *argv[]);
