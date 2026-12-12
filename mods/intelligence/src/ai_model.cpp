#include "ai_model.hpp"

#include <algorithm>
#include <cstdio>

#include "europa/base/path.hpp"
#include "europa/process/process.hpp"

namespace eu::ai {

namespace {

std::string str(const Json& j, const char* key, std::string fallback = {}) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : fallback;
}

// Nombre de caracteres (points de code) d'une chaine UTF-8.
std::size_t chars(std::string_view s) {
    return static_cast<std::size_t>(std::count_if(s.begin(), s.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

// Octet ou commence le caractere numero `n`.
std::size_t byte_of_char(std::string_view s, std::size_t n) {
    std::size_t seen = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            if (seen == n) return i;
            ++seen;
        }
    }
    return s.size();
}

std::string trim_right_slash(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

}  // namespace

std::string Settings::base_url() const {
    if (launches_server()) return "http://127.0.0.1:" + std::to_string(server.port) + "/v1";
    return trim_right_slash(endpoint);
}

Settings parse_settings(const Json& j) {
    Settings s;
    if (!j.is_object()) return s;
    s.endpoint_set = j.contains("endpoint") && j["endpoint"].is_string() && !j["endpoint"].get<std::string>().empty();
    s.endpoint = str(j, "endpoint", s.endpoint);
    if (auto it = j.find("inlineCompletion"); it != j.end() && it->is_boolean()) s.inline_completion = it->get<bool>();
    if (auto it = j.find("inlineMaxLines"); it != j.end() && it->is_number_integer()) s.inline_max_lines = std::clamp(it->get<int>(), 1, 30);
    s.comment_language = str(j, "commentLanguage", s.comment_language);
    s.model = str(j, "model");
    s.api_key_env = str(j, "apiKeyEnv");
    s.system_prompt = str(j, "systemPrompt");
    if (auto it = j.find("maxTokens"); it != j.end() && it->is_number_integer()) s.max_tokens = std::max(1, it->get<int>());
    if (auto it = j.find("temperature"); it != j.end() && it->is_number()) s.temperature = it->get<double>();
    s.curl = str(j, "curlPath", s.curl);
    if (auto it = j.find("server"); it != j.end() && it->is_object()) {
        s.server.path = str(*it, "path", s.server.path);
        s.server.model = str(*it, "model");
        if (auto p = it->find("port"); p != it->end() && p->is_number_integer()) s.server.port = p->get<int>();
        if (auto a = it->find("args"); a != it->end() && a->is_array()) {
            for (const auto& x : *a) {
                if (x.is_string()) s.server.args.push_back(x.get<std::string>());
            }
        }
    }
    return s;
}

Json chat_request(const Settings& s, const std::vector<Message>& messages, bool stream) {
    Json msgs = Json::array();
    msgs.push_back({{"role", "system"}, {"content", s.system_prompt.empty() ? std::string(kDefaultSystemPrompt) : s.system_prompt}});
    for (const auto& m : messages) msgs.push_back({{"role", m.role}, {"content", m.content}});
    Json body{{"messages", std::move(msgs)}, {"stream", stream}, {"max_tokens", s.max_tokens}, {"temperature", s.temperature}};
    if (!s.model.empty()) body["model"] = s.model;
    return body;
}

std::string chat_content(const Json& r) {
    if (auto ch = r.find("choices"); ch != r.end() && ch->is_array() && !ch->empty()) {
        const auto& c0 = (*ch)[0];
        if (auto m = c0.find("message"); m != c0.end() && m->is_object()) return str(*m, "content");
        return str(c0, "text");
    }
    return {};
}

std::string curl_quote(std::string_view s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c;
        }
    }
    out += '"';
    return out;
}

std::string curl_config(std::string_view url, std::string_view api_key, const std::optional<Json>& body) {
    std::string c = "url = " + curl_quote(url) + "\n";
    c += "header = \"Accept: text/event-stream, application/json\"\n";
    if (!api_key.empty()) c += "header = " + curl_quote("Authorization: Bearer " + std::string(api_key)) + "\n";
    if (body) {
        c += "header = \"Content-Type: application/json\"\n";
        c += "data-binary = " + curl_quote(body->dump()) + "\n";
    }
    return c;
}

