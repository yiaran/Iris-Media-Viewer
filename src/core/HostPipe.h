#pragma once

#ifdef _WIN32
#include <windows.h>
#include <string>

namespace iris::ipc {

constexpr DWORD kMaxRequest = 256 * 1024;

// High-resolution clock shared across processes. Unlike GetTickCount64, a short warm
// launch no longer rounds down to zero for a whole scheduler tick.
inline ULONGLONG preciseTickMs() {
    LARGE_INTEGER value{}, frequency{};
    if (!QueryPerformanceCounter(&value) || !QueryPerformanceFrequency(&frequency) || !frequency.QuadPart)
        return GetTickCount64();
    return (value.QuadPart / frequency.QuadPart) * 1000ULL +
           (value.QuadPart % frequency.QuadPart) * 1000ULL / frequency.QuadPart;
}

// Drain canceled I/O before returning. The kernel can still use the caller's
// OVERLAPPED and buffer until the completion notification has arrived.
inline bool complete(HANDLE pipe, OVERLAPPED& io, DWORD& bytes, DWORD timeout, HANDLE stop = nullptr) {
    const HANDLE events[]{io.hEvent, stop};
    if (WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, timeout) == WAIT_OBJECT_0)
        return GetOverlappedResult(pipe, &io, &bytes, FALSE) != FALSE;
    CancelIoEx(pipe, &io);
    GetOverlappedResult(pipe, &io, &bytes, TRUE);
    return false;
}

inline bool send(HANDLE pipe, HANDLE event, const std::string& bytes, DWORD timeout, HANDLE stop = nullptr) {
    if (bytes.empty() || bytes.size() > kMaxRequest) return false;
    ResetEvent(event);
    OVERLAPPED io{};
    io.hEvent = event;
    DWORD sent = 0;
    if (!WriteFile(pipe, bytes.data(), static_cast<DWORD>(bytes.size()), &sent, &io)) {
        if (GetLastError() != ERROR_IO_PENDING || !complete(pipe, io, sent, timeout, stop)) return false;
    }
    return sent == bytes.size();
}

inline bool readLine(HANDLE pipe, HANDLE event, std::string& line, DWORD limit, DWORD timeout, HANDLE stop = nullptr) {
    const ULONGLONG deadline = GetTickCount64() + timeout;
    line.clear();
    while (line.size() < limit) {
        const auto now = GetTickCount64();
        if (now >= deadline || (stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0)) return false;
        char chunk[4096];
        ResetEvent(event);
        OVERLAPPED io{};
        io.hEvent = event;
        DWORD bytes = 0;
        if (!ReadFile(pipe, chunk, sizeof(chunk), &bytes, &io)) {
            if (GetLastError() != ERROR_IO_PENDING ||
                !complete(pipe, io, bytes, static_cast<DWORD>(deadline - now), stop)) return false;
        }
        if (!bytes || line.size() + bytes > limit) return false;
        const auto offset = line.size();
        line.append(chunk, bytes);
        const auto newline = line.find('\n', offset);
        if (newline != std::string::npos) {
            if (newline + 1 != line.size()) return false;
            line.pop_back();
            return true;
        }
    }
    return false;
}

} // namespace iris::ipc
#endif
