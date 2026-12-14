// Programme de test des taches : execute ses arguments dans l'ordre.
//   out:texte   ligne sur stdout        err:texte  ligne sur stderr
//   sleep:ms    attente                 exit:n     code de sortie
//   stdin       recopie stdin sur stdout
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto colon = a.find(':');
        const std::string op = a.substr(0, colon);
        const std::string v = colon == std::string::npos ? std::string() : a.substr(colon + 1);
        if (op == "out") {
            std::printf("%s\n", v.c_str());
            std::fflush(stdout);
        } else if (op == "err") {
            std::fprintf(stderr, "%s\n", v.c_str());
            std::fflush(stderr);
        } else if (op == "sleep") {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(v.c_str())));
        } else if (op == "exit") {
            return std::atoi(v.c_str());
        } else if (op == "stdin") {
            std::string line;
            while (std::getline(std::cin, line)) std::printf("lu %s\n", line.c_str());
            std::fflush(stdout);
        }
    }
    return 0;
}
