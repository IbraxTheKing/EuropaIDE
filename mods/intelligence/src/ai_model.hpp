#pragma once

// Mod Intelligence : modele de donnees, sans E/S (teste seul).
//
// Le Mod parle a un point d'acces compatible OpenAI (/v1/chat/completions en
// flux SSE) : serveur llama.cpp lance par le Mod, Ollama, LM Studio ou un
// service distant. Les requetes passent par curl, dont la configuration
// (URL, en-tetes, corps) est ecrite sur son entree standard : la cle d'API
// n'apparait jamais dans la ligne de commande.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "europa/base/json.hpp"

namespace eu::ai {

struct ServerSettings {
    std::string path = "llama-server";
    std::string model;  // fichier GGUF ; vide = pas de serveur lance
    int port = 8080;
    std::vector<std::string> args;
};

struct Settings {
    std::string endpoint = "http://127.0.0.1:8080/v1";
    std::string model;
    std::string api_key_env;
    std::string system_prompt;
    int max_tokens = 1024;
    double temperature = 0.2;
    std::string curl = "curl";
    ServerSettings server;

    [[nodiscard]] bool launches_server() const { return !server.model.empty(); }
    // Point d'acces effectif (celui du serveur lance, le cas echeant).
    [[nodiscard]] std::string base_url() const;
};

[[nodiscard]] Settings parse_settings(const Json& s);

struct Message {
    std::string role;  // "user" | "assistant"
    std::string content;
};

inline constexpr std::string_view kDefaultSystemPrompt =
    "Tu es l'assistant de code d'EuropaIDE. Réponds dans la langue de l'utilisateur, "
    "de façon concise, avec des blocs de code Markdown quand c'est utile.";

// Corps de /chat/completions (stream = true).
[[nodiscard]] Json chat_request(const Settings& s, const std::vector<Message>& messages);

// Configuration curl (option -K -) : URL, en-tetes et corps.
[[nodiscard]] std::string curl_config(std::string_view url, std::string_view api_key, const std::optional<Json>& body);

// Echappement d'une valeur entre guillemets dans une configuration curl.
[[nodiscard]] std::string curl_quote(std::string_view s);

// Lecteur de flux SSE (Server-Sent Events) d'OpenAI : recoit les octets au
// fil de l'eau, extrait le texte des deltas.
class SseReader {
public:
    // Ajoute des octets ; renvoie le texte nouveau des reponses.
    std::string feed(std::string_view bytes);
    // Fin du flux : traite une derniere ligne sans fin de ligne.
    std::string finish();
    [[nodiscard]] bool done() const { return done_; }
    // Message d'erreur du serveur (objet "error" dans le flux ou corps JSON).
    [[nodiscard]] std::string error() const;
    // Lignes hors evenements (corps d'erreur HTTP non SSE).
    [[nodiscard]] const std::string& other() const { return other_; }

private:
    std::string line(std::string_view l);
    std::string buffer_;
    std::string other_;
    std::string error_;
    bool done_ = false;
};

// Message d'erreur lisible a partir du code de sortie de curl.
[[nodiscard]] std::string curl_error(int exit_code, std::string_view base_url, std::string_view server_error);

// Identifiants des modeles d'une reponse /models.
[[nodiscard]] std::vector<std::string> model_ids(const Json& models);

// Question avec le fichier joint (tronque au-dela de `max_bytes`).
[[nodiscard]] std::string with_attachment(std::string_view question, std::string_view file_name,
                                          std::string_view content, std::size_t max_bytes = 32 * 1024);

// Coupe le texte en lignes d'au plus `width` caracteres (mots entiers quand
// c'est possible ; les blocs de code ne sont pas reformates, seulement coupes).
[[nodiscard]] std::vector<std::string> wrap(std::string_view text, std::size_t width);

struct ChatState {
    std::vector<Message> messages;
    std::string streaming;  // reponse en cours
    bool busy = false;
    std::string status;     // ligne d'etat (modele, erreur…)
    std::optional<std::filesystem::path> attachment;
    std::optional<std::filesystem::path> last_opened;
};

// Contenu de la vue intelligence.chat.
[[nodiscard]] Json build_view(const ChatState& st, bool clear_input);

}  // namespace eu::ai
