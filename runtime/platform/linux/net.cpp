// SPDX-License-Identifier: GPL-3.0-or-later
// UDP and TCP sockets on Linux and Android: BSD sockets (platform/net.h).
#include "../net.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <fcntl.h>

#include <cerrno>
#include <map>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0   // (macOS: the socket has SO_NOSIGPIPE instead, see where it is made)
#endif

struct UdpSocket
{
    int s = -1;
    std::map<std::string, sockaddr_in> resolved;   // "host:port" -> address, looked up once
};

UdpSocket* Udp_Open()
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return nullptr;
    sockaddr_in any{};
    any.sin_family = AF_INET;
    if (bind(s, (sockaddr*)&any, sizeof(any)) != 0)
    {
        close(s);
        return nullptr;
    }
    auto* u = new UdpSocket;
    u->s = s;
    return u;
}

void Udp_Close(UdpSocket* u)
{
    if (!u) return;
    close(u->s);
    delete u;
}

bool Udp_SendTo(UdpSocket* u, const std::string& host, uint16_t port, const void* data, size_t len)
{
    if (!u) return false;
    std::string key = host + ":" + std::to_string(port);
    auto it = u->resolved.find(key);
    if (it == u->resolved.end())
    {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return false;
        sockaddr_in a = *(sockaddr_in*)res->ai_addr;
        freeaddrinfo(res);
        it = u->resolved.emplace(key, a).first;
    }
    return sendto(u->s, data, len, 0, (const sockaddr*)&it->second, sizeof(sockaddr_in)) == (ssize_t)len;
}

int Udp_Recv(UdpSocket* u, void* buf, size_t size, int timeoutMs, std::string* from)
{
    if (!u) return -1;
    pollfd p{ u->s, POLLIN, 0 };
    int r = poll(&p, 1, timeoutMs);
    if (r == 0) return 0;
    if (r < 0) return errno == EINTR ? 0 : -1;
    sockaddr_in src{};
    socklen_t srcLen = sizeof(src);
    ssize_t n = recvfrom(u->s, buf, size, 0, (sockaddr*)&src, &srcLen);
    // (a server that isn't running answers with "port unreachable", reported here: not an
    // error of this socket)
    if (n < 0) return errno == ECONNREFUSED ? 0 : -1;
    if (from)
    {
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &src.sin_addr, ip, sizeof(ip));
        *from = std::string(ip) + ":" + std::to_string(ntohs(src.sin_port));
    }
    return (int)n;
}

// ---- TCP

struct TcpListener { int s = -1; };
struct TcpSocket { int s = -1; };

TcpListener* Tcp_Listen(uint16_t port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return nullptr;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));   // (a port just closed can be had again)
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(s, (sockaddr*)&a, sizeof(a)) != 0 || listen(s, 4) != 0)
    {
        close(s);
        return nullptr;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    return new TcpListener{ s };
}

void Tcp_CloseListener(TcpListener* l)
{
    if (!l) return;
    close(l->s);
    delete l;
}

TcpSocket* Tcp_Accept(TcpListener* l)
{
    if (!l) return nullptr;
    int c = accept(l->s, nullptr, nullptr);
    if (c < 0) return nullptr;
    fcntl(c, F_SETFL, fcntl(c, F_GETFL) | O_NONBLOCK);
    int one = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));   // (small messages go at once)
#ifdef SO_NOSIGPIPE
    setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));   // (macOS's way of MSG_NOSIGNAL, Tcp_Send)
#endif
    return new TcpSocket{ c };
}

void Tcp_Close(TcpSocket* s)
{
    if (!s) return;
    close(s->s);
    delete s;
}

int Tcp_Send(TcpSocket* s, const void* data, size_t len)
{
    ssize_t n = send(s->s, data, len, MSG_NOSIGNAL);   // (no SIGPIPE when the other side has gone)
    if (n >= 0) return (int)n;
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
}

int Tcp_Recv(TcpSocket* s, void* buf, size_t size, int timeoutMs)
{
    if (timeoutMs > 0)
    {
        pollfd p{ s->s, POLLIN, 0 };
        poll(&p, 1, timeoutMs);
    }
    ssize_t n = recv(s->s, buf, size, 0);
    if (n > 0) return (int)n;
    if (n == 0) return -1;   // (the other side closed it)
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
}
