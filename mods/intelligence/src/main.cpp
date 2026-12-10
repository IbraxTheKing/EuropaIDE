// Mod Intelligence d'EuropaIDE (com.europaide.intelligence).
//
// Assistant de conversation dans la barre laterale. Le modele est servi par
// un point d'acces compatible OpenAI : serveur llama.cpp lance par le Mod
// (parametre server.model, fichier GGUF), Ollama, LM Studio ou un service
// distant (cle lue dans la variable d'environnement apiKeyEnv). Les reponses
// arrivent en flux et s'affichent au fil de l'eau.
//
// Le Mod est desactive par defaut : l'interface ne le lance que si
// "com.europaide.intelligence": {"enabled": true} est dans settings.json.

#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

#include "ai_model.hpp"
#include "europa/base/path.hpp"
#include "europa/modsdk/mod.hpp"
#include "europa/process/process.hpp"

namespace fs = std::filesystem;
using eu::Json;
using namespace eu::ai;

namespace {

constexpr const char* kView = "intelligence.chat";
constexpr auto kRefresh = std::chrono::milliseconds(120);

class AiMod {
public:
    explicit AiMod(eu::modsdk::Mod& mod) : mod_(mod) {}

    ~AiMod() { stop_all(); }

    void start() {
        settings_ = parse_settings(mod_.settings());
        {
            std::lock_guard lock(mutex_);
            state_.status = describe();
        }
        if (settings_.launches_server()) launch_server();
        publish(false);
    }

    void ask(const std::string& question) {
        std::string q = question;
        while (!q.empty() && (q.back() == '\n' || q.back() == ' ')) q.pop_back();
        if (q.empty()) return;
        std::vector<Message> messages;
        {
            std::lock_guard lock(mutex_);
            if (state_.busy) return;
            if (state_.attachment) {
                std::ifstream in(*state_.attachment, std::ios::binary);
                std::stringstream ss;
                ss << in.rdbuf();
                q = with_attachment(q, eu::path_to_utf8(state_.attachment->filename()), ss.str());
                state_.attachment.reset();
            }
            state_.messages.push_back({"user", q});
            state_.busy = true;
            state_.streaming.clear();
            messages = state_.messages;
        }
        publish(true);
        join_worker();
        cancel_ = false;
        worker_ = std::thread([this, messages = std::move(messages)] { stream(messages); });
    }

    void new_chat() {
        stop();
        join_worker();
        std::lock_guard lock(mutex_);
        state_.messages.clear();
        state_.streaming.clear();
        state_.attachment.reset();
        state_.status = describe();
    }

    void stop() {
        cancel_ = true;
        std::lock_guard lock(child_mutex_);
        if (request_) request_->kill();
    }

    // Teste le point d'acces (GET /models) ; renvoie un message lisible.
    std::string check() {
        std::string error;
        auto out = http(settings_.base_url() + "/models", std::nullopt, error);
        std::string text;
        if (!out) {
            text = error;
        } else {
            Json j = Json::parse(*out, nullptr, false);
            auto ids = j.is_discarded() ? std::vector<std::string>{} : model_ids(j);
            text = "Connexion OK : " + settings_.base_url();
            if (!ids.empty()) {
                text += " · modèle(s) : ";
                for (std::size_t i = 0; i < ids.size() && i < 5; ++i) text += (i ? ", " : "") + ids[i];
            }
        }
        {
            std::lock_guard lock(mutex_);
            state_.status = text;
        }
        publish(false);
        return text;
    }

    void attach(bool on) {
        {
            std::lock_guard lock(mutex_);
            if (on && state_.last_opened) state_.attachment = state_.last_opened;
            if (!on) state_.attachment.reset();
        }
        publish(false);
    }

    void opened(const fs::path& p) {
        {
            std::lock_guard lock(mutex_);
            state_.last_opened = p;
        }
        publish(false);
    }

    void publish(bool clear_input) {
        Json v;
        {
            std::lock_guard lock(mutex_);
            v = build_view(state_, clear_input);
        }
        mod_.update_view(kView, std::move(v));
    }

