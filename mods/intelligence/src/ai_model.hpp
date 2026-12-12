#pragma once

// Mod Intelligence : modele de donnees, sans E/S (teste seul).
//
// Le Mod parle a un point d'acces compatible OpenAI (/v1/chat/completions en
// flux SSE) : serveur llama.cpp lance par le Mod, Ollama, LM Studio ou un
// service distant. Les requetes passent par curl, dont la configuration
// (URL, en-tetes, corps) est ecrite sur son entree standard : la cle d'API
// n'apparait jamais dans la ligne de commande.

#include <cstdint>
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
    int port = 8012;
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
    // « endpoint » figure dans les parametres (serveur choisi par l'utilisateur).
    bool endpoint_set = false;
    // Completion en ligne (texte fantome dans l'editeur, Tab pour accepter).
    bool inline_completion = true;
    int inline_max_lines = 6;
    // Langue des commentaires generes.
    std::string comment_language = "français";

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

// Corps de /chat/completions (stream = true par defaut).
[[nodiscard]] Json chat_request(const Settings& s, const std::vector<Message>& messages, bool stream = true);
// Texte d'une reponse /chat/completions non fluide.
[[nodiscard]] std::string chat_content(const Json& response);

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

// ── Modeles locaux telechargeables depuis l'IDE ──

struct CatalogModel {
    std::string id;
    std::string label;
    std::string description;
    std::string file;  // nom du fichier GGUF
    std::string url;
    std::uint64_t bytes = 0;  // taille du fichier
};

// Petits modeles de code (completion par remplissage + conversation).
[[nodiscard]] const std::vector<CatalogModel>& catalog();
// Modele du catalogue par identifiant ou nom de fichier.
[[nodiscard]] const CatalogModel* find_model(std::string_view id_or_file);

// Version de llama.cpp telechargee (archives officielles de GitHub).
inline constexpr std::string_view kLlamaBuild = "b12359";

struct Archive {
    std::string url;
    std::string file;
};

// Archive de llama.cpp pour `platform` (linux-x64, windows-arm64…) ;
// nullopt si aucune n'est publiee pour cette plateforme.
[[nodiscard]] std::optional<Archive> llama_archive(std::string_view platform, std::string_view build = kLlamaBuild);

// Dossier des composants telecharges (partage avec les autres Mods).
[[nodiscard]] std::filesystem::path components_dir();

// « 676 Mo », « 1,1 Go ».
[[nodiscard]] std::string human_size(std::uint64_t bytes);

// Ou trouver le serveur et le modele.
enum class BackendKind {
    None,         // rien de configure : proposer le telechargement
    LocalServer,  // llama-server lance par le Mod
    Endpoint,     // point d'acces choisi par l'utilisateur (Ollama…)
};

struct Backend {
    BackendKind kind = BackendKind::None;
    std::string server;  // executable llama-server
    std::string model;   // fichier GGUF
    std::string label;   // nom affiche du modele
};

// Parametres d'abord (server.model, puis endpoint), puis le modele
// telecharge (avec le llama-server telecharge, sinon celui du PATH).
[[nodiscard]] Backend resolve_backend(const Settings& s, const std::optional<std::filesystem::path>& downloaded_server,
                                      const std::optional<std::filesystem::path>& downloaded_model);

// ── Completion en ligne ──

// Corps de /infill (llama.cpp) : remplissage entre prefixe et suffixe.
[[nodiscard]] Json infill_request(std::string_view prefix, std::string_view suffix, int n_predict);
// Corps de /completions (OpenAI : prompt + suffix) pour les autres serveurs.
[[nodiscard]] Json fim_completion_request(const Settings& s, std::string_view prefix, std::string_view suffix, int n_predict);
// Texte d'une reponse /infill ou /completions.
[[nodiscard]] std::string completion_text(const Json& response);
// Nettoie une proposition : fins de ligne, lignes vides finales, au plus
// `max_lines` lignes ; retire la fin de ligne deja presente apres le curseur
// (`line_rest`, par exemple « ) ») ; vide si rien d'utile.
[[nodiscard]] std::string clean_inline(std::string_view text, std::string_view line_rest, std::size_t max_lines);

// ── Documentation generee ──

// Conversation qui demande la documentation d'une fonction (kind =
// "function") ou le resume d'un fichier ("file"), en texte brut.
[[nodiscard]] std::vector<Message> doc_messages(std::string_view kind, std::string_view language, std::string_view name,
                                                std::string_view code, std::string_view comment_language);
// Retire balises de code, marques de commentaire et code recopie ; au plus
// `max_lines` lignes.
[[nodiscard]] std::string clean_doc(std::string_view text, std::size_t max_lines = 12);

// Extrait de code joint a la conversation (fonction ou fichier).
struct Snippet {
    std::string title;  // « fonction add (main.py) »
    std::string language;
    std::string code;
};

// Etat de l'installation d'un modele local.
struct SetupState {
    bool needed = false;        // aucun modele configure
    bool show_models = false;   // liste des modeles affichee a la demande
    std::string downloading;    // id du modele en cours de telechargement
    std::string progress;       // ligne de progression
    std::string installed;      // id du modele installe
    std::string error;          // echec du dernier telechargement
};

struct ChatState {
    SetupState setup;
    std::optional<Snippet> snippet;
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
