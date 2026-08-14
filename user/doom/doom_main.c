#include "doomgeneric.h"

void doom_xj380_prepare_window(int argc, char **argv);

static int doom_has_iwad(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i)
    {
        if (argv[i] != NULL && argv[i][0] == '-' && argv[i][1] == 'i' && argv[i][2] == 'w' && argv[i][3] == 'a' &&
            argv[i][4] == 'd' && argv[i][5] == '\0')
            return 1;
    }
    return 0;
}

int main(int argc, char **argv, char **envp)
{
    (void)envp;
    char *default_argv[64];

    if (!doom_has_iwad(argc, argv))
    {
        int default_argc             = 0;
        default_argv[default_argc++] = argc > 0 && argv[0] != NULL ? argv[0] : (char *)"/apps/builtin/doom.elf";
        default_argv[default_argc++] = (char *)"-iwad";
        default_argv[default_argc++] = (char *)"/system/resources/doom/freedoom1.wad";
        for (int i = 1; i < argc && default_argc < (int)(sizeof(default_argv) / sizeof(default_argv[0])) - 1; ++i)
        {
            default_argv[default_argc++] = argv[i];
        }
        default_argv[default_argc] = NULL;
        argc                       = default_argc;
        argv                       = default_argv;
    }
    doom_xj380_prepare_window(argc, argv);
    doomgeneric_Create(argc, argv);
    while (1)
        doomgeneric_Tick();
    return 0;
}
