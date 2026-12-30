/**
 * @file NetworkModule.hpp
 * @brief Built-in `net` module: TCP/UDP sockets and HTTP/1.1 client and server.
 *
 * Designed to be #included inside namespace Rhodesia{} in Builtins.hpp,
 * after BuiltinFunc is defined and after all system headers are included.
 *
 * Socket API (net.xxx):
 *   socket(host, port)    -> int   create a TCP socket handle
 *   connect(handle)       -> bool  connect to host:port
 *   send(handle, data)    -> int   bytes sent
 *   recv(handle, size)    -> str   receive up to size bytes
 *   recv_all(handle)      -> str   receive until connection closes
 *   close(handle)         -> bool  close and release handle
 *   listen(port[,backlog])-> int   create a listening server socket
 *   accept(handle)        -> int   block until a client connects
 *   peer(handle)          -> record{host:str, port:int}
 *   poll(handles[, secs]) -> arr   handles with data or a pending connection
 *
 * UDP API (net.xxx):
 *   udp_socket([port])                  -> int
 *   send_to(handle, host, port, data)   -> int
 *   recv_from(handle, size)             -> record{data, host, port}
 *
 * HTTP API (net.xxx):
 *   http_get(url)                             -> record
 *   http_post(url[, body])                    -> record
 *   http_request(method, url[, body[, hdrs]]) -> record
 *
 * HTTP response record: {status:int, status_text:str, body:str, headers:map}
 *
 * HTTP server API (net.xxx):
 *   http_read(handle)                          -> record
 *   http_respond(handle, status, body[, hdrs]) -> bool
 *
 * Note: HTTPS is not supported (no TLS dependency).
 */

#ifndef RHODESIA_NETWORK_MODULE_HPP
#define RHODESIA_NETWORK_MODULE_HPP

// All system and standard-library headers are included by Builtins.hpp
// before this file is textually included inside namespace Rhodesia {}.

/**
 * @brief Internal state for a single TCP socket managed by SocketManager.
 */
struct SocketHandle {
    int         fd        = -1;
    std::string host;
    int         port      = 0;
    bool        connected = false;
    bool        headRequest = false; ///< last http_read was a HEAD
    bool        listening = false;
    bool        is_open   = false;
    bool        datagram  = false;
};

/** @brief Payload received from a UDP socket and the address it came from. */
struct Datagram {
    std::string data;
    std::string host;
    int         port = 0;
};

constexpr int64_t MAX_DATAGRAM_SIZE = 65535;

/** @brief Write the whole buffer, retrying after partial sends. */
inline bool sendAll(int fd, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size()) {
        auto sent = ::send(fd, data.data() + offset,
                           static_cast<int>(data.size() - offset), SOCKET_SEND_FLAGS);
        if (sent <= 0) return false;
        offset += static_cast<size_t>(sent);
    }
    return true;
}

/** @brief Moment a network operation has to finish by; never when secs <= 0. */
class Deadline {
public:
    explicit Deadline(double secs) : secs_(secs) {
        if (secs > 0)
            end_ = std::chrono::steady_clock::now()
                 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                       std::chrono::duration<double>(secs));
    }
    /** @return Milliseconds left, as poll() expects them: -1 is unlimited. */
    int remainingMs() const {
        if (!end_) return -1;
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(
            *end_ - std::chrono::steady_clock::now());
        return left.count() > 0 ? static_cast<int>(left.count()) : 0;
    }
    bool expired() const { return remainingMs() == 0; }
    double seconds() const { return secs_; }

private:
    double secs_;
    std::optional<std::chrono::steady_clock::time_point> end_;
};

/** @brief False when nothing arrived before the deadline. */
inline bool waitReadable(int fd, const Deadline& deadline) {
    if (deadline.expired()) return false;
    SocketPollFd pfd{};
    pfd.fd     = fd;
    pfd.events = POLLIN;
    return socket_poll(&pfd, 1, deadline.remainingMs()) > 0;
}

/** @brief Connect, giving up after timeoutMs; negative waits as long as the system does. */
inline bool connectWithTimeout(int fd, const struct addrinfo* address, int timeoutMs) {
    if (timeoutMs < 0)
        return ::connect(fd, address->ai_addr, address->ai_addrlen) == 0;

    socket_set_nonblocking(fd);
    bool connected = ::connect(fd, address->ai_addr, address->ai_addrlen) == 0;
    if (!connected && LAST_SOCKET_ERROR() == SOCKET_CONNECT_PENDING) {
        // Wait for writability (connection complete or error)
        fd_set wfds, efds;
        FD_ZERO(&wfds); FD_SET(fd, &wfds);
        FD_ZERO(&efds); FD_SET(fd, &efds);
        struct timeval tv{ timeoutMs / 1000, (timeoutMs % 1000) * 1000 };
        if (::select(fd + 1, nullptr, &wfds, &efds, &tv) > 0) {
            int err = 0;
            socklen_t len = sizeof(err);
            ::getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
            connected = err == 0;
        }
    }
    socket_set_blocking(fd);
    return connected;
}

/**
 * @brief Singleton that owns all open socket file descriptors.
 *
 * Handles are opaque int64_t values returned to Rhodesia code.
 * The manager is responsible for closing the underlying fd on
 * closeSocket() or when the process exits.
 */
class SocketManager {
public:
    static SocketManager& instance() {
        static SocketManager inst;
        return inst;
    }

    /**
     * @brief Allocate a SOCK_STREAM fd and register it under a new handle.
     * @return Handle (>= 1) on success, -1 on failure.
     */
    int64_t createSocket(const std::string& host, int port) {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        socket_disable_sigpipe(fd);
        int64_t handle = nextResourceHandle();
        auto& sh = handles_[handle];
        sh.fd      = fd;
        sh.host    = host;
        sh.port    = port;
        sh.is_open = true;
        return handle;
    }

    /**
     * @brief Connect a previously created socket to its stored host:port.
     * @return true on success.
     */
    bool connectSocket(int64_t handle) {
        return connectSocketTimeout(handle, 0);
    }