std::string SseReader::feed(std::string_view bytes) {
    buffer_.append(bytes);
    std::string text;
    std::size_t start = 0;
    for (;;) {
        const auto nl = buffer_.find('\n', start);
        if (nl == std::string::npos) break;
        std::string_view l(buffer_.data() + start, nl - start);
        if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
        text += line(l);
        start = nl + 1;
    }
    buffer_.erase(0, start);
    return text;
}

std::string SseReader::finish() {
    std::string rest = std::move(buffer_);
    buffer_.clear();
    return rest.empty() ? std::string() : line(rest);
}

std::string SseReader::line(std::string_view l) {
    if (l.empty() || l.front() == ':') return {};
    if (!l.starts_with("data:")) {
        other_.append(l);
        other_ += '\n';
        return {};
    }
    l.remove_prefix(5);
    while (!l.empty() && l.front() == ' ') l.remove_prefix(1);
    if (l == "[DONE]") {
        done_ = true;
        return {};
    }
    Json j = Json::parse(l, nullptr, false);
    if (j.is_discarded()) return {};
    if (auto e = j.find("error"); e != j.end()) {
        error_ = e->is_object() ? str(*e, "message", e->dump()) : e->is_string() ? e->get<std::string>() : e->dump();
        return {};
    }
    std::string out;
    if (auto ch = j.find("choices"); ch != j.end() && ch->is_array() && !ch->empty()) {
        const auto& c0 = (*ch)[0];
        if (auto d = c0.find("delta"); d != c0.end() && d->is_object()) {
            out = str(*d, "content");
        } else if (auto m = c0.find("message"); m != c0.end() && m->is_object()) {
            out = str(*m, "content");  // reponse non fluide
        }
        if (auto f = c0.find("finish_reason"); f != c0.end() && f->is_string()) done_ = true;
    }
    return out;
}

std::string SseReader::error() const {
    if (!error_.empty()) return error_;
    if (other_.empty()) return {};
    Json j = Json::parse(other_, nullptr, false);
    if (!j.is_discarded() && j.is_object()) {
        if (auto e = j.find("error"); e != j.end()) {
            if (e->is_object()) return str(*e, "message", e->dump());
            if (e->is_string()) return e->get<std::string>();
        }
        if (auto m = j.find("message"); m != j.end() && m->is_string()) return m->get<std::string>();
    }
    std::string t = other_;
    while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
    return t.size() > 300 ? t.substr(0, 300) + "…" : t;
}

std::string curl_error(int exit_code, std::string_view base_url, std::string_view server_error) {
    switch (exit_code) {
        case 0: return std::string(server_error);
        case 6: return "Hôte introuvable : " + std::string(base_url);
        case 7:
            return "Aucun serveur ne répond à " + std::string(base_url) +
                   ". Lancez llama-server (ou Ollama), ou réglez « endpoint » ou « server.model » dans les paramètres.";
        case 28: return "Délai dépassé en attendant " + std::string(base_url);
        case 22:
            return server_error.empty() ? "Le serveur a renvoyé une erreur HTTP." : "Erreur du serveur : " + std::string(server_error);
        case 127: return "curl est introuvable : installez-le ou réglez « curlPath ».";
        default:
            return server_error.empty() ? "Requête échouée (curl, code " + std::to_string(exit_code) + ")."
                                        : std::string(server_error);
    }
}

std::vector<std::string> model_ids(const Json& models) {
    std::vector<std::string> out;
    const Json* arr = nullptr;
    if (models.is_array()) arr = &models;
    else if (auto it = models.find("data"); it != models.end() && it->is_array()) arr = &*it;
    else if (auto m = models.find("models"); m != models.end() && m->is_array()) arr = &*m;
    if (!arr) return out;
    for (const auto& m : *arr) {
        std::string id = m.is_object() ? str(m, "id", str(m, "name", str(m, "model"))) : m.is_string() ? m.get<std::string>() : "";
        if (!id.empty()) out.push_back(std::move(id));
    }
    return out;
}

