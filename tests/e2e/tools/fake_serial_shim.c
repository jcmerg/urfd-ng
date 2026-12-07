// fake_serial_shim -- LD_PRELOAD for tcd against fake_ambe.py: a pty has no modem
// lines or serial driver, so the ioctls tcd uses on a real FTDI port fail there.
// For those requests this answers success (CTS reported as set) when the real
// call fails; everything else goes through unchanged.
//   gcc -shared -fPIC -O2 fake_serial_shim.c -o fake_serial_shim.so -ldl
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <termios.h>

int ioctl(int fd, unsigned long request, ...)
{
	static int (*real)(int, unsigned long, ...);
	if (!real)
		real = (int (*)(int, unsigned long, ...))dlsym(RTLD_NEXT, "ioctl");
	va_list ap;
	va_start(ap, request);
	void *arg = va_arg(ap, void *);
	va_end(ap);
	// a pty keeps its tty while the master is open, so TIOCEXCL would outlive tcd's
	// close (on a real port the last close clears it): leave it out, flock still guards
	if (request == TIOCEXCL)
		return 0;
	int r = real(fd, request, arg);
	if (r < 0 && (errno == ENOTTY || errno == EINVAL))
	{
		switch (request)
		{
		case TIOCMGET:
			if (arg) *(int *)arg = TIOCM_CTS | TIOCM_DSR | TIOCM_CAR | TIOCM_RTS | TIOCM_DTR;
			return 0;
		case TIOCMBIS: case TIOCMBIC: case TIOCMSET: case TIOCGSERIAL: case TIOCSSERIAL:
			return 0;
		}
	}
	return r;
}
