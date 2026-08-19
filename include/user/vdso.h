#pragma once

#include <stdint.h>

typedef struct process_control_block *pcb_t;

int map_linux_vdso(pcb_t process, uint64_t *ehdr_address);