    void stop_all() {
        stop();
        join_worker();
        std::lock_guard lock(child_mutex_);
        if (server_) {
            server_->kill();
            server_->wait();
            server_.reset();
        }
        for (auto& t : server_readers_) {
            if (t.joinable()) t.join();
        }
        server_readers_.clear();
    }

private:
    std::string describe() const {
        std::string s = settings_.launches_server() ? "llama.cpp · " + eu::path_to_utf8(eu::path_from_utf8(settings_.server.model).filename())
                                                    : settings_.base_url();
        if (!settings_.model.empty()) s += " · " + settings_.model;
        return s;
    }

    std::string api_key() const {
        if (settings_.api_key_env.empty()) return {};
        return eu::process::get_env(settings_.api_key_env).value_or("");
    }

    eu::process::Spec curl_spec() const {
        eu::process::Spec spec;
        spec.program = eu::path_from_utf8(settings_.curl);
        // -N : pas de tampon (flux) ; -K - : configuration (URL, cle, corps) sur stdin.
        spec.args = {"-sS", "-N", "--fail-with-body", "--connect-timeout", "10", "-K", "-"};
        return spec;
    }

    // Requete simple (GET ou POST non fluide) ; nullopt + message en cas d'echec.
    std::optional<std::string> http(const std::string& url, const std::optional<Json>& body, std::string& error) {
        auto r = eu::process::run(curl_spec(), curl_config(url, api_key(), body));
        if (!r) {
            error = curl_error(127, settings_.base_url(), "");
            return std::nullopt;
        }
        if (r->exit_code != 0) {
            SseReader rd;
            rd.feed(r->out + "\n");
            std::string detail = rd.error();
            if (detail.empty()) detail = r->err;
            error = curl_error(r->exit_code, settings_.base_url(), detail);
            return std::nullopt;
        }
        return r->out;
    }

    void stream(std::vector<Message> messages) {
        if (settings_.launches_server()) wait_for_server();
        const auto body = chat_request(settings_, messages);
        auto spawned = eu::process::Child::spawn(curl_spec());
        std::string error;
        int code = 0;
        SseReader reader;
        if (!spawned) {
            error = curl_error(127, settings_.base_url(), "");
        } else {
            std::shared_ptr<eu::process::Child> child = std::move(*spawned);
            {
                std::lock_guard lock(child_mutex_);
                request_ = child;
            }
            if (cancel_) child->kill();
            (void)child->write(curl_config(settings_.base_url() + "/chat/completions", api_key(), std::make_optional<Json>(body)));
            child->close_stdin();
            // stderr lu a part pour ne pas bloquer curl.
            std::string err;
            std::thread errs([&] {
                char b[1024];
                while (auto n = child->read_stderr(b, sizeof b)) err.append(b, n);
            });
            char buf[4096];
            auto last = std::chrono::steady_clock::now();
            while (auto n = child->read_stdout(buf, sizeof buf)) {
                std::string piece = reader.feed(std::string_view(buf, n));
                if (piece.empty()) continue;
                {
                    std::lock_guard lock(mutex_);
                    state_.streaming += piece;
                }
                const auto now = std::chrono::steady_clock::now();
                if (now - last >= kRefresh) {
                    last = now;
                    publish(false);
                }
            }
            const std::string rest = reader.finish();
            code = child->wait();
            errs.join();
            {
                std::lock_guard lock(child_mutex_);
                request_.reset();
            }
            if (!rest.empty()) {
                std::lock_guard lock(mutex_);
                state_.streaming += rest;
            }
            std::string detail = reader.error();
            if (detail.empty() && code != 0) detail = err;
            if (cancel_) {
                error.clear();
            } else if (code != 0 || !reader.error().empty()) {
                error = curl_error(code, settings_.base_url(), detail);
            }
        }
        {
            std::lock_guard lock(mutex_);
            if (!state_.streaming.empty()) {
                std::string answer = std::move(state_.streaming);
                if (cancel_) answer += "\n[arrêté]";
                state_.messages.push_back({"assistant", std::move(answer)});
            }
            state_.streaming.clear();
            state_.busy = false;
            state_.status = error.empty() ? describe() : error;
        }
        if (!error.empty()) mod_.show_message("error", "Assistant : " + error);
        publish(false);
    }

