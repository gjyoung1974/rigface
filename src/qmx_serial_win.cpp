// The QMX's CAT port on Windows: a COM port, read and written overlapped, so
// that a key-down sent from the key's thread never waits behind a read the
// radio's thread has pending (on a plain handle Windows runs them in turn).
//
// The simulated QMX's port is a named pipe (see CatPort in sim.cpp), which
// opens, reads and writes the same way; only the line settings are a COM
// port's alone.
#ifdef _WIN32
#include "qmx.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include <windows.h>

namespace rigface::qmx {

namespace {

struct Line {
    HANDLE handle = INVALID_HANDLE_VALUE;
    OVERLAPPED rd = {}, wr = {};
    bool reading = false;                  // a ReadFile into `pending` is under way
    char pending[512];

    ~Line()
    {
        if (handle != INVALID_HANDLE_VALUE) {
            CancelIo(handle);
            if (reading) {                 // `pending` must outlast the read
                DWORD got = 0;
                GetOverlappedResult(handle, &rd, &got, TRUE);
            }
            CloseHandle(handle);
        }
        if (rd.hEvent)
            CloseHandle(rd.hEvent);
        if (wr.hEvent)
            CloseHandle(wr.hEvent);
    }
};

// What open_serial() returns is an index into these: the rest of the program
// keeps a port in an int, as the other systems' descriptors are.
std::mutex lines_lock;
std::vector<std::shared_ptr<Line>> lines;

std::shared_ptr<Line> line_of(int fd)
{
    std::lock_guard<std::mutex> g(lines_lock);
    return fd >= 0 && size_t(fd) < lines.size() ? lines[size_t(fd)] : nullptr;
}

std::string error_text(DWORD code)
{
    char text[256] = "";
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, text,
                   sizeof text, nullptr);
    std::string out = text;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '
                            || out.back() == '.'))
        out.pop_back();
    return out.empty() ? "error " + std::to_string(code) : out;
}

}  // namespace

int open_serial(const std::string &tty)
{
    // COM10 and up are only found by their device path, which COM1 to 9 have too
    const std::string path = tty.rfind("\\\\", 0) == 0 ? tty : "\\\\.\\" + tty;
    auto line = std::make_shared<Line>();
    line->handle = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
    if (line->handle == INVALID_HANDLE_VALUE)
        throw IoError(error_text(GetLastError()));
    line->rd.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    line->wr.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (GetFileType(line->handle) == FILE_TYPE_CHAR) {
        DCB dcb = {};
        dcb.DCBlength = sizeof dcb;
        if (!GetCommState(line->handle, &dcb))
            throw IoError(tty + " is not a serial port");
        dcb.BaudRate = CBR_115200;         // USB: the radio takes any
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE;
        dcb.fParity = FALSE;
        dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = dcb.fDsrSensitivity = FALSE;
        dcb.fOutX = dcb.fInX = dcb.fNull = dcb.fErrorChar = FALSE;
        dcb.fAbortOnError = FALSE;
        // The QMX can be set to key or PTT from DTR; never hold it asserted.
        dcb.fDtrControl = DTR_CONTROL_DISABLE;
        dcb.fRtsControl = RTS_CONTROL_DISABLE;
        if (!SetCommState(line->handle, &dcb))
            throw IoError(tty + " is not a serial port");
        // a read ends as soon as there is anything, or with nothing after a second
        COMMTIMEOUTS t = {MAXDWORD, MAXDWORD, 1000, 0, 500};
        SetCommTimeouts(line->handle, &t);
        PurgeComm(line->handle, PURGE_RXCLEAR | PURGE_TXCLEAR);
    }
    std::lock_guard<std::mutex> g(lines_lock);
    for (size_t i = 0; i < lines.size(); ++i)
        if (!lines[i]) {
            lines[i] = line;
            return int(i);
        }
    lines.push_back(line);
    return int(lines.size() - 1);
}

size_t serial_read(int fd, char *buf, size_t len, double timeout)
{
    const std::shared_ptr<Line> line = line_of(fd);
    if (!line)
        throw IoError("serial port closed");
    if (!line->reading) {
        ResetEvent(line->rd.hEvent);
        if (!ReadFile(line->handle, line->pending, DWORD(std::min(len, sizeof line->pending)), nullptr,
                      &line->rd)
            && GetLastError() != ERROR_IO_PENDING)
            throw IoError(error_text(GetLastError()));
        line->reading = true;
    }
    const DWORD ms = timeout > 0 ? DWORD(timeout * 1000.0 + 0.999) : 0;
    if (WaitForSingleObject(line->rd.hEvent, ms) != WAIT_OBJECT_0)
        return 0;
    line->reading = false;
    DWORD got = 0;
    if (!GetOverlappedResult(line->handle, &line->rd, &got, FALSE))
        throw IoError(error_text(GetLastError()));
    std::memcpy(buf, line->pending, got);
    return got;                            // 0: the port's own time ran out
}

void serial_write(int fd, const char *data, size_t len)
{
    const std::shared_ptr<Line> line = line_of(fd);
    if (!line)
        throw IoError("serial port closed");
    ResetEvent(line->wr.hEvent);
    DWORD sent = 0;
    if (!WriteFile(line->handle, data, DWORD(len), nullptr, &line->wr)
        && GetLastError() != ERROR_IO_PENDING)
        throw IoError(error_text(GetLastError()));
    if (!GetOverlappedResult(line->handle, &line->wr, &sent, TRUE))
        throw IoError(error_text(GetLastError()));
}

void serial_close(int fd)
{
    std::shared_ptr<Line> line;
    std::lock_guard<std::mutex> g(lines_lock);
    if (fd >= 0 && size_t(fd) < lines.size())
        line.swap(lines[size_t(fd)]);
}

}  // namespace rigface::qmx
#endif
