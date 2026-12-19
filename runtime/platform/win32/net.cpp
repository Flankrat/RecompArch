// SPDX-License-Identifier: GPL-3.0-or-later
// UDP and TCP sockets on Windows: Winsock (platform/net.h).
#include "../net.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <map>
#include <mutex>

struct UdpSocket
{
    SOCKET s = INVALID_SOCKET;
    std::map<std::string, sockaddr_in> resolved;   // "host:port" -> address, looked up once
};

// Winsock is started once for the program (WSAStartup counts; it is never stopped)
static bool StartWinsock()
{
    static const bool started = [] {
        WSADATA w;
        return WSAStartup(MAKEWORD(2, 2), &w) == 0;
    }();
    return started;
}

UdpSocket* Udp_Open()
{
    if (!StartWinsock()) return nullptr;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return nullptr;
    sockaddr_in any{};
    any.sin_family = AF_INET;
    if (bind(s, (sockaddr*)&any, sizeof(any)) != 0)
    {
        closesocket(s);
        return nullptr;
    }
    auto* u = new UdpSocket;
    u->s = s;
    return u;
}

void Udp_Close(UdpSocket* u)
{
    if (!u) return;
    closesocket(u->s);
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
    return sendto(u->s, (const char*)data, (int)len, 0, (const sockaddr*)&it->second, sizeof(sockaddr_in)) == (int)len;
}

int Udp_Recv(UdpSocket* u, void* buf, size_t size, int timeoutMs, std::string* from)
{
    if (!u) return -1;
    fd_set set;
    FD_ZERO(&set);
    FD_SET(u->s, &set);
    timeval tv{ timeoutMs / 1000, (timeoutMs % 1000) * 1000 };
    int r = select(0, &set, nullptr, nullptr, &tv);
    if (r == 0) return 0;
    if (r < 0) return -1;
    sockaddr_in src{};
    int srcLen = sizeof(src);
    int n = recvfrom(u->s, (char*)buf, (int)size, 0, (sockaddr*)&src, &srcLen);
    // (a server that isn't running answers a send with "port unreachable", which Windows
    // reports on the next receive: not an error of this socket)
    if (n < 0) return WSAGetLastError() == WSAECONNRESET ? 0 : -1;
    if (from)
    {
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &src.sin_addr, ip, sizeof(ip));
        *from = std::string(ip) + ":" + std::to_string(ntohs(src.sin_port));
    }
    return n;
}

// ---- TCP

struct TcpListener { SOCKET s = INVALID_SOCKET; };
struct TcpSocket { SOCKET s = INVALID_SOCKET; };

static void NonBlocking(SOCKET s)
{
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}

TcpListener* Tcp_Listen(uint16_t port)
{
    if (!StartWinsock()) return nullptr;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return nullptr;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(s, (sockaddr*)&a, sizeof(a)) != 0 || listen(s, 4) != 0)
    {
        closesocket(s);
        return nullptr;
    }
    NonBlocking(s);
    return new TcpListener{ s };
}

void Tcp_CloseListener(TcpListener* l)
{
    if (!l) return;
    closesocket(l->s);
    delete l;
}

TcpSocket* Tcp_Accept(TcpListener* l)
{
    if (!l) return nullptr;
    SOCKET c = accept(l->s, nullptr, nullptr);
    if (c == INVALID_SOCKET) return nullptr;
    NonBlocking(c);
    BOOL one = TRUE;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));   // (small messages go at once)
    return new TcpSocket{ c };
}

void Tcp_Close(TcpSocket* s)
{
    if (!s) return;
    closesocket(s->s);
    delete s;
}

int Tcp_Send(TcpSocket* s, const void* data, size_t len)
{
    int n = send(s->s, (const char*)data, (int)len, 0);
    if (n >= 0) return n;
    return WSAGetLastError() == WSAEWOULDBLOCK ? 0 : -1;
}

int Tcp_Recv(TcpSocket* s, void* buf, size_t size, int timeoutMs)
{
    if (timeoutMs > 0)
    {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(s->s, &set);
        timeval tv{ timeoutMs / 1000, (timeoutMs % 1000) * 1000 };
        select(0, &set, nullptr, nullptr, &tv);
    }
    int n = recv(s->s, (char*)buf, (int)size, 0);
    if (n > 0) return n;
    if (n == 0) return -1;   // (the other side closed it)
    return WSAGetLastError() == WSAEWOULDBLOCK ? 0 : -1;
}
