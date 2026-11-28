// The QMX's CAT port where serial ports are device nodes (Linux, macOS).
#include "qmx.h"

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace rigface::qmx {

int open_serial(const std::string &tty)
{
    int fd = ::open(tty.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0)
        throw IoError(std::strerror(errno));
    termios a;
    bool ok = tcgetattr(fd, &a) == 0;
    if (ok) {
        a.c_iflag = a.c_oflag = a.c_lflag = 0;                 // raw, no echo
        a.c_cflag = (a.c_cflag & ~(CSIZE | PARENB | HUPCL)) | CS8 | CLOCAL | CREAD;
        a.c_cc[VMIN] = a.c_cc[VTIME] = 0;
        ok = tcsetattr(fd, TCSANOW, &a) == 0;
    }
    if (!ok) {
        ::close(fd);
        throw IoError(tty + " is not a serial port");
    }
    // The QMX can be set to key or PTT from DTR; never hold it asserted.
    int lines = TIOCM_DTR | TIOCM_RTS;
    ioctl(fd, TIOCMBIC, &lines);
    return fd;
}

}  // namespace rigface::qmx