    /**
     * @brief Write data to a connected socket.
     * @return Number of bytes sent, or -1 on error.
     */
    int64_t sendData(int64_t handle, const std::string& data) {
        auto it = handles_.find(handle);
        if (it == handles_.end() || !it->second.connected) return -1;
        const int fd = it->second.fd;
        concurrency::Unlocked unlocked;
        ssize_t sent = ::send(fd, data.c_str(), data.size(), SOCKET_SEND_FLAGS);
        return static_cast<int64_t>(sent);
    }

    /**
     * @brief Read up to @p size bytes from a connected socket.
     * @return Received data, or empty string on EOF / error.
     */
    std::string recvData(int64_t handle, int64_t size) {
        auto it = handles_.find(handle);
        if (it == handles_.end() || !it->second.connected) return "";
        std::string buf(static_cast<size_t>(size), '\0');
        const int fd = it->second.fd;
        concurrency::Unlocked unlocked;
        ssize_t n = ::recv(fd, buf.data(), static_cast<size_t>(size), 0);
        if (n <= 0) return "";
        buf.resize(static_cast<size_t>(n));
        return buf;
    }

    /**
     * @brief Read from a connected socket until the remote side closes.
     * @return All received data concatenated.
     */
    std::string recvAll(int64_t handle) {
        auto it = handles_.find(handle);
        if (it == handles_.end() || !it->second.connected) return "";
        std::string result;
        char tmp[4096];
        ssize_t n;
        const int fd = it->second.fd;
        concurrency::Unlocked unlocked;
        while ((n = ::recv(fd, tmp, sizeof(tmp), 0)) > 0)
            result.append(tmp, static_cast<size_t>(n));
        return result;
    }

    /**
     * @brief Close the fd and remove the handle from the manager.
     * @return true if the handle was found and closed.
     */
    bool closeSocket(int64_t handle) {
        auto it = handles_.find(handle);
        if (it == handles_.end()) return false;
        if (it->second.is_open) close_socket(it->second.fd);
        handles_.erase(it);
        return true;
    }

    /**
     * @brief Create a listening server socket on @p port.
     * @param backlog  Maximum pending connection queue length.
     * @return Handle on success, -1 on failure.
     */
    int64_t listenOn(int port, int backlog = 5) {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        int opt = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&opt), sizeof(opt));
        struct sockaddr_in addr{};
        addr.sin_family      = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port        = htons(static_cast<uint16_t>(port));
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0 ||
            ::listen(fd, backlog) < 0) {
            close_socket(fd);
            return -1;
        }
        int64_t handle = nextResourceHandle();
        auto& sh = handles_[handle];
        sh.fd        = fd;
        sh.port      = port;
        sh.listening = true;
        sh.is_open   = true;
        return handle;
    }

    /**
     * @brief Block until a client connects to the listening socket.
     * @return A new handle for the accepted client connection, or -1 on error.
     */
    int64_t acceptConnection(int64_t serverHandle) {
        auto it = handles_.find(serverHandle);
        if (it == handles_.end() || !it->second.listening) return -1;
        struct sockaddr_in clientAddr{};
        socklen_t len = sizeof(clientAddr);
        const int serverFd = it->second.fd;
        int clientFd;
        {
            concurrency::Unlocked unlocked;
            clientFd = ::accept(serverFd, reinterpret_cast<struct sockaddr*>(&clientAddr), &len);
        }
        if (clientFd < 0) return -1;
        socket_disable_sigpipe(clientFd);
        int64_t handle = nextResourceHandle();
        auto& sh = handles_[handle];
        sh.fd        = clientFd;
        sh.host      = std::string(::inet_ntoa(clientAddr.sin_addr));
        sh.port      = ntohs(clientAddr.sin_port);
        sh.connected = true;
        sh.is_open   = true;
        return handle;
    }

    /**
     * @brief Connect with a wall-clock timeout using non-blocking connect + select.
     * @param timeout_secs  Maximum seconds to wait. 0 = blocking (same as connectSocket).
     * @return true on success, false on timeout or error.
     */
    bool connectSocketTimeout(int64_t handle, int timeout_secs) {
        auto it = handles_.find(handle);
        if (it == handles_.end() || !it->second.is_open) return false;
        // Copies: other threads may change the table while the lock is released
        const int fd = it->second.fd;
        const std::string host = it->second.host;
        const std::string port = std::to_string(it->second.port);
        bool connected = false;
        {
            concurrency::Unlocked unlocked;
            struct addrinfo hints{}, *res = nullptr;
            hints.ai_family   = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            if (::getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) return false;
            connected = connectWithTimeout(fd, res, timeout_secs > 0 ? timeout_secs * 1000 : -1);
            ::freeaddrinfo(res);
        }
        it = handles_.find(handle);
        if (it == handles_.end()) return false;
        it->second.connected = connected;
        return connected;
    }

    /**
     * @brief Set SO_RCVTIMEO and SO_SNDTIMEO on the socket.
     * @param secs  Timeout in seconds. 0 = disable timeout (blocking).
     */
    bool setSocketTimeout(int64_t handle, int secs) {
        auto it = handles_.find(handle);
        if (it == handles_.end()) return false;
        socket_set_io_timeout(it->second.fd, secs);
        return true;
    }

    /**
     * @brief Create a UDP socket bound to @p port (0 picks an ephemeral port).
     * @return Handle on success, -1 on failure.
     */
    int64_t createUdpSocket(int port) {
        int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) return -1;
        struct sockaddr_in addr{};
        addr.sin_family      = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port        = htons(static_cast<uint16_t>(port));
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
            close_socket(fd);
            return -1;
        }
        int64_t handle = nextResourceHandle();
        auto& sh = handles_[handle];
        sh.fd       = fd;
        sh.port     = port;
        sh.is_open  = true;
        sh.datagram = true;
        return handle;
    }

    /** @return Bytes sent, or -1 on a bad handle, unresolved host or send error. */
    int64_t sendTo(int64_t handle, const std::string& host, int port,
                   const std::string& data) {
        auto it = handles_.find(handle);
        if (it == handles_.end() || !it->second.datagram) return -1;
        struct addrinfo hints{}, *res = nullptr;
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
            return -1;
        auto sent = ::sendto(it->second.fd, data.data(), static_cast<int>(data.size()),
                             SOCKET_SEND_FLAGS, res->ai_addr,
                             static_cast<socklen_t>(res->ai_addrlen));
        ::freeaddrinfo(res);
        return static_cast<int64_t>(sent);
    }

    /**
     * @brief Receive one datagram, truncated to @p size bytes.
     * @return Empty host when nothing was received (timeout or error).
     */
    Datagram recvFrom(int64_t handle, int64_t size) {
        Datagram result;
        auto it = handles_.find(handle);
        if (it == handles_.end() || !it->second.datagram) return result;
        std::string buf(static_cast<size_t>(size), '\0');
        struct sockaddr_in from{};
        socklen_t len = sizeof(from);
        const int fd = it->second.fd;
        int error = 0;
        decltype(::recvfrom(fd, buf.data(), 0, 0, nullptr, nullptr)) n;
        {
            concurrency::Unlocked unlocked;
            n = ::recvfrom(fd, buf.data(), static_cast<int>(size), 0,
                           reinterpret_cast<struct sockaddr*>(&from), &len);
            if (n < 0) error = LAST_SOCKET_ERROR();
        }
        if (n < 0) {
            if (error != SOCKET_DATAGRAM_TOO_BIG) return result;
            n = static_cast<decltype(n)>(size);
        }
        buf.resize(static_cast<size_t>(n));
        result.data = std::move(buf);
        result.host = ::inet_ntoa(from.sin_addr);
        result.port = ntohs(from.sin_port);
        return result;
    }

    /**
     * @brief Wait until any of the given sockets is readable.
     * @param timeout_ms  Maximum wait; negative blocks indefinitely.
     * @return Ready handles in the order given. Throws on an unknown handle.
     */
    std::vector<int64_t> pollSockets(const std::vector<int64_t>& handles, int timeout_ms) {
        std::vector<SocketPollFd> fds;
        fds.reserve(handles.size());
        for (int64_t handle : handles) {
            auto it = handles_.find(handle);
            if (it == handles_.end())
                throw std::runtime_error("invalid socket handle " + std::to_string(handle));
            SocketPollFd pfd{};
            pfd.fd     = it->second.fd;
            pfd.events = POLLIN;
            fds.push_back(pfd);
        }
        int polled;
        {
            concurrency::Unlocked unlocked;
            polled = socket_poll(fds.data(), static_cast<unsigned long>(fds.size()), timeout_ms);
        }
        if (polled < 0) throw std::runtime_error("poll failed");
        std::vector<int64_t> ready;
        for (size_t i = 0; i < fds.size(); ++i)
            if (fds[i].revents & (POLLIN | POLLHUP | POLLERR))
                ready.push_back(handles[i]);
        return ready;
    }

    /** @return Pointer to the SocketHandle for the given handle, or nullptr. */
    SocketHandle* getHandle(int64_t handle) {
        auto it = handles_.find(handle);
        return it == handles_.end() ? nullptr : &it->second;
    }

