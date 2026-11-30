#pragma once

// Included by cm_settings.cpp after its control helpers: wallpaper actions must
// preserve other edited fields while replacing the corresponding path buffer.
static const int CM_WALLPAPER_BROWSE_BASE = 1300000;

static bool cm_wallpaper_input(CmSettingItem *item)
{
    return item->type == CM_ITEM_INPUT && item->fields[3] != NULL &&
           (strcmp(item->fields[3], "edit_background") == 0 ||
            strcmp(item->fields[3], "edit_ctrlmenu_background") == 0);
}

static void cm_apply_wallpaper(bool control_center, const char *path)
{
    char selected_path[256];
    strncpy(selected_path, path, sizeof(selected_path) - 1);
    selected_path[sizeof(selected_path) - 1] = '\0';
    // Clear first so a live input cannot overwrite the newly selected path on redraw.
    cm_clear_controls();
    const char *key = control_center ? "@ctrlmenu_background" : "@background";
    for (int i = 0; i < g_item_count; i++)
    {
        CmSettingItem *item = &g_items[i];
        if (item->type != CM_ITEM_INPUT || item->fields[1] == NULL || strcmp(item->fields[1], key) != 0)
            continue;
        strncpy(item->input_buffer, selected_path, sizeof(item->input_buffer) - 1);
        item->input_buffer[sizeof(item->input_buffer) - 1] = '\0';
        item->input_initialized = true;
        item->input_reset = true;
    }
    if (control_center) set_ctrlmenu_background_file_path(selected_path);
    else set_background_file_path(selected_path);
}

static bool cm_handle_wallpaper_browse(UINT64 id)
{
    if (id < CM_WALLPAPER_BROWSE_BASE || id >= CM_WALLPAPER_BROWSE_BASE + CM_MAX_ITEMS) return false;
    int index = (int)(id - CM_WALLPAPER_BROWSE_BASE);
    if (index >= g_item_count || !cm_wallpaper_input(&g_items[index])) return false;

    CmSettingItem *item = &g_items[index];
    if (item->input_id != 0) xapi_GetTextInputBox(item->input_id, item->input_buffer);
    char path[256] = {0};
    UINT64 result = xapi_FileDialog(XAPI_FILE_DIALOG_OPEN,
                                   cm_text((char *)"tr:ctrlmenu.settings.choose_wallpaper"), item->input_buffer,
                                   path, sizeof(path));
    if ((INT64)result >= 0 && path[0] != '\0')
    {
        cm_apply_wallpaper(strcmp(item->fields[3], "edit_ctrlmenu_background") == 0, path);
    }
    return true;
}

static bool cm_run_appearance_action(const char *action)
{
    if (action == NULL) return false;
    static const struct
    {
        const char *action;
        const char *path;
        bool        control_center;
    } choices[] = {
        {"wallpaper_1", "/system/resources/image/background.png", false},
        {"wallpaper_2", "/system/resources/image/background2.png", false},
        {"wallpaper_3", "/system/resources/image/background3.png", false},
        {"wallpaper_default", "/system/resources/image/background2.png", false},
        {"ctrl_wallpaper_1", "/system/resources/image/background.png", true},
        {"ctrl_wallpaper_2", "/system/resources/image/background2.png", true},
        {"ctrl_wallpaper_3", "/system/resources/image/background3.png", true},
        {"ctrl_wallpaper_default", "/system/resources/image/background3.png", true},
    };
    for (unsigned int i = 0; i < sizeof(choices) / sizeof(choices[0]); i++)
    {
        if (strcmp(action, choices[i].action) != 0) continue;
        cm_apply_wallpaper(choices[i].control_center, choices[i].path);
        return true;
    }
    return false;
}
