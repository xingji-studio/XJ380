#pragma once

#include <stdint.h>

void asm_cpuid(uint32_t main_op, uint32_t sub_op, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx);
void get_cpu_name(char *name);
void get_cpu_vendor(char *vendor);
bool mtrr_supported();
