#pragma once

// Producer-side capture is bounded and never allocates, waits, logs or calls
// VFS. It is usable before the heap, scheduler and filesystem exist.
void serial_log_append(const char *data, __SIZE_TYPE__ length);

// Start once after root/devfs/tmpfs and all CPU queues have been initialized.
bool serial_log_start();

// XAPI-only synchronous append. Requires preemptible task context and an
// active kernel operation scope for the lifetime of the file mutex.
bool serial_log_write_now(const char *data, __SIZE_TYPE__ length);
