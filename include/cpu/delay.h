#pragma once

#include <stdint.h>

void     delay(uint32_t count);
uint64_t get_cpu_freq_mhz();
void     delay_us(uint64_t us);
void     delay_ms(uint64_t ms);
void     delay_s(uint64_t seconds);
void     delay_us_hp(uint64_t us);
void     delay_ms_hp(uint64_t ms);
void     delay_s_hp(uint64_t seconds);