private:
    std::unordered_map<int64_t, SocketHandle> handles_;
    SocketManager() = default;
};

/** Closes what a `using` block holds; values that are not open handles are ignored. */
inline void closeResource(const RhoValue& resource) {
    const auto* handle = std::get_if<int64_t>(&resource);
    if (handle && !SocketManager::instance().closeSocket(*handle) && !sqlite::close(*handle)
        && !fsys::unlock(*handle))
        FileHandleManager::instance().closeFile(*handle);
}

/**
 * @brief Parsed components of an HTTP URL.
 */
struct ParsedUrl {
    std::string scheme;  ///< "http" (https not supported)
    std::string host;
    int         port = 80;
    std::string path;    ///< includes query string, always starts with '/'
};

/**
 * @brief Decompose a URL string into its scheme, host, port and path.
 *
 * Supports http:// prefix and host:port notation.
 * Missing path defaults to "/".
 */
inline ParsedUrl parseUrl(const std::string& url) {
    ParsedUrl result;
    std::string rest = url;

    auto schemeEnd = rest.find("://");
    if (schemeEnd != std::string::npos) {
        result.scheme = rest.substr(0, schemeEnd);
        rest = rest.substr(schemeEnd + 3);
    } else {
        result.scheme = "http";
    }
    result.port = (result.scheme == "https") ? 443 : 80;

    auto pathStart = rest.find('/');
    std::string hostPart;
    if (pathStart != std::string::npos) {
        hostPart = rest.substr(0, pathStart);
        rest     = rest.substr(pathStart);
    } else {
        hostPart = rest;
        rest     = "/";
    }

    auto portSep = hostPart.find(':');
    if (portSep != std::string::npos) {
        result.host = hostPart.substr(0, portSep);
        result.port = std::stoi(hostPart.substr(portSep + 1));
    } else {
        result.host = hostPart;
    }

    result.path = rest.empty() ? "/" : rest;
    return result;
}

/**
 * @brief Parsed HTTP response: status, headers (lowercase keys) and body.
 */
struct HttpResponse {
    int                                status_code = 0;
    std::string                        status_text;
    std::map<std::string, std::string> headers;  ///< keys are lowercased
    std::string                        body;
};

/** @brief Lowercase copy, used for case-insensitive header names. */
inline std::string toLowerAscii(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

/** @brief Read the remaining "Name: value" lines into a map with lowercase keys. */
inline void parseHeaderLines(std::istringstream& stream,
                             std::map<std::string, std::string>& headers) {
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto sep = line.find(':');
        if (sep == std::string::npos) continue;
        std::string val = line.substr(sep + 1);
        auto trim = val.find_first_not_of(' ');
        if (trim != std::string::npos) val = val.substr(trim);
        headers[toLowerAscii(line.substr(0, sep))] = val;
    }
}

