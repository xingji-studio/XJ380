#include <x3api.h>

HDLE handle;

char file_path[256] = "/";

int main(int argc, char *argv[], char *envp[])
{
    (void)envp;

    if (argc == 1)
    {
        strcpy(file_path, argv[0]);
    }
    else 
    {
        return -1;
    }

    UINT32 width = 0;
    UINT32 height = 0;
    xapi_GetPicSize(&width, &height, file_path);

    if (!width || !height) return -1;

    XWINDOW Winfo;
    Winfo.title  = (char *)"图片查看器";
    Winfo.width  = width;
    Winfo.height = height;
    Winfo.sets   = XWIN_NORMAL;
    xapi_CreateWindow(&handle, &Winfo);
    xapi_SetIcon(handle, "/system/icon/picviewer.png");

    xapi_DrawPicture(handle, 0, 0, width, height, file_path);

    return 0;
}