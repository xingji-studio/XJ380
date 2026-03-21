#pragma once

#define IPC_MSG_TYPE_NONE     0
#define IPC_MSG_TYPE_EXIT     1 // process exit
#define IPC_MSG_TYPE_KEYBOARD 2 // keyboard input
#define IPC_MSG_TYPE_MOUSE    3 // mouse input
#define IPC_MSG_TYPE_TIMER    4 // timer tick
#define IPC_MSG_TYPE_EPID     5 // child exit
#define IPC_MSG_TYPE_EXEC     6 // execve notification

#include "krlibc.h"
#include "lock_queue.h"
#include "task/pcb.h"

typedef struct ipc_message *ipc_message_t;
typedef struct ipc_packet ipc_packet_t;

struct ipc_message {
    int     pid;
    uint8_t type;
    uint8_t data[64];
    size_t  index;
};

struct ipc_packet {
    int     pid;
    uint8_t type;
    uint8_t reserved[3];
    uint8_t data[64];
};

void ipc_send(pcb_t process, ipc_message_t message);
bool ipc_init_channel(pcb_t process);
void ipc_shutdown_channel(pcb_t process);
int  ipc_open_fd(pcb_t process);
ipc_message_t ipc_recv(uint8_t type);
ipc_message_t ipc_recv_wait(uint8_t type);
ipc_message_t ipc_recv_wait2(uint8_t type0, uint8_t type1);
void ipc_free_type(uint8_t type);