std::string with_attachment(std::string_view question, std::string_view file_name, std::string_view content, std::size_t max_bytes) {
    std::string body(content.substr(0, std::min(content.size(), max_bytes)));
    if (content.size() > max_bytes) {
        // Ne pas couper un caractere UTF-8 en deux.
        while (!body.empty() && (static_cast<unsigned char>(body.back()) & 0xC0) == 0x80) body.pop_back();
        if (!body.empty() && (static_cast<unsigned char>(body.back()) & 0x80)) body.pop_back();
    }
    std::string out = std::string(question) + "\n\nFichier joint : " + std::string(file_name);
    if (content.size() > max_bytes) out += " (tronqué)";
    out += "\n```\n" + body;
    if (!body.empty() && body.back() != '\n') out += '\n';
    out += "```";
    return out;
}

std::vector<std::string> wrap(std::string_view text, std::size_t width) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        auto nl = text.find('\n', pos);
        std::string_view line = text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        if (line.empty()) {
            out.emplace_back();
        }
        while (!line.empty()) {
            if (chars(line) <= width) {
                out.emplace_back(line);
                break;
            }
            std::size_t cut = byte_of_char(line, width);
            const auto space = line.substr(0, cut).rfind(' ');
            if (space != std::string_view::npos && space > 0) cut = space;
            out.emplace_back(line.substr(0, cut));
            line.remove_prefix(cut);
            while (!line.empty() && line.front() == ' ') line.remove_prefix(1);
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    // Pas de lignes vides en fin de message.
    while (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

// ── Modeles locaux ──

const std::vector<CatalogModel>& catalog() {
    static const std::vector<CatalogModel> models = {
        {"qwen2.5-coder-0.5b", "Qwen2.5-Coder 0.5B", "très rapide",
         "qwen2.5-coder-0.5b-instruct-q8_0.gguf",
         "https://huggingface.co/Qwen/Qwen2.5-Coder-0.5B-Instruct-GGUF/resolve/main/qwen2.5-coder-0.5b-instruct-q8_0.gguf",
         676'000'000},
        {"qwen2.5-coder-1.5b", "Qwen2.5-Coder 1.5B", "plus juste, plus lent",
         "qwen2.5-coder-1.5b-instruct-q4_k_m.gguf",
         "https://huggingface.co/Qwen/Qwen2.5-Coder-1.5B-Instruct-GGUF/resolve/main/qwen2.5-coder-1.5b-instruct-q4_k_m.gguf",
         1'120'000'000},
    };
    return models;
}

const CatalogModel* find_model(std::string_view key) {
    for (const auto& m : catalog()) {
        if (m.id == key || m.file == key) return &m;
    }
    return nullptr;
}

std::optional<Archive> llama_archive(std::string_view platform, std::string_view build) {
    std::string target;
    if (platform == "windows-x64") target = "win-cpu-x64.zip";
    else if (platform == "windows-arm64") target = "win-cpu-arm64.zip";
    else if (platform == "linux-x64") target = "ubuntu-x64.tar.gz";
    else if (platform == "linux-arm64") target = "ubuntu-arm64.tar.gz";
    else if (platform == "macos-arm64") target = "macos-arm64.tar.gz";
    else if (platform == "macos-x64") target = "macos-x64.tar.gz";
    else return std::nullopt;
    const std::string b(build);
    Archive a;
    a.file = "llama-" + b + "-bin-" + target;
    a.url = "https://github.com/ggml-org/llama.cpp/releases/download/" + b + "/" + a.file;
    return a;
}

std::filesystem::path components_dir() {
    namespace process = eu::process;
#if defined(_WIN32)
    if (auto d = process::get_env("LOCALAPPDATA")) return path_from_utf8(*d) / "EuropaIDE" / "components";
#elif defined(__APPLE__)
    if (auto h = process::get_env("HOME")) return path_from_utf8(*h) / "Library" / "Application Support" / "EuropaIDE" / "components";
#else
    if (auto x = process::get_env("XDG_DATA_HOME"); x && !x->empty()) return path_from_utf8(*x) / "europaide" / "components";
    if (auto h = process::get_env("HOME")) return path_from_utf8(*h) / ".local" / "share" / "europaide" / "components";
#endif
    return std::filesystem::temp_directory_path() / "europaide-components";
}

std::string human_size(std::uint64_t bytes) {
    char buf[32];
    if (bytes >= 1'000'000'000) {
        std::snprintf(buf, sizeof buf, "%.1f Go", static_cast<double>(bytes) / 1e9);
        std::string s = buf;
        std::replace(s.begin(), s.end(), '.', ',');
        return s;
    }
    std::snprintf(buf, sizeof buf, "%llu Mo", static_cast<unsigned long long>((bytes + 500'000) / 1'000'000));
    return buf;
}

Backend resolve_backend(const Settings& s, const std::optional<std::filesystem::path>& downloaded_server,
                        const std::optional<std::filesystem::path>& downloaded_model) {
    Backend b;
    const bool default_server = s.server.path == ServerSettings{}.path;
    auto server = [&] {
        return default_server && downloaded_server ? path_to_utf8(*downloaded_server) : s.server.path;
    };
    if (!s.server.model.empty()) {
        b.kind = BackendKind::LocalServer;
        b.server = server();
        b.model = s.server.model;
        const std::string file = path_to_utf8(path_from_utf8(s.server.model).filename());
        const auto* m = find_model(file);
        b.label = m ? m->label : file;
    } else if (s.endpoint_set) {
        b.kind = BackendKind::Endpoint;
        b.label = s.model;
    } else if (downloaded_model) {
        b.kind = BackendKind::LocalServer;
        b.server = server();
        b.model = path_to_utf8(*downloaded_model);
        const auto* m = find_model(path_to_utf8(downloaded_model->filename()));
        b.label = m ? m->label : path_to_utf8(downloaded_model->filename());
    }
    return b;
}

// ── Completion en ligne ──

Json infill_request(std::string_view prefix, std::string_view suffix, int n_predict) {
    return Json{{"input_prefix", prefix},
                {"input_suffix", suffix},
                {"n_predict", n_predict},
                {"cache_prompt", true},
                {"temperature", 0.1},
                {"top_k", 40},
                {"top_p", 0.95},
                {"samplers", Json::array({"top_k", "top_p", "infill"})},
                // Reponse rapide ou rien : au-dela, la frappe a continue.
                {"t_max_predict_ms", 1500},
                {"stream", false}};
}

Json fim_completion_request(const Settings& s, std::string_view prefix, std::string_view suffix, int n_predict) {
    Json body{{"prompt", prefix}, {"suffix", suffix}, {"max_tokens", n_predict}, {"temperature", 0.1}, {"stream", false}};
    if (!s.model.empty()) body["model"] = s.model;
    return body;
}

std::string completion_text(const Json& r) {
    if (!r.is_object()) return {};
    if (auto c = r.find("content"); c != r.end() && c->is_string()) return c->get<std::string>();
    return chat_content(r);
}

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

std::vector<std::string> split_lines(std::string_view text) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    for (;;) {
        auto nl = text.find('\n', pos);
        std::string l(text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos));
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(std::move(l));
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return out;
}

}  // namespace

std::string clean_inline(std::string_view text, std::string_view line_rest, std::size_t max_lines) {
    auto lines = split_lines(text);
    for (auto& l : lines) {
        while (!l.empty() && (l.back() == ' ' || l.back() == '\t')) l.pop_back();
    }
    // La premiere ligne garde ses espaces de tete (suite de la ligne courante).
    if (lines.size() > max_lines) lines.resize(max_lines);
    while (lines.size() > 1 && lines.back().empty()) lines.pop_back();
    const std::string_view rest = trim(line_rest);
    if (!rest.empty()) {
        // Le texte apres le curseur (« ) », « ; »…) reste en place : une
        // proposition qui le recopie s'arrete avant.
        if (lines.size() == 1 && lines[0].ends_with(rest)) {
            lines[0].resize(lines[0].size() - rest.size());
            while (!lines[0].empty() && lines[0].back() == ' ') lines[0].pop_back();
        } else if (lines.size() > 1) {
            // Plusieurs lignes au milieu d'une ligne : seule la premiere.
            lines.resize(1);
            if (lines[0].ends_with(rest)) lines[0].resize(lines[0].size() - rest.size());
        }
    }
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i) out += '\n';
        out += lines[i];
    }
    return trim(out).empty() ? std::string() : out;
}

// ── Documentation generee ──

std::vector<Message> doc_messages(std::string_view kind, std::string_view language, std::string_view name,
                                  std::string_view code, std::string_view comment_language) {
    std::string lang = language.empty() ? std::string("du programme") : "en " + std::string(language);
    std::string q;
    if (kind == "file") {
        q = "Résume en une à trois phrases le rôle du fichier " + std::string(name) + " (code " + lang +
            "). Réponds en " + std::string(comment_language) +
            ", en texte brut, sans balises de commentaire, sans titre et sans recopier le code.";
    } else {
        q = "Écris la documentation de la fonction " + std::string(name) + " (code " + lang +
            ") : une phrase qui dit ce qu'elle fait, puis une ligne « @param nom description » pour chaque paramètre, "
            "et une ligne « @return description » si elle renvoie une valeur. Réponds en " +
            std::string(comment_language) + ", en texte brut, sans balises de commentaire et sans recopier le code.";
    }
    q += "\n\n```\n" + std::string(code.substr(0, std::min<std::size_t>(code.size(), 24 * 1024)));
    if (!q.ends_with('\n')) q += '\n';
    q += "```";
    return {{"user", std::move(q)}};
}

std::string clean_doc(std::string_view text, std::size_t max_lines) {
    std::vector<std::string> out;
    bool in_code = false;
    for (auto l : split_lines(text)) {
        std::string_view t = trim(l);
        if (t.starts_with("```")) {
            // Bloc de code recopie : ignore ; une reponse entierement dans un
            // bloc (```text … ```) est gardee.
            in_code = !in_code;
            continue;
        }
        if (in_code && (t.ends_with("{") || t.ends_with(";") || t.ends_with("}") || t.ends_with(":") || t.starts_with("def ") ||
                        t.starts_with("fn ") || t.starts_with("fun ") || t.starts_with("function "))) {
            continue;
        }
        for (std::string_view marker : {"/**", "/*!", "/*", "*/", "///", "//!", "//", "\"\"\"", "'''", "#", "*"}) {
            if (t.starts_with(marker)) {
                t.remove_prefix(marker.size());
                break;
            }
        }
        if (t.ends_with("*/")) t.remove_suffix(2);
        if (t.ends_with("\"\"\"")) t.remove_suffix(3);
        t = trim(t);
        if (t.empty()) {
            if (!out.empty() && !out.back().empty()) out.emplace_back();
            continue;
        }
        out.emplace_back(t);
        if (out.size() >= max_lines) break;
    }
    while (!out.empty() && out.back().empty()) out.pop_back();
    std::string s;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i) s += '\n';
        s += out[i];
    }
    return s;
}

