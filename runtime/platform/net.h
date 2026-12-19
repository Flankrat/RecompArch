// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A UDP socket, for the DSU motion client (input/dsu_client.cpp), and TCP for the GBA link
// cable (hw/si.cpp). Windows: Winsock (platform/win32/net.cpp); Linux and Android: BSD sockets
// (platform/linux/net.cpp).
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

// TCP: a listener on a port of every address of this computer, and the connections it takes.
// Everything is non-blocking.
struct TcpListener;
struct TcpSocket;
TcpListener* Tcp_Listen(uint16_t port);   // nullptr: the port couldn't be had
void Tcp_CloseListener(TcpListener* l);
TcpSocket* Tcp_Accept(TcpListener* l);    // a connection waiting to be taken (nullptr: none)
void Tcp_Close(TcpSocket* s);
// Sends what it can: the bytes sent, -1 when the connection is gone
int Tcp_Send(TcpSocket* s, const void* data, size_t len);
// Waits up to timeoutMs (0: not at all) for data: the bytes received (up to size), 0 when there
// are none yet, -1 when the connection is gone
int Tcp_Recv(TcpSocket* s, void* buf, size_t size, int timeoutMs);
