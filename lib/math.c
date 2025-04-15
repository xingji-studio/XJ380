#pragma once
#include "../include/include.h"

int32_t equal(float64_t elem1, float64_t elem2)
{
	if ((elem1 - elem2 < 0.0000001) && (elem1 - elem2 > -0.0000001))
		return 1;	//相等
	else
		return 0;	//不相等
}

float64_t power_unsigned_exp(float64_t base, uint32_t exponent)
{
	float64_t result = 0.0;
	
	if (0 == exponent)
		return 1.0;
	if (1 == exponent)
		return base;
 
	result = power_unsigned_exp(base, exponent / 2);
	if (exponent & 1 == 1)
		result *= base;
	
	return result;
}
 
float64_t pow(float64_t base, int32_t exponent)
{
	uint32_t abs_exponent = exponent;
	float64_t result = 0.0;
	bool invalid_input = 0;
	
	if (equal(base, 0.0) && exponent < 0)
	{
		invalid_input = 1;
		return 0.0;
	}
 
	if (exponent < 0)
		abs_exponent = (uint32_t)(-exponent);
	
	result = power_unsigned_exp(base, abs_exponent >> 1);
	result *= result;
 
	if (result < 0)
		result = 1.0 / result;
	
	return result;
}

double sqrt(double x) {
    double result;
    __asm__ (
        "fsqrt" : "=t"(result) : "0"(x)
    );
    return result;
}

double sin(double x) {
    double result;
    __asm__ (
        "fsin" : "=t"(result) : "0"(x)
    );
    return result;
}

double cos(double x) {
    double result;
    __asm__ (
        "fcos" : "=t"(result) : "0"(x)
    );
    return result;
}
double acos(double x) {
    double result;
    __asm__ (
        "fld1;"             // 将1加载到栈顶
        "fld %1;"           // 将x加载到栈顶
        "fsubp;"            // 计算栈顶两数的差，即 1 - x
        "fsqrt;"            // 计算平方根
        "fld %1;"           // 再次将x加载到栈顶
        "fpatan;"           // 计算反正切
        : "=t"(result)      // 输出
        : "m"(x)            // 输入
        : "st(1)"           // 栈顶寄存器被修改
    );
    return result;
}
unsigned int abs(int value)
{
    unsigned int copyed_value = value;
    return (copyed_value > 0x80000000) ? -value : copyed_value;
}


double fabs(double x) {
    return (x < 0.0) ? -x : x;
}
double floor(double x) {
    if (x >= 0) {
        return (int)(x);
    } else {
        return (int)(x) - 1;
    }
}
double ceil(double x) {
    if (x >= 0) {
        return (int)(x) + (x != (int)(x));
    } else {
        return (int)(x);
    }
}

double round(double x) {
    // 负数
    if(x < 0.0) {
        return -round(-x);
    }
    
    /*
		114.514 + 0.5 = 115.014 -> 115
		114.414 + 0.5 = 114.914 -> 114
	*/
    return (double)((long)(x + 0.5));
}

double fmod(double x, double y) {
    double result;
    __asm__ (
        "fld %2;"           // 将y加载到栈顶
        "fld %1;"           // 将x加载到栈顶
        "fprem;"            // 计算x除以y的余数
        "fstp %0;"          // 将结果存储到result并弹出栈顶
        : "=m"(result)      // 输出
        : "m"(x), "m"(y)    // 输入
    );
    return result;
}