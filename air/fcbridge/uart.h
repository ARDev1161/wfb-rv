#pragma once
// Open a UART raw 8N1 at any baud rate (termios2 / BOTHER); non-blocking. -1 on error.
int uart_open(const char *path, int baud);
// Baud rate the driver reports back after setup (-1 on error).
int uart_actual_baud(int fd);