    void join_worker() {
        if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) worker_.join();
    }

    // ── Serveur llama.cpp lance par le Mod ──

    void launch_server() {
        eu::process::Spec spec;
        spec.program = eu::path_from_utf8(settings_.server.path);
        spec.args = {"-m", settings_.server.model, "--host", "127.0.0.1", "--port", std::to_string(settings_.server.port)};
        spec.args.insert(spec.args.end(), settings_.server.args.begin(), settings_.server.args.end());
        auto child = eu::process::Child::spawn(spec);
        if (!child) {
            std::lock_guard lock(mutex_);
            state_.status = "llama-server introuvable (" + settings_.server.path + ") : installez llama.cpp ou réglez server.path.";
            return;
        }
        mod_.log("llama-server lancé (port " + std::to_string(settings_.server.port) + ").");
        std::lock_guard lock(child_mutex_);
        server_ = std::move(*child);
        // Journaux du serveur : vidés en continu (sinon le tube se remplit).
        auto* s = server_.get();
        server_readers_.emplace_back([s] {
            char b[4096];
            while (s->read_stdout(b, sizeof b) > 0) {
            }
        });
        server_readers_.emplace_back([this, s] {
            char b[4096];
            std::string line;
            while (auto n = s->read_stderr(b, sizeof b)) {
                line.append(b, n);
                for (auto nl = line.find('\n'); nl != std::string::npos; nl = line.find('\n')) {
                    // Seules les erreurs remontent dans la sortie de l'IDE.
                    const std::string l = line.substr(0, nl);
                    if (l.find("error") != std::string::npos) mod_.log("llama-server : " + l);
                    line.erase(0, nl + 1);
                }
            }
        });
    }

    // Attend que le serveur reponde (chargement du modele) : 3 minutes au plus.
    void wait_for_server() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
        mod_.progress("intelligence", "Chargement du modèle", false);
        while (!cancel_ && std::chrono::steady_clock::now() < deadline) {
            auto r = eu::process::run(curl_spec(), curl_config("http://127.0.0.1:" + std::to_string(settings_.server.port) + "/health", "", std::nullopt));
            if (r && r->exit_code == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        mod_.progress("intelligence", "Chargement du modèle", true);
    }

    eu::modsdk::Mod& mod_;
    Settings settings_;
    std::mutex mutex_;
    ChatState state_;
    std::atomic<bool> cancel_{false};
    std::thread worker_;
    std::mutex child_mutex_;
    std::shared_ptr<eu::process::Child> request_;
    std::unique_ptr<eu::process::Child> server_;
    std::vector<std::thread> server_readers_;
};

}  // namespace

int main() {
    eu::modsdk::Mod mod;
    AiMod ai(mod);
    mod.on_initialized([&] { ai.start(); });
    mod.on_view_opened([&](const std::string&) { ai.publish(false); });
    mod.on_view_action([&](const eu::modsdk::ViewAction& a) {
        if (a.action == "ask") ai.ask(a.value);
        else if (a.action == "new") {
            ai.new_chat();
            ai.publish(true);
        }
        else if (a.action == "stop") ai.stop();
        else if (a.action == "check") (void)ai.check();
        else if (a.action == "attach") ai.attach(true);
        else if (a.action == "detach") ai.attach(false);
    });
    mod.on_did_open([&](const fs::path& p, const std::string&) { ai.opened(p); });
    mod.command("intelligence.newChat", [&](const Json&) {
        ai.new_chat();
        ai.publish(true);
        return Json();
    });
    mod.command("intelligence.checkConnection", [&](const Json&) {
        auto text = ai.check();
        mod.show_message("info", text);
        return Json(text);
    });
    mod.command("intelligence.ask", [&](const Json& args) {
        if (args.is_array() && !args.empty() && args[0].is_string()) ai.ask(args[0].get<std::string>());
        return Json();
    });
    mod.on_shutdown([&] { ai.stop_all(); });
    return mod.run();
}
