#pragma once
// BSD-socket includes for the room-code lobby, shared by Windows (Winsock2), Linux and macOS.
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t_compat;
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
typedef socklen_t socklen_t_compat;
#endif
