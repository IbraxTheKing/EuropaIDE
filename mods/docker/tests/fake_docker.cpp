// Faux docker pour les tests : repond a version, ps, images, volume ls,
// logs, et note les autres commandes dans le fichier FAKE_DOCKER_LOG.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
    std::string args;
    for (int i = 1; i < argc; ++i) args += std::string(i > 1 ? " " : "") + argv[i];
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "version") {
        std::puts("27.1.0");
    } else if (cmd == "ps") {
        std::fputs("0123456789abcdef\tweb\tnginx:latest\trunning\tUp 2 minutes\n"
                   "fedcba9876543210\tdb\tpostgres:16\texited\tExited (0) 1 hour ago\n",
                   stdout);
    } else if (cmd == "images") {
        std::fputs("nginx\tlatest\tsha256:aaa\t187MB\n<none>\t<none>\tsha256:bbb\t12MB\n", stdout);
    } else if (cmd == "volume") {
        std::fputs("donnees\tlocal\n", stdout);
    } else if (cmd == "logs") {
        std::puts("ligne de journal");
    } else if (cmd == "rmi") {
        std::fputs("image utilisee\n", stderr);
        return 1;
    }
    if (const char* log = std::getenv("FAKE_DOCKER_LOG")) {
        std::ofstream(log, std::ios::app) << args << "\n";
    }
    return 0;
}