/**
 * @brief Perform a raw HTTP/1.1 request and return the parsed response.
 *
 * Opens a TCP connection, sends the request, reads the full response, and
 * handles chunked transfer encoding.  Throws std::runtime_error on network
 * or protocol errors.
 *
 * @param method        HTTP verb (GET, POST, PUT, …)
 * @param url           Target URL (http:// only)
 * @param body          Optional request body
 * @param extra_headers Additional headers to include in the request
 * @param timeout_secs  Limit for the whole exchange; 0 = none
 */
inline HttpResponse performHttpRequest(
    const std::string& method,
    const std::string& url,
    const std::string& body = "",
    const std::map<std::string, std::string>& extra_headers = {},
    double timeout_secs = 0)
{
    const Deadline deadline(timeout_secs);
    auto parsed = parseUrl(url);
    if (parsed.scheme == "https")
        throw std::runtime_error("HTTPS not supported (no TLS). Use HTTP.");

    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int rc = ::getaddrinfo(parsed.host.c_str(),
                           std::to_string(parsed.port).c_str(), &hints, &res);
    if (rc != 0 || !res)
        throw std::runtime_error("Could not resolve host: " + parsed.host);

    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { ::freeaddrinfo(res); throw std::runtime_error("socket() failed"); }

    const std::string target = parsed.host + ":" + std::to_string(parsed.port);
    auto timedOut = [&]() {
        std::ostringstream message;
        message << "timeout after " << deadline.seconds() << " s: " << target;
        return std::runtime_error(message.str());
    };

    const bool connected = connectWithTimeout(fd, res, deadline.remainingMs());
    ::freeaddrinfo(res);
    if (!connected) {
        close_socket(fd);
        if (deadline.expired()) throw timedOut();
        throw std::runtime_error("connect() failed: " + target);
    }
    if (timeout_secs > 0)
        socket_set_io_timeout(fd, static_cast<int>(std::ceil(timeout_secs)));

    std::ostringstream req;
    req << method << " " << parsed.path << " HTTP/1.1\r\n"
        << "Host: " << parsed.host << "\r\n"
        << "Connection: close\r\n"
        << "User-Agent: Rhodesia/0.1\r\n";
    for (const auto& [k, v] : extra_headers)
        req << k << ": " << v << "\r\n";
    if (!body.empty()) {
        req << "Content-Length: " << body.size() << "\r\n";
        if (extra_headers.find("Content-Type") == extra_headers.end())
            req << "Content-Type: application/octet-stream\r\n";
    }
    req << "\r\n";
    if (!body.empty()) req << body;

    std::string reqStr = req.str();
    sendAll(fd, reqStr);

    std::string raw;
    char tmp[4096];
    while (true) {
        if (!waitReadable(fd, deadline)) {
            close_socket(fd);
            throw timedOut();
        }
        const auto n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
        raw.append(tmp, static_cast<size_t>(n));
    }
    close_socket(fd);

    HttpResponse resp;
    auto headerEnd = raw.find("\r\n\r\n");
    if (headerEnd == std::string::npos) { resp.body = raw; return resp; }

    std::string headerSection = raw.substr(0, headerEnd);
    resp.body = raw.substr(headerEnd + 4);

    std::istringstream hstream(headerSection);
    std::string statusLine;
    std::getline(hstream, statusLine);
    if (!statusLine.empty() && statusLine.back() == '\r') statusLine.pop_back();

    auto sp1 = statusLine.find(' ');
    if (sp1 != std::string::npos) {
        auto sp2 = statusLine.find(' ', sp1 + 1);
        if (sp2 != std::string::npos) {
            try { resp.status_code = std::stoi(statusLine.substr(sp1 + 1, sp2 - sp1 - 1)); }
            catch (...) {}
            resp.status_text = statusLine.substr(sp2 + 1);
        }
    }

    parseHeaderLines(hstream, resp.headers);

    // Decode chunked transfer encoding if present
    auto cit = resp.headers.find("transfer-encoding");
    if (cit != resp.headers.end() && cit->second.find("chunked") != std::string::npos) {
        std::string decoded;
        std::istringstream bs(resp.body);
        while (bs) {
            std::string sizeLine;
            std::getline(bs, sizeLine);
            if (!sizeLine.empty() && sizeLine.back() == '\r') sizeLine.pop_back();
            if (sizeLine.empty()) continue;
            size_t chunkSize = 0;
            try { chunkSize = std::stoul(sizeLine, nullptr, 16); } catch (...) { break; }
            if (chunkSize == 0) break;
            std::string chunk(chunkSize, '\0');
            bs.read(chunk.data(), static_cast<std::streamsize>(chunkSize));
            decoded += chunk;
            bs.ignore(2);
        }
        resp.body = decoded;
    }

    return resp;
}

constexpr size_t MAX_REQUEST_HEADER_SIZE = 64 * 1024;
constexpr size_t MAX_REQUEST_BODY_SIZE   = 16 * 1024 * 1024;

/** @brief Request read from a client. `error` is empty when it is complete. */
struct HttpRequest {
    std::string                        method;
    std::string                        path;
    std::string                        query;
    std::string                        version;
    std::map<std::string, std::string> headers;  ///< keys are lowercased
    std::string                        body;
    std::string                        error;
};

/** @brief Append the next chunk from the socket; false on EOF, timeout or error. */
inline bool recvMore(int fd, std::string& buffer, const Deadline& deadline) {
    if (!waitReadable(fd, deadline)) return false;
    char tmp[4096];
    auto n = ::recv(fd, tmp, sizeof(tmp), 0);
    if (n <= 0) return false;
    buffer.append(tmp, static_cast<size_t>(n));
    return true;
}

/**
 * @brief Read one HTTP/1.1 request from a connected socket.
 *
 * The body is delimited by Content-Length; chunked requests are rejected.
 * timeout_secs limits the whole request, so a slow client cannot hold the
 * connection by sending one byte at a time. 0 = no limit.
 */
