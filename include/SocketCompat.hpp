/**
 * @file SocketCompat.hpp
 * @brief Thin portability shim so the net module compiles on POSIX and Windows.
 *
 * Goals:
 *  - On Linux/macOS: behave exactly as before (POSIX sockets, close, errno).
 *  - On Windows (MSVC, MinGW, Strawberry): pull in winsock2 + ws2tcpip,
 *    initialise Winsock once via socket_init(), translate close() → closesocket(),
 *    and map errno to WSAGetLastError() at the macro level.
 *
 * Not included directly here: it must be #included AFTER all standard headers
 * and BEFORE NetworkModule.hpp is textually included by Builtins.hpp.
 */
#ifndef RHODESIA_SOCKET_COMPAT_HPP
#define RHODESIA_SOCKET_COMPAT_HPP

#ifdef _WIN32
  // Pull in Winsock. Winsock must be initialised with WSAStartup before use
  // and torn down with WSACleanup at exit (handled by socket_init/_cleanup).
  #ifndef _WIN32_WINNT
    #define _WIN32_WINNT 0x0601  // Windows 7+
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>

  // POSIX aliases used by the net module.
  #define close_socket(fd)  ::closesocket((fd))
  #define LAST_SOCKET_ERROR()  ::WSAGetLastError()
  // EINPROGRESS is defined by winsock2.h via errno.h compatibility shim, but
  // some toolchains need the explicit value.
  #ifndef EINPROGRESS
    #define EINPROGRESS  WSAEINPROGRESS
  #endif
  #ifndef EWOULDBLOCK
    #define EWOULDBLOCK  WSAEWOULDBLOCK
  #endif

  // WSAStartup is required before any socket call.
  inline int socket_init() {
      WSADATA wsa;
      int rc = WSAStartup(MAKEWORD(2, 2), &wsa);
      return rc == 0 ? 0 : -1;
  }
  inline void socket_cleanup() {
      WSACleanup();
  }

  // Non-blocking flag handling: Winsock uses ioctlsocket + FIONBIO.
  inline int socket_set_nonblocking(int fd) {
      u_long mode = 1;
      return ::ioctlsocket(fd, FIONBIO, &mode);
  }
  inline int socket_set_blocking(int fd) {
      u_long mode = 0;
      return ::ioctlsocket(fd, FIONBIO, &mode);
  }

  // Winsock reports a pending non-blocking connect as WSAEWOULDBLOCK and
  // datagram truncation as an error instead of a short read.
  #define SOCKET_CONNECT_PENDING   WSAEWOULDBLOCK
  #define SOCKET_DATAGRAM_TOO_BIG  WSAEMSGSIZE
  #define SOCKET_SEND_FLAGS        0

  // SO_RCVTIMEO / SO_SNDTIMEO take a DWORD in milliseconds, not a timeval.
  inline void socket_set_io_timeout(int fd, int secs) {
      DWORD ms = static_cast<DWORD>(secs) * 1000;
      ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&ms), sizeof(ms));
      ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&ms), sizeof(ms));
  }
  inline void socket_disable_sigpipe(int) {}

  using SocketPollFd = WSAPOLLFD;
  inline int socket_poll(SocketPollFd* fds, unsigned long count, int timeout_ms) {
      return ::WSAPoll(fds, count, timeout_ms);
  }
#else
  #include <sys/socket.h>
  #include <sys/select.h>
  #include <sys/time.h>
  #include <poll.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <netdb.h>
  #include <unistd.h>
  #include <fcntl.h>
  #include <cerrno>

  #define close_socket(fd)     ::close((fd))
  #define LAST_SOCKET_ERROR()  errno

  inline int  socket_init()    { return 0; }
  inline void socket_cleanup() {}

  // Non-blocking flag handling: POSIX uses fcntl + O_NONBLOCK.
  inline int socket_set_nonblocking(int fd) {
      int flags = ::fcntl(fd, F_GETFL, 0);
      if (flags < 0) return -1;
      return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  }
  inline int socket_set_blocking(int fd) {
      int flags = ::fcntl(fd, F_GETFL, 0);
      if (flags < 0) return -1;
      return ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
  }

  #define SOCKET_CONNECT_PENDING   EINPROGRESS
  #define SOCKET_DATAGRAM_TOO_BIG  EMSGSIZE
  // Writing to a socket closed by the peer must not kill the process.
  #ifdef MSG_NOSIGNAL
    #define SOCKET_SEND_FLAGS      MSG_NOSIGNAL
  #else
    #define SOCKET_SEND_FLAGS      0
  #endif

  inline void socket_set_io_timeout(int fd, int secs) {
      struct timeval tv{ secs, 0 };
      ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
      ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  }
  inline void socket_disable_sigpipe(int fd) {
  #ifdef SO_NOSIGPIPE
      int opt = 1;
      ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &opt, sizeof(opt));
  #else
      (void)fd;
  #endif
  }

  using SocketPollFd = struct pollfd;
  inline int socket_poll(SocketPollFd* fds, unsigned long count, int timeout_ms) {
      return ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
  }
#endif // _WIN32

#endif // RHODESIA_SOCKET_COMPAT_HPP