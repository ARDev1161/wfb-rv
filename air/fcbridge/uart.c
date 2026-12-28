// UART setup: raw 8N1, standard or arbitrary baud rate (CRSF uses 420000, not a Bxxx constant).
// Kept in its own file: <asm/termbits.h> (termios2) clashes with <termios.h>.
#include <asm/ioctls.h>
#include <asm/termbits.h>
#include <fcntl.h>
#include <unistd.h>

#include "uart.h"

int ioctl(int fd, unsigned long req, ...);

int uart_open(const char *path, int baud) {
	int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (fd < 0) return -1;
	struct termios2 t;
	if (ioctl(fd, TCGETS2, &t) < 0) { close(fd); return -1; }
	t.c_iflag = 0;                       // raw: no break/parity/flow/CR-LF processing
	t.c_oflag = 0;
	t.c_lflag = 0;
	t.c_cflag &= ~(CSIZE | PARENB | CSTOPB | CRTSCTS | CBAUD | (CBAUD << IBSHIFT));
	t.c_cflag |= CS8 | CREAD | CLOCAL | BOTHER | (BOTHER << IBSHIFT);
	t.c_ispeed = t.c_ospeed = (speed_t)baud;
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;
	if (ioctl(fd, TCSETS2, &t) < 0) { close(fd); return -1; }
	return fd;
}

int uart_actual_baud(int fd) {
	struct termios2 t;
	if (ioctl(fd, TCGETS2, &t) < 0) return -1;
	return (int)t.c_ospeed;
}
