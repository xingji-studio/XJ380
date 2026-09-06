#include "fm_proto.h"
#include <krlibc.h>
#include <x3api.h>

bool get_file_type(char *name, char *type)
{
    if (name == NULL || type == NULL) return false;

    const char *dot = NULL;
    for (const char *p = name; *p != '\0'; p++)
    {
        if (*p == '.') dot = p;
    }
    if (dot == NULL || dot == name || dot[1] == '\0') return false;

    strcpy(type, dot + 1);
    return true;
}

void cat_path(char *folder_name)
{
    char *p = current_path;

    while (*p)
        p++;

    p--;

    if (*p == '/') { strcat(current_path, folder_name); }
    else
    {
        strcat(current_path, "/");
        strcat(current_path, folder_name);
    }
}

void revert_path(char *path)
{
    record_current_path();

    char *s = path;
    while (*s)
        s++;

    while (*s != '/')
        s--;

    if (s == path) s++;

    *s = '\0';
}

void record_current_path()
{
    if (path_p + 1 == path_r) path_r++;
    if (path_r == 20) path_r = 0;

    strcpy(path_his[path_p], current_path);
    path_p++;

    if (path_p == 20) path_p = 0;

    choosing_index = -1;
}
