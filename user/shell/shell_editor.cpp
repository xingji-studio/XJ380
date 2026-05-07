#include "st_proto.h"

// 文本编辑器全局变量
char editor_buffer[8192];
int  editor_cursor  = 0;
bool editor_running = false;

char *editor_read_file(char *filename)
{
    char full_path[512];

    if (filename[0] == '/') { strcpy(full_path, filename); }
    else
    {
        strcpy(full_path, current_path);
        if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
        strcat(full_path, filename);
    }

    int ret = xapi_ReadFile(full_path, editor_buffer, sizeof(editor_buffer) - 1, 0);
    if (ret < 0)
    {
        editor_buffer[0] = '\0';
    }
    else
    {
        editor_buffer[ret] = '\0';
    }

    editor_cursor = 0;
    return editor_buffer;
}

void editor_save_file(char *filename, char *content)
{
    char full_path[512];

    if (filename[0] == '/') { strcpy(full_path, filename); }
    else
    {
        strcpy(full_path, current_path);
        if (full_path[strlen(full_path) - 1] != '/') strcat(full_path, "/");
        strcat(full_path, filename);
    }

    int ret = xapi_WriteFile(full_path, content, strlen(content), 0);
    if (ret < 0)
    {
        char error_msg[256];
        snprintf(error_msg, sizeof(error_msg), "编辑器: 无法保存文件 '%s'", filename);
        print_to_console(error_msg);
    }
    else
    {
        char success_msg[256];
        snprintf(success_msg, sizeof(success_msg), "编辑器: 文件 '%s' 已保存 (%d 字节)", filename, strlen(content));
        print_to_console(success_msg);
    }
}

void editor_display_help()
{
    print_to_console("=== 文本编辑器命令 ===");
    print_to_console("i [文本]    - 在当前位置插入文本");
    print_to_console("d [行号]    - 删除指定行 (不指定则删除当前行)");
    print_to_console("l           - 显示所有行");
    print_to_console("l [起始]-[结束] - 显示指定范围的行");
    print_to_console("s /旧文本/新文本 - 替换文本");
    print_to_console("g [行号]    - 跳转到指定行");
    print_to_console("c           - 清空缓冲区");
    print_to_console("w           - 保存文件");
    print_to_console("q           - 退出编辑器");
    print_to_console("h           - 显示此帮助");
    print_to_console("=====================");
}

char *editor_get_line(int line_num, char *buffer, int buffer_size)
{
    static char line_buf[256];
    char       *start        = buffer;
    int         current_line = 1;

    while (*start && current_line < line_num)
    {
        if (*start == '\n') { current_line++; }
        start++;
    }

    if (current_line < line_num) { return NULL; }

    int i = 0;
    while (*start && *start != '\n' && i < buffer_size - 1)
    {
        line_buf[i++] = *start++;
    }
    line_buf[i] = '\0';

    return line_buf;
}

int editor_count_lines(char *buffer)
{
    int   lines = 1;
    char *ptr   = buffer;

    while (*ptr)
    {
        if (*ptr == '\n') { lines++; }
        ptr++;
    }

    return lines;
}


