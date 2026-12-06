// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// A UDP socket, for the DSU motion client (input/dsu_client.cpp). Windows: Winsock
// (platform/win32/net.cpp); Linux: BSD sockets (platform/linux/net.cpp).
#include <cstddef>
#include <cstdint>
#include <string>

struct UdpSocket;

// A socket on any local port (nullptr: none could be made)
UdpSocket* Udp_Open();
void Udp_Close(UdpSocket* s);
// Sends one datagram to host:port (a name or an address; names are looked up once and kept).
// false when the host can't be found or the send fails.
bool Udp_SendTo(UdpSocket* s, const std::string& host, uint16_t port, const void* data, size_t len);
// Waits up to timeoutMs for a datagram: its length, 0 on timeout, -1 on an error. from: the
// sender as "address:port".
int Udp_Recv(UdpSocket* s, void* buf, size_t size, int timeoutMs, std::string* from = nullptr);
