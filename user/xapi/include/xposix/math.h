#pragma once

#include "../stdint.h"

#define PI       (float64_t)3.1415926535
#define TAU      (float64_t)6.2831853071
#define PI_DIV_2 (float64_t)1.5707963267

#define FORCE_EVAL(x)                              \
    do                                             \
    {                                              \
        if (sizeof(x) == sizeof(float))            \
        {                                          \
            volatile float __x __attribute__((unused)); \
            __x = (x);                             \
        }                                          \
        else if (sizeof(x) == sizeof(double))      \
        {                                          \
            volatile double __x __attribute__((unused)); \
            __x = (x);                             \
        }                                          \
        else                                       \
        {                                          \
            volatile long double __x __attribute__((unused)); \
            __x = (x);                             \
        }                                          \
    } while (0)

#ifdef __cplusplus
extern "C" {
#endif

double fabs(double x);
double floor(double x);
double ceil(double x);
double fmod(double x, double y);
double cos(double x);
double sqrt(double number);
double acos(double x);
double pow(double x, double y);
double ldexp(double x, int exp);
double sin(double x);
double asin(double x);
double atan(double x);
double tan(double x);
double atan2(double y, double x);
double log(double x);
double log10(double x);
double exp(double x);
double frexp(double x, int *exp);
float ceilf(float x);
float floorf(float x);
float roundf(float number);
int abs(int x);

#ifdef __cplusplus
}
#endif