inline HttpRequest readHttpRequest(int fd, double timeout_secs = 0) {
    const Deadline deadline(timeout_secs);
    auto fail = [](const std::string& reason) {
        HttpRequest failed;
        failed.error = reason;
        return failed;
    };

    std::string raw;
    size_t headerEnd;
    while ((headerEnd = raw.find("\r\n\r\n")) == std::string::npos) {
        if (raw.size() > MAX_REQUEST_HEADER_SIZE) return fail("headers too large");
        if (!recvMore(fd, raw, deadline))
            return fail(raw.empty() ? "empty request" : "connection closed or timed out");
    }
    if (headerEnd > MAX_REQUEST_HEADER_SIZE) return fail("headers too large");

    std::istringstream hstream(raw.substr(0, headerEnd));
    std::string requestLine;
    std::getline(hstream, requestLine);

    HttpRequest req;
    std::string target;
    std::istringstream parts(requestLine);
    if (!(parts >> req.method >> target >> req.version) || req.version.rfind("HTTP/", 0) != 0)
        return fail("malformed request line");

    auto querySep = target.find('?');
    req.path = target.substr(0, querySep);
    if (querySep != std::string::npos) req.query = target.substr(querySep + 1);

    parseHeaderLines(hstream, req.headers);
    if (req.headers.count("transfer-encoding")) return fail("chunked requests are not supported");

    size_t length = 0;
    auto lengthIt = req.headers.find("content-length");
    if (lengthIt != req.headers.end()) {
        const std::string& value = lengthIt->second;
        if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
            return fail("invalid Content-Length");
        for (char digit : value) {
            length = length * 10 + static_cast<size_t>(digit - '0');
            if (length > MAX_REQUEST_BODY_SIZE) return fail("body too large");
        }
    }

    req.body = raw.substr(headerEnd + 4);
    auto expect = req.headers.find("expect");
    if (expect != req.headers.end() && req.body.size() < length &&
        toLowerAscii(expect->second) == "100-continue")
        sendAll(fd, "HTTP/1.1 100 Continue\r\n\r\n");
    while (req.body.size() < length)
        if (!recvMore(fd, req.body, deadline)) return fail("connection closed or timed out");
    req.body.resize(length);
    return req;
}

/** @brief Reason phrase for the common status codes, empty otherwise. */
inline std::string httpReasonPhrase(int status) {
    static const std::map<int, std::string> phrases = {
        {200, "OK"}, {201, "Created"}, {202, "Accepted"}, {204, "No Content"},
        {301, "Moved Permanently"}, {302, "Found"}, {304, "Not Modified"},
        {307, "Temporary Redirect"}, {308, "Permanent Redirect"},
        {400, "Bad Request"}, {401, "Unauthorized"}, {403, "Forbidden"},
        {404, "Not Found"}, {405, "Method Not Allowed"}, {409, "Conflict"},
        {413, "Content Too Large"}, {422, "Unprocessable Content"},
        {429, "Too Many Requests"}, {500, "Internal Server Error"},
        {501, "Not Implemented"}, {502, "Bad Gateway"}, {503, "Service Unavailable"}
    };
    auto it = phrases.find(status);
    return it == phrases.end() ? "" : it->second;
}

/**
 * @brief Serialize a response. Content-Length and Connection are always set here.
 * @throws std::runtime_error if a header contains CR or LF.
 */
inline std::string buildHttpResponse(int status, const std::string& body,
                                     const std::map<std::string, std::string>& headers,
                                     bool omitBody = false) {
    std::ostringstream out;
    out << "HTTP/1.1 " << status << " " << httpReasonPhrase(status) << "\r\n";
    bool hasContentType = false;
    for (const auto& [name, value] : headers) {
        if (name.find_first_of("\r\n:") != std::string::npos ||
            value.find_first_of("\r\n") != std::string::npos)
            throw std::runtime_error("invalid header: " + name);
        const std::string key = toLowerAscii(name);
        if (key == "content-length" || key == "connection") continue;
        hasContentType = hasContentType || key == "content-type";
        out << name << ": " << value << "\r\n";
    }
    if (!hasContentType) out << "Content-Type: text/plain; charset=utf-8\r\n";
    out << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n";
    if (!omitBody) out << body;
    return out.str();
}

/** @brief Copy the string entries of a Rhodesia map into HTTP headers. */
inline std::map<std::string, std::string> toHeaderMap(const RhoMap& source) {
    std::map<std::string, std::string> headers;
    for (auto it = source.begin(); it != source.end(); ++it) {
        if (const auto* value = rhoGetIf<std::string>(&it->second))
            headers[it->first] = *value;
    }
    return headers;
}

/** @brief Percent-decode; `plusAsSpace` applies the query string convention. */
inline std::string urlDecode(const std::string& text, bool plusAsSpace) {
    auto hexValue = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            int high = hexValue(text[i + 1]);
            int low  = hexValue(text[i + 2]);
            if (high >= 0 && low >= 0) {
                out += static_cast<char>(high * 16 + low);
                i += 2;
                continue;
            }
        }
        out += (plusAsSpace && text[i] == '+') ? ' ' : text[i];
    }
    return out;
}

/** @brief Percent-encode everything outside the RFC 3986 unreserved set. */
inline std::string urlEncode(const std::string& text) {
    static const char* digits = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) {
        bool unreserved = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~';
        if (unreserved) {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += digits[c >> 4];
            out += digits[c & 0x0F];
        }
    }
    return out;
}

/**
 * @brief Register all `net` module functions and constants into Builtins.
 *
 * Called once from Builtins::registerAll().
 *
 * @param modules_         Module function map owned by Builtins.
 * @param moduleConstants_ Module constant map owned by Builtins.
 */
