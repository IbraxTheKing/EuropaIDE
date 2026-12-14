// Faux curl pour les tests : lit la configuration (-K -) sur stdin, la note
// dans FAKE_CURL_LOG (avec les arguments), et repond selon l'URL :
//   …/models            liste de modeles
//   …/chat/completions  reponse en flux SSE (« Bonjour ! »), ou JSON si
//                       "stream": false (documentation)
//   …/completions       completion par remplissage (« a + b) »)
//   hote « refused »    code 7 (connexion refusee)
//   hote « broken »     erreur HTTP (code 22, corps JSON)
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main(int argc, char** argv) {
    std::string config((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    std::string args;
    for (int i = 1; i < argc; ++i) args += std::string(i > 1 ? " " : "") + argv[i];
    if (const char* log = std::getenv("FAKE_CURL_LOG")) {
        std::ofstream(log, std::ios::app) << "ARGS " << args << "\n" << config << "----\n";
    }
    if (config.find("refused") != std::string::npos) {
        std::fputs("curl: (7) Failed to connect\n", stderr);
        return 7;
    }
    if (config.find("broken") != std::string::npos) {
        std::fputs("{\"error\":{\"message\":\"model not found\"}}", stdout);
        return 22;
    }
    if (config.find("/models\"") != std::string::npos) {
        std::fputs("{\"object\":\"list\",\"data\":[{\"id\":\"qwen2.5-coder-7b\"}]}", stdout);
        return 0;
    }
    if (config.find("/chat/completions\"") != std::string::npos && config.find("\\\"stream\\\":false") != std::string::npos) {
        std::fputs("{\"choices\":[{\"message\":{\"content\":\"```\\n/** Additionne a et b. */\\n```\\n@param a premier terme\"}}]}", stdout);
        return 0;
    }
    if (config.find("/completions\"") != std::string::npos && config.find("/chat/") == std::string::npos) {
        std::fputs("{\"choices\":[{\"text\":\"a + b)\\n\"}]}", stdout);
        return 0;
    }
    if (config.find("/chat/completions\"") != std::string::npos) {
        std::fputs("data: {\"choices\":[{\"delta\":{\"role\":\"assistant\"}}]}\n\n", stdout);
        std::fputs("data: {\"choices\":[{\"delta\":{\"content\":\"Bon\"}}]}\n\n", stdout);
        std::fflush(stdout);
        std::fputs("data: {\"choices\":[{\"delta\":{\"content\":\"jour !\"}}]}\r\n\r\n", stdout);
        std::fputs("data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n", stdout);
        return 0;
    }
    return 3;
}
