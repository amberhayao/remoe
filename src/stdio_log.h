#pragma once
#include <Windows.h>
#include <cstdio>
#include <cstdint>
#include <fcntl.h>
#include <io.h>

namespace remoe {
// Takes ownership of handle on every path. Works for both console workers and
// SCM processes whose initial CRT standard descriptors may be -2.
inline bool redirect_standard_streams_to_log(HANDLE handle) {
    FILE* ignored = nullptr;
    if ((_fileno(stdout) < 0 && freopen_s(&ignored, "NUL", "w", stdout) != 0) ||
        (_fileno(stderr) < 0 && freopen_s(&ignored, "NUL", "w", stderr) != 0)) {
        CloseHandle(handle);
        return false;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_WRONLY | _O_TEXT | _O_APPEND);
    if (fd == -1) { CloseHandle(handle); return false; }
    const bool redirected = _dup2(fd, _fileno(stdout)) == 0 && _dup2(fd, _fileno(stderr)) == 0;
    _close(fd);
    if (!redirected) return false;
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    return true;
}
} // namespace remoe