void text_editor(char *filename)
{
    if (filename == NULL || *filename == '\0')
    {
        print_to_console_zh("编辑器: 缺少文件名");
        print_to_console_zh("用法: edit 文件名");
        return;
    }

    char *content     = editor_read_file(filename);
    int   total_lines = editor_count_lines(content);

    char welcome_msg[256];
    snprintf(welcome_msg, sizeof(welcome_msg), "文本编辑器 - 编辑: %s (%d 行, %d 字节)", filename, total_lines,
             strlen(content));
    print_to_console_zh(welcome_msg);
    print_to_console_zh("输入 'h' 查看帮助命令");

    editor_running = true;
    char edit_cmd[256];
    char edit_args[256];

    while (editor_running)
    {
        char prompt[32];
        int  current_line = editor_count_lines(editor_buffer) - editor_count_lines(editor_buffer + editor_cursor) + 1;
        snprintf(prompt, sizeof(prompt), "EDIT[%d]:", current_line);
        xapi_DrawSWText(handle, 8, cur_y, prompt, TERMINAL_TEXT_COLOR);

        p_inbuf = 0;
        while (p_inbuf == 0) {
            __asm__ __volatile__("pause");
        }
        input_buf[p_inbuf] = '\0';
        strcpy(edit_cmd, input_buf);

        char  command = edit_cmd[0];
        char *args    = edit_cmd + 1;
        while (*args == ' ')
            args++;

        switch (command)
        {
        case 'i':
            if (strlen(args) > 0)
            {
                int len = strlen(args);
                if (strlen(editor_buffer) + len < sizeof(editor_buffer) - 1)
                {
                    memmove(editor_buffer + editor_cursor + len, editor_buffer + editor_cursor,
                            strlen(editor_buffer + editor_cursor) + 1);
                    memcpy(editor_buffer + editor_cursor, args, len);
                    editor_cursor += len;

                    char msg[64];
                    snprintf(msg, sizeof(msg), "已插入 %d 字符", len);
                    print_to_console_zh(msg);
                }
                else
                {
                    print_to_console_zh("错误: 缓冲区已满");
                }
            }
            break;

        case 'l':
            if (strlen(args) == 0)
            {
                char *line_start = editor_buffer;
                int   line_num   = 1;

                while (*line_start)
                {
                    char  line_display[300];
                    char *line_end = strchr(line_start, '\n');
                    int   line_len = line_end ? (line_end - line_start) : strlen(line_start);

                    if (line_len > 250) line_len = 250;
                    strncpy(line_display, line_start, line_len);
                    line_display[line_len] = '\0';

                    char line_num_str[16];
                    snprintf(line_num_str, sizeof(line_num_str), "%3d: ", line_num);

                    char full_line[320];
                    strcpy(full_line, line_num_str);
                    strcat(full_line, line_display);
                    print_to_console(full_line);

                    if (line_end) { line_start = line_end + 1; }
                    else { break; }
                    line_num++;
                }
            }
            break;

        case 'd':
            {
                char *line_start = editor_buffer;
                char *line_end   = strchr(editor_buffer, '\n');
                if (line_end)
                {
                    int line_len = line_end - editor_buffer;
                    memmove(editor_buffer, line_end + 1, strlen(line_end + 1) + 1);
                    editor_cursor = 0;
                    print_to_console_zh("已删除当前行");
                }
                else
                {
                    editor_buffer[0] = '\0';
                    editor_cursor    = 0;
                    print_to_console_zh("已删除当前行");
                }
            }
            break;

        case 's':
            {
                char *old_text = args;
                char *new_text = NULL;

                if (*old_text == '/')
                {
                    old_text++;
                    new_text = strchr(old_text, '/');
                    if (new_text)
                    {
                        *new_text = '\0';
                        new_text++;
                        char *end = strchr(new_text, '/');
                        if (end) *end = '\0';
                    }
                }

                if (old_text && new_text)
                {
                    char *pos = strstr(editor_buffer, old_text);
                    if (pos)
                    {
                        int old_len = strlen(old_text);
                        int new_len = strlen(new_text);

                        if (strlen(editor_buffer) + new_len - old_len < sizeof(editor_buffer) - 1)
                        {
                            memmove(pos + new_len, pos + old_len, strlen(pos + old_len) + 1);
                            memcpy(pos, new_text, new_len);
                            print_to_console_zh("已替换文本");
                        }
                        else
                        {
                            print_to_console_zh("错误: 替换后缓冲区会溢出");
                        }
                    }
                    else
                    {
                        print_to_console_zh("未找到匹配的文本");
                    }
                }
                else
                {
                    print_to_console_zh("用法: s /旧文本/新文本/");
                }
            }
            break;

        case 'c':
            editor_buffer[0] = '\0';
            editor_cursor    = 0;
            print_to_console_zh("缓冲区已清空");
            break;

        case 'w':
            editor_save_file(filename, editor_buffer);
            break;

        case 'q':
            editor_running = false;
            print_to_console_zh("退出编辑器");
            break;

        case 'h':
            editor_display_help();
            break;

        default:
            print_to_console_zh("未知命令。输入 'h' 查看帮助。");
            break;
        }
    }
}