inline void registerNetworkModule(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_,
    std::unordered_map<std::string,
        std::unordered_map<std::string, RhoValue>>& moduleConstants_)
{
    auto& net      = modules_["net"];
    auto& netConst = moduleConstants_["net"];

    netConst["DEFAULT_PORT_HTTP"] = int64_t(80);
    netConst["DEFAULT_TIMEOUT"]   = int64_t(30);

    /**
     * net.socket(host: str, port: int) -> int
     * Create a TCP socket for the given host and port.
     * The socket is NOT connected yet; call net.connect() next.
     * Returns an opaque handle used by all other net functions.
     */
    net["socket"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 2)
            throw ArgumentError::wrongCount("net.socket", 2, args.size(), loc);
        const auto* host = rhoGetIf<std::string>(&args[0]);
        if (!host) throw TypeError("net.socket: host must be a string", loc);
        int64_t h = SocketManager::instance().createSocket(*host, static_cast<int>(toInt(args[1])));
        if (h < 0) throw RuntimeError("net.socket: failed to create socket", loc);
        return h;
    };

    /**
     * net.connect(handle: int [, timeout: int]) -> bool
     * Connect the socket identified by handle to its stored host:port.
     * If timeout (seconds) is provided and > 0, the call fails after that many
     * seconds instead of blocking indefinitely.
     * Returns true on success, false on failure or timeout.
     */
    net["connect"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.empty() || args.size() > 2)
            throw ArgumentError::wrongCount("net.connect", 1, args.size(), loc);
        int64_t handle = toInt(args[0]);
        if (args.size() == 2) {
            int secs = static_cast<int>(toInt(args[1]));
            return SocketManager::instance().connectSocketTimeout(handle, secs);
        }
        return SocketManager::instance().connectSocket(handle);
    };

    /**
     * net.send(handle: int, data: str) -> int
     * Write data to a connected socket.
     * Returns the number of bytes actually sent, or -1 on error.
     */
    net["send"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 2)
            throw ArgumentError::wrongCount("net.send", 2, args.size(), loc);
        const auto* data = rhoGetIf<std::string>(&args[1]);
        if (!data) throw TypeError("net.send: data must be a string", loc);
        return SocketManager::instance().sendData(toInt(args[0]), *data);
    };

    /**
     * net.recv(handle: int, size: int) -> str
     * Read up to size bytes from a connected socket.
     * Returns the received data, or an empty string on EOF or error.
     */
    net["recv"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 2)
            throw ArgumentError::wrongCount("net.recv", 2, args.size(), loc);
        return SocketManager::instance().recvData(toInt(args[0]), toInt(args[1]));
    };

    /**
     * net.recv_all(handle: int) -> str
     * Read all data until the remote side closes the connection.
     * Blocks until EOF.
     */
    net["recv_all"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1)
            throw ArgumentError::wrongCount("net.recv_all", 1, args.size(), loc);
        return SocketManager::instance().recvAll(toInt(args[0]));
    };

    /**
     * net.close(handle: int) -> bool
     * Close the socket and release its handle.
     * Returns true if the handle was valid and has been closed.
     */
    net["close"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1)
            throw ArgumentError::wrongCount("net.close", 1, args.size(), loc);
        return SocketManager::instance().closeSocket(toInt(args[0]));
    };

    /**
     * net.listen(port: int [, backlog: int]) -> int
     * Bind and listen on the given port.  backlog defaults to 5.
     * Returns a server socket handle for use with net.accept().
     * Throws if the port cannot be bound.
     */
    net["listen"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.empty() || args.size() > 2)
            throw ArgumentError::wrongCount("net.listen", 1, args.size(), loc);
        int port    = static_cast<int>(toInt(args[0]));
        int backlog = args.size() == 2 ? static_cast<int>(toInt(args[1])) : 5;
        int64_t h = SocketManager::instance().listenOn(port, backlog);
        if (h < 0)
            throw RuntimeError("net.listen: could not bind port " + std::to_string(port), loc);
        return h;
    };

    /**
     * net.accept(handle: int) -> int
     * Block until a client connects to the listening socket.
     * Returns a new connected handle for the client.
     * Throws on error.
     */
    net["accept"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1)
            throw ArgumentError::wrongCount("net.accept", 1, args.size(), loc);
        int64_t h = SocketManager::instance().acceptConnection(toInt(args[0]));
        if (h < 0) throw RuntimeError("net.accept: failed to accept connection", loc);
        return h;
    };

    /**
     * net.peer(handle: int) -> record{host: str, port: int}
     * Return the remote address associated with a socket handle.
     * Useful after net.accept() to identify the connected client.
     */
    net["peer"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1)
            throw ArgumentError::wrongCount("net.peer", 1, args.size(), loc);
        SocketHandle* sh = SocketManager::instance().getHandle(toInt(args[0]));
        if (!sh) throw RuntimeError("net.peer: invalid socket handle", loc);
        auto rec = std::make_shared<RhoRecord>();
        rec->setField("host", sh->host);
        rec->setField("port", int64_t(sh->port));
        return rec;
    };

    /**
     * net.set_timeout(handle: int, seconds: int) -> bool
     * Set SO_RCVTIMEO and SO_SNDTIMEO on the socket so that recv/send
     * operations fail with an empty result after the given number of seconds.
     * Pass 0 to disable the timeout (blocking mode).
     */
    net["set_timeout"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 2)
            throw ArgumentError::wrongCount("net.set_timeout", 2, args.size(), loc);
        return SocketManager::instance().setSocketTimeout(
            toInt(args[0]), static_cast<int>(toInt(args[1])));
    };

    // Shared helper: convert an HttpResponse into a RhoRecord.
    auto makeRespRecord = [](const HttpResponse& resp) -> RhoValue {
        auto rec = std::make_shared<RhoRecord>();
        rec->setField("status",      int64_t(resp.status_code));
        rec->setField("status_text", resp.status_text);
        rec->setField("body",        resp.body);
        auto hmap = std::make_shared<RhoMap>();
        for (const auto& [k, v] : resp.headers) hmap->set(k, v);
        rec->setField("headers", RhoValue(hmap));
        return rec;
    };

    /**
     * net.http_get(url: str) -> record
     * Perform an HTTP GET request and return the parsed response.
     * Response record fields: status, status_text, body, headers.
     * Throws on network errors or if the URL uses HTTPS.
     */
    net["http_get"] = [makeRespRecord](const std::vector<RhoValue>& args,
                                       SourceLocation loc) -> RhoValue {
        if (args.size() != 1)
            throw ArgumentError::wrongCount("net.http_get", 1, args.size(), loc);
        const auto* url = rhoGetIf<std::string>(&args[0]);
        if (!url) throw TypeError("net.http_get: url must be a string", loc);
        try {
            HttpResponse response;
            {
                concurrency::Unlocked unlocked;
                response = performHttpRequest("GET", *url);
            }
            return makeRespRecord(response);
        } catch (const std::exception& e) {
            throw RuntimeError(std::string("net.http_get: ") + e.what(), loc);
        }
    };

    /**
     * net.http_post(url: str [, body: str]) -> record
     * Perform an HTTP POST request.
     * Content-Type defaults to application/x-www-form-urlencoded.
     * Response record fields: status, status_text, body, headers.
     */
    net["http_post"] = [makeRespRecord](const std::vector<RhoValue>& args,
                                        SourceLocation loc) -> RhoValue {
        if (args.size() < 1 || args.size() > 2)
            throw ArgumentError::wrongCount("net.http_post", 2, args.size(), loc);
        const auto* url = rhoGetIf<std::string>(&args[0]);
        if (!url) throw TypeError("net.http_post: url must be a string", loc);
        std::string body;
        if (args.size() == 2) {
            const auto* b = rhoGetIf<std::string>(&args[1]);
            if (!b) throw TypeError("net.http_post: body must be a string", loc);
            body = *b;
        }
        try {
            HttpResponse response;
            {
                concurrency::Unlocked unlocked;
                response = performHttpRequest("POST", *url, body,
                    {{"Content-Type", "application/x-www-form-urlencoded"}});
            }
            return makeRespRecord(response);
        } catch (const std::exception& e) {
            throw RuntimeError(std::string("net.http_post: ") + e.what(), loc);
        }
    };

    /**
     * net.http_request(method: str, url: str [, body: str [, headers: map [, timeout]]]) -> record
     * Generic HTTP request for any verb (GET, POST, PUT, DELETE, PATCH, ...).
     * headers must be a map{str -> str} of additional request headers.
     * timeout limits the whole exchange, in seconds; 0 or omitted = no limit.
     * Response record fields: status, status_text, body, headers.
     */
    net["http_request"] = [makeRespRecord](const std::vector<RhoValue>& args,
                                            SourceLocation loc) -> RhoValue {
        if (args.size() < 2 || args.size() > 5)
            throw ArgumentError::wrongCount("net.http_request", 2, args.size(), loc);
        const auto* method = rhoGetIf<std::string>(&args[0]);
        const auto* url    = rhoGetIf<std::string>(&args[1]);
        if (!method) throw TypeError("net.http_request: method must be a string", loc);
        if (!url)    throw TypeError("net.http_request: url must be a string", loc);

        std::string body;
        if (args.size() >= 3) {
            const auto* b = rhoGetIf<std::string>(&args[2]);
            if (!b) throw TypeError("net.http_request: body must be a string", loc);
            body = *b;
        }

        std::map<std::string, std::string> extra;
        if (args.size() >= 4) {
            const auto* hmap = std::get_if<std::shared_ptr<RhoMap>>(&args[3]);
            if (!hmap) throw TypeError("net.http_request: headers must be a map", loc);
            extra = toHeaderMap(**hmap);
        }
        const double timeout = args.size() == 5 ? toDouble(args[4]) : 0;

        try {
            HttpResponse response;
            {
                concurrency::Unlocked unlocked;
                response = performHttpRequest(*method, *url, body, extra, timeout);
            }
            return makeRespRecord(response);
        } catch (const std::exception& e) {
            throw RuntimeError(std::string("net.http_request: ") + e.what(), loc);
        }
    };

    /**
     * net.poll(handles: arr | vec [, timeout: float]) -> arr
     * Wait until a socket has data, a pending connection or was closed by the
     * peer.  timeout is in seconds; omitted or negative blocks indefinitely.
     * Returns the ready handles, empty on timeout.
     */
    net["poll"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.empty() || args.size() > 2)
            throw ArgumentError::wrongCount("net.poll", 1, args.size(), loc);

        std::vector<int64_t> handles;
        if (const auto* arr = std::get_if<std::shared_ptr<RhoArray>>(&args[0])) {
            for (size_t i = 0; i < (*arr)->size(); ++i)
                handles.push_back(toInt((*arr)->get(i)));
        } else if (const auto* vec = rhoGetIf<Eigen::VectorXd>(&args[0])) {
            for (Eigen::Index i = 0; i < vec->size(); ++i)
                handles.push_back(static_cast<int64_t>((*vec)[i]));
        } else {
            throw TypeError("net.poll: handles must be an arr or vec", loc);
        }
        if (handles.empty())
            throw RuntimeError("net.poll: no handles to wait on", loc);

        int timeoutMs = -1;
        if (args.size() == 2) {
            double secs = toDouble(args[1]);
            if (secs >= 0) timeoutMs = static_cast<int>(secs * 1000);
        }

        try {
            auto ready = std::make_shared<RhoArray>();
            for (int64_t handle : SocketManager::instance().pollSockets(handles, timeoutMs))
                ready->push(handle);
            return ready;
        } catch (const std::exception& e) {
            throw RuntimeError(std::string("net.poll: ") + e.what(), loc);
        }
    };

    /**
     * net.udp_socket([port: int]) -> int
     * Create a UDP socket. With a port it listens there; without one the
     * system picks an ephemeral port.
     */
    net["udp_socket"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() > 1)
            throw ArgumentError::wrongCount("net.udp_socket", 1, args.size(), loc);
        int port = args.empty() ? 0 : static_cast<int>(toInt(args[0]));
        int64_t h = SocketManager::instance().createUdpSocket(port);
        if (h < 0)
            throw RuntimeError("net.udp_socket: could not bind port " + std::to_string(port), loc);
        return h;
    };

    /**
     * net.send_to(handle: int, host: str, port: int, data: str) -> int
     * Send one datagram. Returns the bytes sent, or -1 on error.
     */
    net["send_to"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 4)
            throw ArgumentError::wrongCount("net.send_to", 4, args.size(), loc);
        const auto* host = rhoGetIf<std::string>(&args[1]);
        const auto* data = rhoGetIf<std::string>(&args[3]);
        if (!host) throw TypeError("net.send_to: host must be a string", loc);
        if (!data) throw TypeError("net.send_to: data must be a string", loc);
        return SocketManager::instance().sendTo(
            toInt(args[0]), *host, static_cast<int>(toInt(args[2])), *data);
    };

    /**
     * net.recv_from(handle: int, size: int) -> record{data, host, port}
     * Receive one datagram, truncated to size bytes. host is empty when the
     * call timed out or failed.
     */
    net["recv_from"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 2)
            throw ArgumentError::wrongCount("net.recv_from", 2, args.size(), loc);
        int64_t size = toInt(args[1]);
        if (size < 1 || size > MAX_DATAGRAM_SIZE)
            throw RuntimeError("net.recv_from: size must be between 1 and "
                               + std::to_string(MAX_DATAGRAM_SIZE), loc);
        Datagram datagram = SocketManager::instance().recvFrom(toInt(args[0]), size);
        auto rec = std::make_shared<RhoRecord>();
        rec->setField("data", datagram.data);
        rec->setField("host", datagram.host);
        rec->setField("port", int64_t(datagram.port));
        return rec;
    };

    /**
     * net.url_decode(text: str [, plus_as_space: bool]) -> str
     * plus_as_space defaults to true, as in query strings.
     */
    net["url_decode"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.empty() || args.size() > 2)
            throw ArgumentError::wrongCount("net.url_decode", 1, args.size(), loc);
        const auto* text = rhoGetIf<std::string>(&args[0]);
        if (!text) throw TypeError("net.url_decode: text must be a string", loc);
        bool plusAsSpace = true;
        if (args.size() == 2) {
            const auto* flag = std::get_if<bool>(&args[1]);
            if (!flag) throw TypeError("net.url_decode: plus_as_space must be a bool", loc);
            plusAsSpace = *flag;
        }
        return urlDecode(*text, plusAsSpace);
    };

    /** net.url_encode(text: str) -> str */
    net["url_encode"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1)
            throw ArgumentError::wrongCount("net.url_encode", 1, args.size(), loc);
        const auto* text = rhoGetIf<std::string>(&args[0]);
        if (!text) throw TypeError("net.url_encode: text must be a string", loc);
        return urlEncode(*text);
    };

    /**
     * net.http_read(handle: int [, timeout]) -> record
     * Read one request from a client accepted with net.accept().
     * timeout limits the whole request, in seconds; 0 or omitted = no limit.
     * Fields: method, path, query, version, headers, body, error.
     * On failure error describes the reason and method is empty.
     */
    net["http_read"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.empty() || args.size() > 2)
            throw ArgumentError::wrongCount("net.http_read", 1, args.size(), loc);
        SocketHandle* sh = SocketManager::instance().getHandle(toInt(args[0]));
        if (!sh || !sh->connected)
            throw RuntimeError("net.http_read: handle is not a connected socket", loc);
        const int fd = sh->fd;
        const double timeout = args.size() == 2 ? toDouble(args[1]) : 0;
        HttpRequest req;
        {
            concurrency::Unlocked unlocked;
            req = readHttpRequest(fd, timeout);
        }
        if ((sh = SocketManager::instance().getHandle(toInt(args[0]))))
            sh->headRequest = req.method == "HEAD";
        auto rec = std::make_shared<RhoRecord>();
        rec->setField("method",  req.method);
        rec->setField("path",    req.path);
        rec->setField("query",   req.query);
        rec->setField("version", req.version);
        rec->setField("body",    req.body);
        rec->setField("error",   req.error);
        auto hmap = std::make_shared<RhoMap>();
        for (const auto& [k, v] : req.headers) hmap->set(k, v);
        rec->setField("headers", RhoValue(hmap));
        return rec;
    };

    /**
     * net.http_respond(handle: int, status: int, body: str [, headers: map]) -> bool
     * Send a complete response. The connection still has to be closed with
     * net.close(). Returns false if the client is gone.
     */
    net["http_respond"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() < 3 || args.size() > 4)
            throw ArgumentError::wrongCount("net.http_respond", 3, args.size(), loc);
        SocketHandle* sh = SocketManager::instance().getHandle(toInt(args[0]));
        if (!sh || !sh->connected)
            throw RuntimeError("net.http_respond: handle is not a connected socket", loc);
        int64_t status = toInt(args[1]);
        if (status < 100 || status > 599)
            throw RuntimeError("net.http_respond: invalid status " + std::to_string(status), loc);
        const auto* body = rhoGetIf<std::string>(&args[2]);
        if (!body) throw TypeError("net.http_respond: body must be a string", loc);

        std::map<std::string, std::string> headers;
        if (args.size() == 4) {
            const auto* hmap = std::get_if<std::shared_ptr<RhoMap>>(&args[3]);
            if (!hmap) throw TypeError("net.http_respond: headers must be a map", loc);
            headers = toHeaderMap(**hmap);
        }

        try {
            const std::string response = buildHttpResponse(static_cast<int>(status), *body,
                                                           headers, sh->headRequest);
            const int fd = sh->fd;
            concurrency::Unlocked unlocked;
            return sendAll(fd, response);
        } catch (const std::exception& e) {
            throw RuntimeError(std::string("net.http_respond: ") + e.what(), loc);
        }
    };
}

#endif // RHODESIA_NETWORK_MODULE_HPP
