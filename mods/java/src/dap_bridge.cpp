#include "dap_bridge.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
#define EU_CLOSE closesocket
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
#define EU_CLOSE close
constexpr socket_t INVALID_SOCKET = -1;
#endif

namespace eu::javamod {

namespace {

socket_t connect_to(const std::string& host, int port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0) return INVALID_SOCKET;
    socket_t s = INVALID_SOCKET;
    // L'adaptateur peut mettre un instant a ecouter : quelques essais.
    for (int attempt = 0; attempt < 50 && s == INVALID_SOCKET; ++attempt) {
        for (addrinfo* p = res; p; p = p->ai_next) {
            socket_t c = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (c == INVALID_SOCKET) continue;
            if (connect(c, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) {
                s = c;
                break;
            }
            EU_CLOSE(c);
        }
        if (s == INVALID_SOCKET) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    freeaddrinfo(res);
    if (s != INVALID_SOCKET) {
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    }
    return s;
}

}  // namespace

int run_dap_bridge(const std::string& host, int port) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 2;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    const socket_t s = connect_to(host, port);
    if (s == INVALID_SOCKET) {
        std::fprintf(stderr, "Connexion impossible a l'adaptateur de debogage %s:%d\n", host.c_str(), port);
        return 1;
    }
    // stdin -> socket ; a la fin de stdin, fermeture en ecriture.
    std::thread up([s] {
        char buf[16384];
        for (;;) {
            // read() rend ce qui est disponible (fread attendrait un tampon plein).
#ifdef _WIN32
            const int r = _read(0, buf, sizeof buf);
#else
            const auto r = read(0, buf, sizeof buf);
#endif
            if (r <= 0) break;
            const auto n = static_cast<std::size_t>(r);
            std::size_t sent = 0;
            while (sent < n) {
                const auto k = send(s, buf + sent, static_cast<int>(n - sent), 0);
                if (k <= 0) return;
                sent += static_cast<std::size_t>(k);
            }
        }
#ifdef _WIN32
        shutdown(s, SD_SEND);
#else
        shutdown(s, SHUT_WR);
#endif
    });
    char buf[16384];
    for (;;) {
        const auto n = recv(s, buf, sizeof buf, 0);
        if (n <= 0) break;
#ifdef _WIN32
        if (_write(1, buf, static_cast<unsigned>(n)) < 0) break;
#else
        std::size_t done = 0;
        while (done < static_cast<std::size_t>(n)) {
            const auto w = write(1, buf + done, static_cast<std::size_t>(n) - done);
            if (w <= 0) break;
            done += static_cast<std::size_t>(w);
        }
#endif
    }
    EU_CLOSE(s);
    // L'adaptateur a ferme : inutile d'attendre stdin.
    up.detach();
    std::fflush(stdout);
    std::_Exit(0);
}

}  // namespace eu::javamod
