#include <string.h>
#include <x3api.h>

static HDLE   g_window;
static UINT64 g_width;
static UINT64 g_height;
static bool   g_running    = true;
static bool   g_fullscreen = true;
static bool   g_nomons;
static bool   g_respawn;
static bool   g_fast;
static int    g_skill         = 3;
static int    g_episode       = 1;
static int    g_map           = 1;
static char   g_status[128]   = "";
static char   g_wad_path[256] = "/system/resources/doom/freedoom1.wad";
static char   g_extra_args[256];
static UINT64 g_wad_input;
static UINT64 g_extra_input;

static const UINT64 ID_START        = 1001;
static const UINT64 ID_FULLSCREEN   = 1002;
static const UINT64 ID_NOMONS       = 1003;
static const UINT64 ID_RESPAWN      = 1004;
static const UINT64 ID_FAST         = 1005;
static const UINT64 ID_SKILL_DOWN   = 1006;
static const UINT64 ID_SKILL_UP     = 1007;
static const UINT64 ID_EPISODE_DOWN = 1008;
static const UINT64 ID_EPISODE_UP   = 1009;
static const UINT64 ID_MAP_DOWN     = 1010;
static const UINT64 ID_MAP_UP       = 1011;

static void save_text_inputs()
{
    if (g_wad_input != 0)
    {
        xapi_GetTextInputBox(g_wad_input, g_wad_path);
        xapi_DeleteTextInputBox(g_wad_input);
        g_wad_input = 0;
    }
    if (g_extra_input != 0)
    {
        xapi_GetTextInputBox(g_extra_input, g_extra_args);
        xapi_DeleteTextInputBox(g_extra_input);
        g_extra_input = 0;
    }
}

static void restore_text_inputs()
{
    g_wad_input   = xapi_PutTextInputBox(g_window, 24, 101, 640, g_wad_path);
    g_extra_input = xapi_PutTextInputBox(g_window, 24, 162, 640, g_extra_args);
}

static void set_status(const char *text)
{
    strncpy(g_status, text, sizeof(g_status) - 1);
    g_status[sizeof(g_status) - 1] = '\0';
}

static void draw_launcher()
{
    save_text_inputs();
    xapi_DrawRect(g_window, 0, 0, (UINT32)g_width - 1, (UINT32)g_height - 1, 0x101820ff, true);
    xapi_DrawRect(g_window, 0, 0, (UINT32)g_width - 1, 60, 0x274c77ff, true);
    xapi_DrawSWText(g_window, 24, 20, (char *)"DOOM / FREEDOOM", 0xffffffff);
    xapi_DrawSWText(g_window, 24, 80, (char *)"IWAD", 0xaed9ffff);
    xapi_DrawSWText(g_window, 24, 141, (char *)"Extra arguments", 0xaed9ffff);
    xapi_DrawSWText(g_window, 24, 220, (char *)"Skill", 0xaed9ffff);
    xapi_DrawSWText(g_window, 24, 250,
                    (char *)(g_skill == 1   ? "I'm Too Young To Die"
                             : g_skill == 2 ? "Hey, Not Too Rough"
                             : g_skill == 3 ? "Hurt Me Plenty"
                             : g_skill == 4 ? "Ultra-Violence"
                                            : "Nightmare!"),
                    0xffffffff);
    xapi_DrawSWText(g_window, 260, 220, (char *)"Episode", 0xaed9ffff);
    char episode_text[24];
    snprintf(episode_text, sizeof(episode_text), "Episode %d", g_episode);
    xapi_DrawSWText(g_window, 260, 250, episode_text, 0xffffffff);
    xapi_DrawSWText(g_window, 470, 220, (char *)"Map", 0xaed9ffff);
    char map_text[24];
    snprintf(map_text, sizeof(map_text), "E%dM%d", g_episode, g_map);
    xapi_DrawSWText(g_window, 470, 250, map_text, 0xffffffff);
    xapi_DrawSWText(g_window, 24, 300, (char *)"Options", 0xaed9ffff);
    xapi_DrawSWText(g_window, 24, 330, (char *)(g_fullscreen ? "Fullscreen: On" : "Fullscreen: Off"), 0xffffffff);
    xapi_DrawSWText(g_window, 24, 360, (char *)(g_nomons ? "Monsters: Off" : "Monsters: On"), 0xffffffff);
    xapi_DrawSWText(g_window, 24, 390, (char *)(g_respawn ? "Respawn: On" : "Respawn: Off"), 0xffffffff);
    xapi_DrawSWText(g_window, 24, 420, (char *)(g_fast ? "Fast monsters: On" : "Fast monsters: Off"), 0xffffffff);
    xapi_DrawSWText(g_window, 24, (UINT32)g_height - 24, g_status, 0xffd27dff);

    xapi_DeleteButton(g_window, ID_START);
    xapi_DeleteButton(g_window, ID_FULLSCREEN);
    xapi_DeleteButton(g_window, ID_NOMONS);
    xapi_DeleteButton(g_window, ID_RESPAWN);
    xapi_DeleteButton(g_window, ID_FAST);
    xapi_DeleteButton(g_window, ID_SKILL_DOWN);
    xapi_DeleteButton(g_window, ID_SKILL_UP);
    xapi_DeleteButton(g_window, ID_EPISODE_DOWN);
    xapi_DeleteButton(g_window, ID_EPISODE_UP);
    xapi_DeleteButton(g_window, ID_MAP_DOWN);
    xapi_DeleteButton(g_window, ID_MAP_UP);

    xapi_Button(g_window, ID_START, (UINT64)g_width - 160, (UINT64)g_height - 80, (char *)"Start DOOM");
    xapi_Button(g_window, ID_FULLSCREEN, 410, 318, (char *)"Toggle fullscreen");
    xapi_Button(g_window, ID_NOMONS, 410, 348, (char *)"Toggle monsters");
    xapi_Button(g_window, ID_RESPAWN, 410, 378, (char *)"Toggle respawn");
    xapi_Button(g_window, ID_FAST, 410, 408, (char *)"Toggle fast");
    xapi_ButtonEmp(g_window, ID_SKILL_DOWN, 185, 245, (char *)"-");
    xapi_Button(g_window, ID_SKILL_UP, 225, 245, (char *)"+");
    xapi_ButtonEmp(g_window, ID_EPISODE_DOWN, 385, 245, (char *)"-");
    xapi_Button(g_window, ID_EPISODE_UP, 425, 245, (char *)"+");
    xapi_ButtonEmp(g_window, ID_MAP_DOWN, 575, 245, (char *)"-");
    xapi_Button(g_window, ID_MAP_UP, 615, 245, (char *)"+");
    restore_text_inputs();
    xapi_RefreshWindow(g_window);
}

