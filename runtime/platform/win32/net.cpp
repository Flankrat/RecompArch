// SPDX-License-Identifier: GPL-2.0-only
// UDP sockets on Windows: Winsock (platform/net.h).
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

UdpSocket* Udp_Open()
{
    // Winsock is started once for the program (WSAStartup counts; it is never stopped)
    static const bool started = [] {
        WSADATA w;
        return WSAStartup(MAKEWORD(2, 2), &w) == 0;
    }();
    if (!started) return nullptr;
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
