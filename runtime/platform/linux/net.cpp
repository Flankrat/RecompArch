// SPDX-License-Identifier: GPL-2.0-only
// UDP sockets on Linux: BSD sockets (platform/net.h).
#include "../net.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <map>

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
