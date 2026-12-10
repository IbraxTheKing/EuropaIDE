#include "ai_model.hpp"

#include <algorithm>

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
    s.endpoint = str(j, "endpoint", s.endpoint);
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

Json chat_request(const Settings& s, const std::vector<Message>& messages) {
    Json msgs = Json::array();
    msgs.push_back({{"role", "system"}, {"content", s.system_prompt.empty() ? std::string(kDefaultSystemPrompt) : s.system_prompt}});
    for (const auto& m : messages) msgs.push_back({{"role", m.role}, {"content", m.content}});
    Json body{{"messages", std::move(msgs)}, {"stream", true}, {"max_tokens", s.max_tokens}, {"temperature", s.temperature}};
    if (!s.model.empty()) body["model"] = s.model;
    return body;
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

// Largeur des lignes de la conversation (barre laterale d'environ 280 px).
constexpr std::size_t kWrapWidth = 36;

Json build_view(const ChatState& st, bool clear_input) {
    Json view;
    view["message"] = st.busy ? std::string("Réponse en cours…") : st.status;
    Json input{{"placeholder", "Demander à l'assistant…"}, {"action", "ask"}, {"submitLabel", "Envoyer"}};
    if (clear_input) input["value"] = "";
    view["input"] = std::move(input);

    Json actions = Json::array();
    actions.push_back({{"id", "new"}, {"title", "Nouvelle conversation"}, {"icon", "add"}});
    if (st.attachment) {
        actions.push_back({{"id", "detach"}, {"title", "Retirer " + st.attachment->filename().string()}, {"icon", "close"}});
    } else if (st.last_opened) {
        actions.push_back({{"id", "attach"}, {"title", "Joindre " + st.last_opened->filename().string()}, {"icon", "document"}});
    }
    actions.push_back({{"id", "check"}, {"title", "Tester la connexion"}, {"icon", "refresh"}});
    if (st.busy) actions.push_back({{"id", "stop"}, {"title", "Arrêter"}, {"icon", "stop"}});
    view["actions"] = std::move(actions);
    view["empty"] = "Posez une question sur votre code. Les réponses viennent du modèle configuré dans les paramètres "
                    "(llama.cpp local par défaut).";

    Json items = Json::array();
    auto add = [&](std::size_t index, const std::string& role, const std::string& content) {
        const bool user = role == "user";
        // Le fichier joint n'est pas reaffiche en entier.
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
    view["sections"] = Json::array({Json{{"title", ""}, {"items", std::move(items)}}});
    return view;
}

}  // namespace eu::ai
