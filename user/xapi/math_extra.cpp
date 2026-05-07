#include "./include/xposix.h"

static const double XAPI_PI = 3.14159265358979323846;
static const double XAPI_HALF_PI = XAPI_PI * 0.5;

static double wrap_angle(double value);

static double absd(double value)
{
    return value < 0.0 ? -value : value;
}

double fabs(double x)
{
    return absd(x);
}

double floor(double x)
{
    double whole = (double)(long long)x;
    if (x < 0.0 && whole != x) whole -= 1.0;
    return whole;
}

double ceil(double x)
{
    double whole = (double)(long long)x;
    if (x > 0.0 && whole != x) whole += 1.0;
    return whole;
}

float floorf(float x)
{
    return (float)floor((double)x);
}

float ceilf(float x)
{
    return (float)ceil((double)x);
}

float roundf(float x)
{
    return x < 0.0f ? ceilf(x - 0.5f) : floorf(x + 0.5f);
}

double fmod(double x, double y)
{
    if (y == 0.0) return 0.0;
    long long q = (long long)(x / y);
    return x - (double)q * y;
}

double sqrt(double x)
{
    if (x <= 0.0) return 0.0;
    double estimate = x > 1.0 ? x : 1.0;
    for (int i = 0; i < 20; ++i)
        estimate = 0.5 * (estimate + x / estimate);
    return estimate;
}

double cos(double x)
{
    x = wrap_angle(x);
    double term = 1.0;
    double sum  = 1.0;
    double x2   = x * x;
    for (int i = 1; i < 12; ++i)
    {
        term *= -x2 / ((double)(2 * i - 1) * (double)(2 * i));
        sum += term;
    }
    return sum;
}

double sin(double x)
{
    x = wrap_angle(x);
    double term = x;
    double sum  = x;
    double x2   = x * x;
    for (int i = 1; i < 12; ++i)
    {
        term *= -x2 / ((double)(2 * i) * (double)(2 * i + 1));
        sum += term;
    }
    return sum;
}

double asin(double x)
{
    return atan2(x, sqrt(1.0 - x * x));
}

double acos(double x)
{
    return XAPI_HALF_PI - asin(x);
}

double atan(double x)
{
    return atan2(x, 1.0);
}

double pow(double x, double y)
{
    long long exp_i = (long long)y;
    if ((double)exp_i != y) return exp(y * log(x));
    bool negative = exp_i < 0;
    if (negative) exp_i = -exp_i;
    double result = 1.0;
    double base = x;
    while (exp_i > 0)
    {
        if (exp_i & 1LL) result *= base;
        base *= base;
        exp_i >>= 1;
    }
    return negative ? 1.0 / result : result;
}

double ldexp(double x, int exp_value)
{
    if (exp_value > 0)
    {
        while (exp_value-- > 0)
            x *= 2.0;
    }
    else
    {
        while (exp_value++ < 0)
            x *= 0.5;
    }
    return x;
}

int abs(int x)
{
    return x < 0 ? -x : x;
}

static double wrap_angle(double value)
{
    while (value > XAPI_PI)
        value -= XAPI_PI * 2.0;
    while (value < -XAPI_PI)
        value += XAPI_PI * 2.0;
    return value;
}

double tan(double x)
{
    x = wrap_angle(x);
    if (x > XAPI_HALF_PI - 0.001) x = XAPI_HALF_PI - 0.001;
    if (x < -XAPI_HALF_PI + 0.001) x = -XAPI_HALF_PI + 0.001;
    double x2 = x * x;
    return x + (x * x2) / 3.0 + (2.0 * x * x2 * x2) / 15.0;
}

static double atan_approx(double value)
{
    if (value > 1.0) return XAPI_HALF_PI - atan_approx(1.0 / value);
    if (value < -1.0) return -XAPI_HALF_PI - atan_approx(1.0 / value);
    double x2 = value * value;
    return value / (1.0 + 0.280872 * x2);
}

double atan2(double y, double x)
{
    if (x > 0.0) return atan_approx(y / x);
    if (x < 0.0) return y >= 0.0 ? atan_approx(y / x) + XAPI_PI : atan_approx(y / x) - XAPI_PI;
    if (absd(y) < 1e-12) return 0.0;
    return y > 0.0 ? XAPI_HALF_PI : -XAPI_HALF_PI;
}

double exp(double x)
{
    double term = 1.0;
    double sum  = 1.0;
    for (int i = 1; i < 24; ++i)
    {
        term *= x / (double)i;
        sum += term;
    }
    return sum;
}

double log(double x)
{
    if (x <= 0.0) return 0.0;
    int exponent = 0;
    while (x > 2.0)
    {
        x *= 0.5;
        ++exponent;
    }
    while (x < 1.0)
    {
        x *= 2.0;
        --exponent;
    }
    double y = (x - 1.0) / (x + 1.0);
    double y2 = y * y;
    double term = y;
    double sum = 0.0;
    for (int n = 1; n < 32; n += 2)
    {
        sum += term / (double)n;
        term *= y2;
    }
    return 2.0 * sum + (double)exponent * 0.6931471805599453;
}

double log10(double x)
{
    return log(x) / 2.302585092994046;
}

double frexp(double x, int *out_exp)
{
    int exponent = 0;
    if (x == 0.0)
    {
        if (out_exp != NULL) *out_exp = 0;
        return 0.0;
    }
    double sign = x < 0.0 ? -1.0 : 1.0;
    x = absd(x);
    while (x >= 1.0)
    {
        x *= 0.5;
        ++exponent;
    }
    while (x < 0.5)
    {
        x *= 2.0;
        --exponent;
    }
    if (out_exp != NULL) *out_exp = exponent;
    return x * sign;
}