// Largeur des lignes de la conversation (barre laterale d'environ 280 px).
constexpr std::size_t kWrapWidth = 36;

namespace {

// Liste des modeles telechargeables (ids « model:<id> »).
Json models_section(const SetupState& setup) {
    Json items = Json::array();
    for (const auto& m : catalog()) {
        std::string desc = human_size(m.bytes) + " · " + m.description;
        Json actions = Json::array();
        if (setup.downloading == m.id) {
            desc = setup.progress.empty() ? std::string("Téléchargement…") : setup.progress;
            if (auto colon = desc.find(" : "); colon != std::string::npos && desc.starts_with("Téléchargement de ")) desc = desc.substr(colon + 3);
            actions.push_back({{"id", "cancelDownload"}, {"title", "Annuler"}, {"icon", "stop"}, {"destructive", true}});
        } else if (setup.installed == m.id) {
            desc = "Installé · " + desc;
        } else if (setup.downloading.empty()) {
            actions.push_back({{"id", "download"}, {"title", "Télécharger"}, {"icon", "down"}});
        }
        items.push_back({{"id", "model:" + m.id}, {"label", m.label}, {"description", desc}, {"icon", "ai"},
                         {"open", false}, {"actions", std::move(actions)}});
    }
    return Json{{"title", "Modèles locaux (hors ligne)"}, {"items", std::move(items)}};
}

}  // namespace