static void start_doom()
{
    char *argv[24];
    int   argc   = 0;
    argv[argc++] = (char *)"/apps/builtin/doom.elf";
    argv[argc++] = (char *)"-iwad";
    xapi_GetTextInputBox(g_wad_input, g_wad_path);
    if (g_wad_path[0] == '\0')
    {
        set_status("An IWAD path is required");
        draw_launcher();
        return;
    }
    argv[argc++] = g_wad_path;
    argv[argc++] = (char *)"-skill";
    char skill[4];
    snprintf(skill, sizeof(skill), "%d", g_skill);
    argv[argc++] = skill;
    argv[argc++] = (char *)"-warp";
    char episode[4];
    char map[4];
    snprintf(episode, sizeof(episode), "%d", g_episode);
    snprintf(map, sizeof(map), "%d", g_map);
    argv[argc++] = episode;
    argv[argc++] = map;
    if (g_nomons) argv[argc++] = (char *)"-nomonsters";
    if (g_respawn) argv[argc++] = (char *)"-respawn";
    if (g_fast) argv[argc++] = (char *)"-fast";
    if (!g_fullscreen) argv[argc++] = (char *)"-windowed";

    xapi_GetTextInputBox(g_extra_input, g_extra_args);
    char extra_args[sizeof(g_extra_args)];
    strncpy(extra_args, g_extra_args, sizeof(extra_args) - 1);
    extra_args[sizeof(extra_args) - 1] = '\0';
    for (char *cursor = extra_args; *cursor != '\0' && argc < 23;)
    {
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        if (*cursor == '\0') break;
        argv[argc++] = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t')
            ++cursor;
        if (*cursor != '\0') *cursor++ = '\0';
    }
    argv[argc] = NULL;

    if (xapi_RunArgs(argv[0], argv) > 0)
    {
        xapi_CloseWindow(g_window);
        g_running = false;
    }
    else
    {
        set_status("Unable to start DOOM");
        draw_launcher();
    }
}

static void launcher_message(UINT64 type, UINT64 h_data, UINT64 l_data)
{
    (void)l_data;
    if (type == MSG_CRL)
    {
        switch (h_data)
        {
        case ID_START: start_doom(); break;
        case ID_FULLSCREEN:
            g_fullscreen = !g_fullscreen;
            draw_launcher();
            break;
        case ID_NOMONS:
            g_nomons = !g_nomons;
            draw_launcher();
            break;
        case ID_RESPAWN:
            g_respawn = !g_respawn;
            draw_launcher();
            break;
        case ID_FAST:
            g_fast = !g_fast;
            draw_launcher();
            break;
        case ID_SKILL_DOWN:
            if (g_skill > 1) --g_skill;
            draw_launcher();
            break;
        case ID_SKILL_UP:
            if (g_skill < 5) ++g_skill;
            draw_launcher();
            break;
        case ID_EPISODE_DOWN:
            if (g_episode > 1) --g_episode;
            if (g_map > 9) g_map = 9;
            draw_launcher();
            break;
        case ID_EPISODE_UP:
            if (g_episode < 4) ++g_episode;
            if (g_map > 9) g_map = 1;
            draw_launcher();
            break;
        case ID_MAP_DOWN:
            if (g_map > 1) --g_map;
            draw_launcher();
            break;
        case ID_MAP_UP:
            if (g_map < 9) ++g_map;
            draw_launcher();
            break;
        default: break;
        }
    }
    else if (type == MSG_KEYDOWN && l_data == XKEY_ESC)
    {
        xapi_CloseWindow(g_window);
        g_running = false;
    }
}

static int doom_launcher_main_impl(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;
    (void)envp;
    set_status("Select options, then start DOOM");

    XWINDOW window;
    window.width  = 720;
    window.height = 520;
    window.title  = (char *)"DOOM Launcher";
    window.sets   = XWIN_NORMAL;
    xapi_CreateWindow(&g_window, &window);
    xapi_GetWindowSize(g_window, &g_width, &g_height);
    SetMsgPrcor(g_window, launcher_message);
    draw_launcher();

    while (g_running)
        xapi_Sleep(16);
    return 0;
}

extern "C" int doom_launcher_main_cpp(int argc, char **argv, char **envp) asm("_Z4mainiPPcS0_");
extern "C" int doom_launcher_main_cpp(int argc, char **argv, char **envp)
{
    return doom_launcher_main_impl(argc, argv, envp);
}
