// Enfant des tests de europa::process.
//   test_child echo        recopie stdin sur stdout
//   test_child env NOM     ecrit la variable NOM
//   test_child pwd         ecrit le dossier courant
//   test_child exit N      ecrit "out" et "err", sort avec le code N
//   test_child sleep       attend indefiniment
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "echo") {
        char buf[4096];
        std::size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, stdin)) > 0) std::fwrite(buf, 1, n, stdout);
        return 0;
    }
    if (cmd == "env" && argc > 2) {
        const char* v = std::getenv(argv[2]);
        std::fputs(v ? v : "(absent)", stdout);
        return 0;
    }
    if (cmd == "pwd") {
        std::fputs(std::filesystem::current_path().filename().string().c_str(), stdout);
        return 0;
    }
    if (cmd == "exit" && argc > 2) {
        std::fputs("out", stdout);
        std::fputs("err", stderr);
        return std::atoi(argv[2]);
    }
    if (cmd == "sleep") {
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return 64;
}
