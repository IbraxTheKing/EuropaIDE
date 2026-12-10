#include "europa/rpc/stdio.hpp"

#include <cstdio>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>

#include <cerrno>
#include <csignal>
#endif

#include "europa/rpc/framing.hpp"

namespace eu::rpc {

std::shared_ptr<Peer> stdio_peer() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#else
    std::signal(SIGPIPE, SIG_IGN);
#endif
    return Peer::create([](std::string_view message) {
        const std::string f = frame(message);
        if (std::fwrite(f.data(), 1, f.size(), stdout) != f.size()) return false;
        return std::fflush(stdout) == 0;
    });
}

int run_stdio(Peer& peer) {
    FrameReader reader;
    char buf[16384];
    for (;;) {
        // read/_read rendent ce qui est disponible (fread attendrait de
        // remplir tout le tampon).
#ifdef _WIN32
        const int n = _read(0, buf, sizeof buf);
#else
        const ssize_t n = ::read(0, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
#endif
        if (n <= 0) break;
        reader.feed(std::string_view(buf, static_cast<std::size_t>(n)));
        while (auto message = reader.next()) peer.receive(*message);
        if (reader.corrupted()) {
            peer.close("flux corrompu");
            return 1;
        }
    }
    peer.close("fin de stdin");
    return 0;
}

}  // namespace eu::rpc
