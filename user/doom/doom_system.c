#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "doomtype.h"
#include "i_system.h"
#include "m_argv.h"

typedef struct doom_exit_handler
{
    atexit_func_t             func;
    boolean                   run_on_error;
    struct doom_exit_handler *next;
} doom_exit_handler;

static doom_exit_handler *doom_exit_handlers;

void doom_xj380_close_window(void);

void I_AtExit(atexit_func_t func, boolean run_on_error)
{
    doom_exit_handler *handler = (doom_exit_handler *)malloc(sizeof(doom_exit_handler));
    if (handler == NULL) return;

    handler->func         = func;
    handler->run_on_error = run_on_error;
    handler->next         = doom_exit_handlers;
    doom_exit_handlers    = handler;
}

static void run_exit_handlers(boolean error_only)
{
    for (doom_exit_handler *handler = doom_exit_handlers; handler != NULL; handler = handler->next)
    {
        if (!error_only || handler->run_on_error) handler->func();
    }
}

void I_Tactile(int on, int off, int total)
{
    (void)on;
    (void)off;
    (void)total;
}

byte *I_ZoneBase(int *size)
{
    int mib       = 6;
    int parameter = M_CheckParmWithArgs("-mb", 1);
    if (parameter > 0) mib = atoi(myargv[parameter + 1]);
    if (mib < 6) mib = 6;

    byte *memory = (byte *)malloc((size_t)mib * 1024 * 1024);
    if (memory == NULL) I_Error("Unable to allocate %i MiB of RAM for zone", mib);
    *size = mib * 1024 * 1024;
    return memory;
}

boolean I_ConsoleStdout(void)
{
    return false;
}

void I_Quit(void)
{
    run_exit_handlers(false);
    doom_xj380_close_window();
    exit(0);
}

void I_Error(char *error, ...)
{
    va_list args;
    va_start(args, error);
    vfprintf(stderr, error, args);
    fprintf(stderr, "\n");
    va_end(args);

    run_exit_handlers(true);
    doom_xj380_close_window();
    exit(-1);
}

boolean I_GetMemoryValue(unsigned int offset, void *value, int size)
{
    static const unsigned char dos_memory[] = {
        0x9e, 0x0f, 0xc9, 0x00, 0x65, 0x04, 0x70, 0x00, 0x16, 0x00,
    };

    if (offset >= sizeof(dos_memory)) return false;
    if (size == 1 && offset + 1 <= sizeof(dos_memory))
    {
        *(unsigned char *)value = dos_memory[offset];
        return true;
    }
    if (size == 2 && offset + 2 <= sizeof(dos_memory))
    {
        *(unsigned short *)value = (unsigned short)(dos_memory[offset] | dos_memory[offset + 1] << 8);
        return true;
    }
    if (size == 4 && offset + 4 <= sizeof(dos_memory))
    {
        *(unsigned int *)value = (unsigned int)(dos_memory[offset] | dos_memory[offset + 1] << 8 |
                                                dos_memory[offset + 2] << 16 | dos_memory[offset + 3] << 24);
        return true;
    }
    return false;
}

void I_PrintBanner(char *text)
{
    printf("%s\n", text);
}

void I_PrintDivider(void)
{
    printf("===========================================================================\n");
}

void I_PrintStartupBanner(char *gamedescription)
{
    I_PrintDivider();
    I_PrintBanner(gamedescription);
    I_PrintDivider();
}
