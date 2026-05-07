#include "./include/xposix.h"

void (*signal(int, void (*handler)(int)))(int)
{
    return handler;
}
