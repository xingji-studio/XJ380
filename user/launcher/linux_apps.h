// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string.h>

struct LauncherLinuxApp
{
    char path[256], name[512], default_name[512], keywords[1024];
};

// Returned metadata stays valid until the next scan. No descriptors are executed here.
extern "C" const LauncherLinuxApp *launcher_linux_apps(const char *home, const char *data_home,
                                                       const char *data_dirs, const char *path, int language,
                                                       size_t *count);
extern "C" const char *launcher_linux_icon(size_t index);
