#pragma once

// Producer-side capture is bounded and never allocates, waits, logs or calls
// VFS. It is usable before the heap, scheduler and filesystem exist.
void serial_log_append(const char *data, __SIZE_TYPE__ length);

// Start once after root/devfs/tmpfs and all CPU queues have been initialized.
// Only the permanent worker performs filesystem operations.
bool serial_log_start();
