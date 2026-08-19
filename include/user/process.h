#pragma once

#include <task/pcb.h>

void create_user_thread_from_file(char *path, pcb_t process);
int  create_user_process_from_file(char *path, pcb_t process, char *argv[]);
