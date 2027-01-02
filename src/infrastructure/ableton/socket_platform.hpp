#pragma once

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstddef>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace sunny::infrastructure::net {
#ifdef _WIN32
using Socket = SOCKET;
using Length = int;
inline constexpr Socket invalid = INVALID_SOCKET;
inline constexpr int send_flags = 0;
inline constexpr int shutdown_both = SD_BOTH;
inline constexpr int timed_out = WSAETIMEDOUT;
inline bool ready() noexcept {
    struct Runtime {
        WSADATA data{};
        const bool initialized = ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
        ~Runtime() {
            if (initialized) ::WSACleanup();
        }
    };
    static Runtime runtime;
    return runtime.initialized;
}
inline Socket open(int family) noexcept {
    if (!ready()) return invalid;
    return ::WSASocketW(family,
                        SOCK_STREAM,
                        IPPROTO_TCP,
                        nullptr,
                        0,
                        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}
inline void close(Socket socket) noexcept {
    ::closesocket(socket);
}
inline bool nonblocking(Socket socket) noexcept {
    u_long enabled = 1;
    return ::ioctlsocket(socket, FIONBIO, &enabled) == 0;
}
inline bool interrupted() noexcept {
    return ::WSAGetLastError() == WSAEINTR;
}
inline bool would_block() noexcept {
    return ::WSAGetLastError() == WSAEWOULDBLOCK;
}
inline bool connecting() noexcept {
    return would_block() || ::WSAGetLastError() == WSAEINPROGRESS;
}
inline int poll(pollfd* item, int ms) noexcept {
    return ::WSAPoll(item, 1, ms);
}
inline int count(std::size_t n) noexcept {
    return static_cast<int>(std::min<std::size_t>(n, INT_MAX));
}
#else
using Socket = int;
using Length = socklen_t;
inline constexpr Socket invalid = -1;
inline constexpr int send_flags = MSG_NOSIGNAL;
inline constexpr int shutdown_both = SHUT_RDWR;
inline constexpr int timed_out = ETIMEDOUT;
inline bool ready() noexcept {
    return true;
}
inline Socket open(int family) noexcept {
    return ::socket(family, SOCK_STREAM, IPPROTO_TCP);
}
inline void close(Socket socket) noexcept {
    ::close(socket);
}
inline bool nonblocking(Socket socket) noexcept {
    if (::fcntl(socket, F_SETFD, FD_CLOEXEC) < 0) return false;
    const int flags = ::fcntl(socket, F_GETFL, 0);
    return flags >= 0 && ::fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}
inline bool interrupted() noexcept {
    return errno == EINTR;
}
inline bool would_block() noexcept {
    return errno == EAGAIN || errno == EWOULDBLOCK;
}
inline bool connecting() noexcept {
    return errno == EINPROGRESS;
}
inline int poll(pollfd* item, int ms) noexcept {
    return ::poll(item, 1, ms);
}
inline std::size_t count(std::size_t n) noexcept {
    return n;
}
#endif
} // namespace sunny::infrastructure::net