Json build_view(const ChatState& st, bool clear_input) {
    Json view;
    const bool setup_page = st.setup.needed || !st.setup.downloading.empty() || st.setup.show_models;
    if (st.busy) view["message"] = std::string("Réponse en cours…");
    else if (!st.setup.downloading.empty()) view["message"] = st.setup.progress.empty() ? std::string("Téléchargement…") : st.setup.progress;
    else if (st.setup.needed)
        view["message"] = (st.setup.error.empty() ? std::string() : st.setup.error + "\n\n") + std::string(
            "Aucun modèle d'IA. Sélectionnez un petit modèle puis « Télécharger » : il tourne sur votre machine, "
            "hors ligne, sans rien envoyer de votre code.");
    else view["message"] = st.status;
    Json input{{"placeholder", st.snippet ? "Question sur " + st.snippet->title + "…" : std::string("Demander à l'assistant…")},
               {"action", "ask"},
               {"submitLabel", "Envoyer"}};
    if (clear_input) input["value"] = "";
    if (!st.setup.needed) view["input"] = std::move(input);

    Json actions = Json::array();
    if (!st.setup.needed) {
        actions.push_back({{"id", "new"}, {"title", "Nouvelle conversation"}, {"icon", "add"}});
        if (st.snippet) {
            actions.push_back({{"id", "detach"}, {"title", "Retirer " + st.snippet->title}, {"icon", "close"}});
        } else if (st.attachment) {
            actions.push_back({{"id", "detach"}, {"title", "Retirer " + st.attachment->filename().string()}, {"icon", "close"}});
        } else if (st.last_opened) {
            actions.push_back({{"id", "attach"}, {"title", "Joindre " + st.last_opened->filename().string()}, {"icon", "document"}});
        }
        actions.push_back({{"id", "models"}, {"title", st.setup.show_models ? "Masquer les modèles" : "Modèles…"}, {"icon", "settings"}});
        if (st.busy) actions.push_back({{"id", "stop"}, {"title", "Arrêter"}, {"icon", "stop"}});
    }
    view["actions"] = std::move(actions);
    view["empty"] = "Posez une question sur votre code, ou faites un clic droit sur une fonction : « Commenter », "
                    "« Expliquer », « Discuter ». Dans l'éditeur, les propositions de l'IA apparaissent en gris : Tab "
                    "pour accepter.";

    Json sections = Json::array();
    if (setup_page) sections.push_back(models_section(st.setup));

    Json items = Json::array();
    auto add = [&](std::size_t index, const std::string& role, const std::string& content) {
        const bool user = role == "user";
        // Le fichier ou l'extrait joint n'est pas reaffiche en entier.
        std::string shown = content;
        if (user) {
            if (auto at = shown.find("\n\nFichier joint : "); at != std::string::npos) {
                const auto end = shown.find('\n', at + 2);
                shown = shown.substr(0, at) + "\n📎 " + shown.substr(at + 18, end == std::string::npos ? std::string::npos : end - at - 18);
            }
        }
        const std::string prefix = "m" + std::to_string(index);
        items.push_back({{"id", prefix}, {"label", user ? "Vous" : "Assistant"}, {"icon", user ? "edit" : "ai"}});
        std::size_t j = 0;
        for (auto& l : wrap(shown, kWrapWidth)) {
            items.push_back({{"id", prefix + ":" + std::to_string(j++)}, {"label", l.empty() ? std::string(" ") : l}, {"indent", 1}});
        }
    };
    for (std::size_t i = 0; i < st.messages.size(); ++i) add(i, st.messages[i].role, st.messages[i].content);
    if (st.busy) add(st.messages.size(), "assistant", st.streaming.empty() ? std::string("…") : st.streaming);
    if (!items.empty() || !setup_page) sections.push_back(Json{{"title", ""}, {"items", std::move(items)}});
    view["sections"] = std::move(sections);
    return view;
}

}  // namespace eu::ai
