// Mod Intelligence d'EuropaIDE (com.europaide.intelligence).
//
// - Conversation dans la barre laterale (reponses en flux).
// - Completion en ligne : fournisseur contributes.inlineCompletionProviders
//   (commande intelligence.complete, /infill de llama.cpp), affichee en gris ;
//   active par la cle de contexte intelligence.inline.
// - Menu de l'editeur (cle intelligence.ready) : commenter la fonction ou le
//   fichier (reperage dans codedoc.cpp, insertion par documents/applyEdit),
//   expliquer, discuter d'un extrait.
// - Petit modele local telechargeable depuis la vue (Qwen2.5-Coder 0.5B ou
//   1.5B, GGUF) avec le serveur llama.cpp officiel : rien ne quitte la
//   machine. Le serveur n'est lance qu'au premier besoin.
//
// Le modele peut aussi venir des parametres : server.model (fichier GGUF,
// llama-server lance par le Mod) ou endpoint (Ollama, LM Studio, service
// distant ; cle lue dans la variable d'environnement apiKeyEnv).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>

#include "ai_model.hpp"
#include "codedoc.hpp"
#include "europa/base/path.hpp"
#include "europa/modsdk/mod.hpp"
#include "europa/process/process.hpp"

namespace fs = std::filesystem;
using eu::Json;
using namespace eu::ai;

namespace {

constexpr const char* kView = "intelligence.chat";
constexpr auto kRefresh = std::chrono::milliseconds(120);
#if defined(_WIN32)
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// llama-server dans un dossier de llama.cpp (a plat ou dans build/bin).
std::optional<fs::path> find_server(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return std::nullopt;
    const std::string name = kWindows ? "llama-server.exe" : "llama-server";
    for (fs::recursive_directory_iterator it(dir, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        if (it.depth() > 3) it.disable_recursion_pending();
        if (it->path().filename() == name && it->is_regular_file(ec)) return it->path();
    }
    return std::nullopt;
}

// Fichier GGUF complet : signature et taille attendue (a 10 % pres).
bool looks_like_gguf(const fs::path& p, std::uint64_t expected) {
    std::ifstream in(p, std::ios::binary);
    char magic[4] = {};
    in.read(magic, 4);
    if (!in || std::string_view(magic, 4) != "GGUF") return false;
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    return !ec && (expected == 0 || size >= expected * 9 / 10);
}

class AiMod {
public:
    explicit AiMod(eu::modsdk::Mod& mod) : mod_(mod) {}

    ~AiMod() { stop_all(); }

    void start() {
        settings_ = parse_settings(mod_.settings());
        resolve();
        launcher_ = std::thread([this] { launcher_loop(); });
        complete_thread_ = std::thread([this] { completion_loop(); });
        doc_thread_ = std::thread([this] { doc_loop(); });
        publish(false);
        // Demarre au premier document ouvert : le modele local se charge
        // pendant la lecture.
        warm();
    }

    // ── Conversation ──

    void ask(const std::string& question) {
        std::string q = question;
        while (!q.empty() && (q.back() == '\n' || q.back() == ' ')) q.pop_back();
        if (q.empty()) return;
        std::vector<Message> messages;
        {
            std::lock_guard lock(mutex_);
            if (state_.busy || state_.setup.needed) return;
            if (state_.snippet) {
                q = with_attachment(q, state_.snippet->title, state_.snippet->code);
                state_.snippet.reset();
            } else if (state_.attachment) {
                q = with_attachment(q, eu::path_to_utf8(state_.attachment->filename()), read_file(*state_.attachment));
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

    // Joint un extrait (fonction, fichier) a la prochaine question ; la pose
    // tout de suite si `question` n'est pas vide.
    void discuss(const Json& a) {
        Snippet s{a.value("title", std::string("extrait")), a.value("language", std::string()), a.value("code", std::string())};
        const std::string question = a.value("question", std::string());
        {
            std::lock_guard lock(mutex_);
            state_.snippet = std::move(s);
            state_.attachment.reset();
        }
        if (question.empty()) publish(false);
        else ask(question);
    }

    void new_chat() {
        stop();
        join_worker();
        std::lock_guard lock(mutex_);
        state_.messages.clear();
        state_.streaming.clear();
        state_.attachment.reset();
        state_.snippet.reset();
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
        std::optional<std::string> out;
        if (ensure_server(error)) out = http(base_url() + "/models", std::nullopt, error);
        std::string text;
        if (!out) {
            text = error;
        } else {
            Json j = Json::parse(*out, nullptr, false);
            auto ids = j.is_discarded() ? std::vector<std::string>{} : model_ids(j);
            text = "Connexion OK : " + base_url();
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
            if (!on) {
                state_.attachment.reset();
                state_.snippet.reset();
            }
        }
        publish(false);
    }

    void opened(const fs::path& p) {
        {
            std::lock_guard lock(mutex_);
            state_.last_opened = p;
        }
        publish(false);
        warm();
    }

    // Un fichier ouvert : le modele local se charge pendant la lecture, la
    // premiere proposition arrive sans attente.
    void warm() {
        if (settings_.inline_completion && backend().kind == BackendKind::LocalServer && !warming_.exchange(true)) {
            if (warm_thread_.joinable()) warm_thread_.join();
            warm_thread_ = std::thread([this] {
                std::string error;
                (void)ensure_server(error);
            });
        }
    }

    Json status() const {
        const Backend b = backend();
        return Json{{"ready", b.kind != BackendKind::None}, {"inline", settings_.inline_completion && b.kind != BackendKind::None}, {"model", b.label}};
    }

    void toggle_models() {
        {
            std::lock_guard lock(mutex_);
            state_.setup.show_models = !state_.setup.show_models;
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

    // ── Completion en ligne (une seule a la fois : la plus recente) ──

    void complete(const Json& args, eu::modsdk::Mod::Reply reply) {
        const Json a = args.is_array() && !args.empty() ? args[0] : Json::object();
        const Backend b = backend();
        if (!settings_.inline_completion || b.kind == BackendKind::None) {
            reply(Json{{"ready", false}, {"text", ""}}, {});
            return;
        }
        std::lock_guard lock(complete_mutex_);
        // Une demande plus recente remplace celle qui attend ou tourne.
        if (complete_pending_) complete_pending_->reply(Json{{"text", ""}, {"stale", true}}, {});
        complete_pending_ = Pending{a, std::move(reply)};
        if (complete_child_) complete_child_->kill();
        complete_cv_.notify_one();
    }

    // ── Documentation (file d'attente : une fonction apres l'autre) ──

    void document(const Json& args, eu::modsdk::Mod::Reply reply) {
        const Json a = args.is_array() && !args.empty() ? args[0] : Json::object();
        if (backend().kind == BackendKind::None) {
            reply(Json(), "Aucun modèle d'IA : téléchargez-en un dans la vue Assistant.");
            return;
        }
        std::lock_guard lock(doc_mutex_);
        doc_queue_.push_back(Pending{a, std::move(reply)});
        doc_cv_.notify_one();
    }

    // ── Commandes de l'editeur (menu contextuel) ──
    //
    // Arguments donnes par l'interface : [chemin, {line, column,
    // selectedText?}]. Le Mod lit le document, repere la fonction, fait
    // rediger le commentaire puis l'insere par une modification d'espace de
    // travail : l'insertion ne touche jamais au code.

    struct Target {
        fs::path path;
        std::size_t line = 0;
        std::string selected;
        std::string text;
        std::string language;
    };

    std::optional<Target> target(const Json& args) {
        if (!args.is_array() || args.empty() || !args[0].is_string()) return std::nullopt;
        Target t;
        t.path = eu::path_from_utf8(args[0].get<std::string>());
        if (args.size() > 1 && args[1].is_object()) {
            t.line = static_cast<std::size_t>(std::max(0, args[1].value("line", 0)));
            t.selected = args[1].value("selectedText", std::string());
        }
        try {
            const Json d = mod_.document(t.path);
            t.text = d.value("text", std::string());
            t.language = d.value("language", std::string());
        } catch (const std::exception& e) {
            mod_.show_message("error", std::string("Document illisible : ") + e.what());
            return std::nullopt;
        }
        return t;
    }

    void document_function(const Json& args) {
        auto t = target(args);
        if (!t) return;
        auto f = codedoc::function_at(t->text, t->language, t->line);
        if (!f) {
            mod_.show_message("info", "Placez le curseur dans une fonction pour la commenter.");
            return;
        }
        mod_.show_message("info", "Rédaction du commentaire de " + f->name + "…");
        Json a{{"kind", "function"}, {"language", t->language}, {"name", f->name}, {"code", codedoc::span_text(t->text, *f)}};
        document(Json::array({a}), [this, path = t->path, f = *f](Json r, std::string err) {
            mod_.post([this, path, f, r = std::move(r), err = std::move(err)] {
                if (!err.empty()) {
                    mod_.show_message("error", "Assistant : " + err);
                    return;
                }
                const std::string why = insert_doc(path, f, r.is_object() ? r.value("text", std::string()) : std::string());
                if (why.empty()) mod_.show_message("info", "Commentaire ajouté à " + f.name + " (Ctrl+Z pour annuler).");
                else mod_.show_message("error", "Commentaire de " + f.name + " non ajouté : " + why);
            });
        });
    }

    // « Commenter le fichier » : une fonction apres l'autre, du bas vers le
    // haut (une insertion ne decale pas les suivantes), puis l'en-tete.
    void document_file(const Json& args) {
        auto t = target(args);
        if (!t) return;
        if (documenting_) {
            mod_.show_message("info", "Commentaires déjà en cours de rédaction…");
            return;
        }
        std::vector<codedoc::FnSpan> todo;
        for (auto& f : codedoc::functions(t->text, t->language)) {
            if (!f.documented) todo.push_back(std::move(f));
        }
        const bool header = codedoc::header_line(t->text, t->language).has_value();
        if (todo.empty() && !header) {
            mod_.show_message("info", "Toutes les fonctions de ce fichier ont déjà un commentaire.");
            return;
        }
        documenting_ = true;
        doc_error_.clear();
        mod_.output("Assistant : rédaction de " + std::to_string(todo.size()) + " commentaire(s) pour " + eu::path_to_utf8(t->path) + "…\n");
        const std::size_t total = todo.size() + (header ? 1 : 0);
        document_next(t->path, std::move(todo), header, total, 0);
    }

    void open_chat() { mod_.open_view(kView); }

    // Joint la selection, la fonction au curseur ou le fichier a la
    // conversation ; pose `question` tout de suite si elle est donnee.
    void discuss_code(const Json& args, bool whole_file, const std::string& question) {
        auto t = target(args);
        if (!t) return;
        const std::string name = eu::path_to_utf8(t->path.filename());
        std::string title = name, code = t->text;
        if (!whole_file) {
            if (t->selected.find_first_not_of(" \t\r\n") != std::string::npos) {
                title = "sélection (" + name + ")";
                code = t->selected;
            } else if (auto f = codedoc::function_at(t->text, t->language, t->line)) {
                title = f->name + " (" + name + ")";
                code = codedoc::span_text(t->text, *f);
            }
        }
        discuss(Json{{"title", title}, {"language", t->language}, {"code", code}, {"question", question}});
        open_chat();
        if (question.empty()) mod_.show_message("info", title + " est joint : posez votre question dans l'Assistant.");
    }

    // ── Telechargement d'un modele local ──

    void download(const std::string& id) {
        const CatalogModel* m = find_model(id);
        if (!m) return;
        {
            std::lock_guard lock(mutex_);
            if (!state_.setup.downloading.empty()) return;
            state_.setup.downloading = m->id;
            state_.setup.progress = "Préparation…";
            state_.setup.error.clear();
        }
        publish(false);
        if (download_thread_.joinable()) download_thread_.join();
        download_cancel_ = false;
        download_thread_ = std::thread([this, m] { run_download(*m); });
    }

    void cancel_download() {
        download_cancel_ = true;
        std::lock_guard lock(child_mutex_);
        if (download_child_) download_child_->kill();
    }

    void stop_all() {
        stop();
        cancel_download();
        join_worker();
        {
            std::lock_guard lock(complete_mutex_);
            quitting_ = true;
            if (complete_child_) complete_child_->kill();
        }
        complete_cv_.notify_all();
        {
            std::lock_guard lock(doc_mutex_);
            if (doc_child_) doc_child_->kill();
        }
        doc_cv_.notify_all();
        if (complete_thread_.joinable()) complete_thread_.join();
        if (doc_thread_.joinable()) doc_thread_.join();
        if (download_thread_.joinable()) download_thread_.join();
        if (warm_thread_.joinable()) warm_thread_.join();
        {
            std::lock_guard lock(launch_mutex_);
            launch_quit_ = true;
        }
        launch_cv_.notify_all();
        if (launcher_.joinable()) launcher_.join();
        std::lock_guard lock(server_mutex_);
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
    struct Pending {
        Json args;
        eu::modsdk::Mod::Reply reply;
    };

    // Insere la documentation de `f` si sa declaration est toujours la (le
    // texte a pu bouger : on retrouve la fonction par son nom et sa ligne).
    // Renvoie la raison d'un echec, vide si le commentaire est insere.
    std::string insert_doc(const fs::path& path, const codedoc::FnSpan& f, const std::string& doc) {
        if (doc.find_first_not_of(" \t\r\n") == std::string::npos) return "le modèle n'a rien proposé";
        std::string text, language;
        try {
            const Json d = mod_.document(path);
            text = d.value("text", std::string());
            language = d.value("language", std::string());
        } catch (const std::exception& e) {
            return std::string("document illisible (") + e.what() + ")";
        }
        std::optional<codedoc::FnSpan> now;
        auto dist = [&](const codedoc::FnSpan& g) { return g.decl > f.decl ? g.decl - f.decl : f.decl - g.decl; };
        for (auto& g : codedoc::functions(text, language)) {
            if (g.name == f.name && (!now || dist(g) < dist(*now))) now = std::move(g);
        }
        if (!now) return f.name + " n'est plus dans le fichier";
        const auto [line, indent] = codedoc::doc_insertion(text, language, *now);
        return insert_at(path, text, line, codedoc::format_doc(doc, language, indent, false));
    }

    // Insere `block` (lignes terminees par \n) au debut de la ligne `line` ;
    // renvoie l'erreur de l'hote (permission, fichier hors du projet…).
    std::string insert_at(const fs::path& path, const std::string& text, std::size_t line, std::string block) {
        std::size_t lines = 1, last_start = 0;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '\n') {
                ++lines;
                last_start = i + 1;
            }
        }
        std::size_t character = 0;
        if (line >= lines) {
            // Apres la derniere ligne (sans fin de ligne) : en fin de texte.
            line = lines - 1;
            for (std::size_t i = last_start; i < text.size(); ++i) {
                const auto c = static_cast<unsigned char>(text[i]);
                if ((c & 0xC0) != 0x80) character += c >= 0xF0 ? 2 : 1;
            }
            block.insert(block.begin(), '\n');
            block.pop_back();
        }
        const Json pos{{"line", line}, {"character", character}};
        const Json edit{{"range", {{"start", pos}, {"end", pos}}}, {"newText", block}};
        try {
            mod_.apply_edit(Json{{"changes", {{eu::modsdk::file_uri(path), Json::array({edit})}}}}, "Commenter");
        } catch (const std::exception& e) {
            mod_.log(std::string("commentaire non inséré : ") + e.what());
            return std::string("modification refusée (") + e.what() + ")";
        }
        return {};
    }

    // Premiere raison d'echec de « commenter le fichier » (affichee a la fin).
    void note_doc_error(const std::string& name, const std::string& why) {
        if (why.empty()) return;
        mod_.output("[intelligence] " + name + " : " + why + "\n");
        if (doc_error_.empty()) doc_error_ = why;
    }

    void document_next(fs::path path, std::vector<codedoc::FnSpan> todo, bool header, std::size_t total, std::size_t done) {
        if (todo.empty()) {
            if (header) document_header(path, total, done);
            else finish_documenting(total, done);
            return;
        }
        codedoc::FnSpan f = std::move(todo.back());
        todo.pop_back();
        mod_.show_message("info", "Commentaires : " + std::to_string(total - todo.size() - (header ? 1 : 0)) + "/" + std::to_string(total) + " · " + f.name + "…");
        std::string text, language;
        try {
            const Json d = mod_.document(path);
            text = d.value("text", std::string());
            language = d.value("language", std::string());
            if (!d.value("open", true)) {  // fichier ferme : on s'arrete
                note_doc_error(f.name, "fichier fermé avant la fin");
                return finish_documenting(total, done);
            }
        } catch (const std::exception& e) {
            note_doc_error(f.name, std::string("document illisible (") + e.what() + ")");
            return finish_documenting(total, done);
        }
        Json a{{"kind", "function"}, {"language", language}, {"name", f.name}, {"code", codedoc::span_text(text, f)}};
        document(Json::array({a}), [this, path, todo = std::move(todo), header, total, done, f](Json r, std::string err) mutable {
            mod_.post([this, path, todo = std::move(todo), header, total, done, f, r = std::move(r), err = std::move(err)]() mutable {
                // Une erreur n'arrete pas les fonctions suivantes.
                std::string why = err;
                if (why.empty()) {
                    try {
                        why = insert_doc(path, f, r.is_object() ? r.value("text", std::string()) : std::string());
                    } catch (const std::exception& e) {
                        why = e.what();
                    }
                }
                note_doc_error(f.name, why);
                document_next(path, std::move(todo), header, total, done + (why.empty() ? 1 : 0));
            });
        });
    }

    void document_header(const fs::path& path, std::size_t total, std::size_t done) {
        std::string text, language;
        try {
            const Json d = mod_.document(path);
            text = d.value("text", std::string());
            language = d.value("language", std::string());
        } catch (const std::exception&) {
            return finish_documenting(total, done);
        }
        mod_.show_message("info", "Commentaires : résumé du fichier…");
        Json a{{"kind", "file"}, {"language", language}, {"name", eu::path_to_utf8(path.filename())}, {"code", text}};
        document(Json::array({a}), [this, path, total, done](Json r, std::string err) {
            mod_.post([this, path, total, done, r = std::move(r), err = std::move(err)] {
                std::size_t n = done;
                const std::string doc = r.is_object() ? r.value("text", std::string()) : std::string();
                std::string why = err;
                if (why.empty() && doc.find_first_not_of(" \t\r\n") == std::string::npos) why = "le modèle n'a rien proposé";
                if (why.empty()) {
                    try {
                        const Json d = mod_.document(path);
                        const std::string now = d.value("text", std::string());
                        const std::string lang = d.value("language", std::string());
                        if (auto line = codedoc::header_line(now, lang)) {
                            why = insert_at(path, now, *line, codedoc::format_doc(doc, lang, "", true) + "\n");
                            if (why.empty()) ++n;
                        }
                    } catch (const std::exception& e) {
                        why = e.what();
                    }
                }
                note_doc_error("en-tête du fichier", why);
                finish_documenting(total, n);
            });
        });
    }

    void finish_documenting(std::size_t total, std::size_t done) {
        documenting_ = false;
        std::string m = "Assistant : " + std::to_string(done) + "/" + std::to_string(total) + " commentaire(s) ajouté(s)";
        if (done < total && !doc_error_.empty()) m += " — " + doc_error_ + " (détails dans Sortie)";
        else m += " (Ctrl+Z annule une insertion à la fois).";
        mod_.show_message(done == 0 && total > 0 ? "error" : "info", m);
        mod_.output(m + "\n");
    }

    fs::path state_dir() const { return components_dir() / "intelligence"; }
    fs::path models_dir() const { return state_dir() / "models"; }
    fs::path llama_dir() const { return components_dir() / "llama.cpp" / std::string(kLlamaBuild); }

    // Modele installe (state.json) et serveur, puis choix du point d'acces.
    void resolve() {
        std::optional<fs::path> model;
        std::string installed;
        Json st = Json::parse(read_file(state_dir() / "state.json"), nullptr, false);
        if (!st.is_discarded() && st.is_object()) {
            if (const auto* m = find_model(st.value("model", std::string()))) {
                std::error_code ec;
                if (fs::is_regular_file(models_dir() / m->file, ec)) {
                    model = models_dir() / m->file;
                    installed = m->id;
                }
            }
        }
        Backend b = resolve_backend(settings_, find_server(llama_dir()), model);
        {
            std::lock_guard lock(mutex_);
            backend_ = b;
            state_.setup.needed = b.kind == BackendKind::None;
            state_.setup.installed = installed;
            state_.status = describe();
        }
        publish_status();
    }

    Backend backend() const {
        std::lock_guard lock(mutex_);
        return backend_;
    }

    // Element de la barre d'etat : modele actif (clic : vue Assistant).
    void publish_status() {
        const Backend b = backend();
        // Cles de contexte : menus de l'editeur et propositions en ligne
        // (clauses when de mod.json).
        mod_.set_context("intelligence.ready", b.kind != BackendKind::None);
        mod_.set_context("intelligence.inline", b.kind != BackendKind::None && settings_.inline_completion);
        if (b.kind == BackendKind::None) {
            mod_.set_status(Json{{"id", "intelligence.model"}, {"text", ""}});
            return;
        }
        std::string text = "✦ " + (b.label.empty() ? std::string("IA") : b.label);
        std::string tip = settings_.inline_completion ? "Complétion IA active : proposition en gris, Tab pour accepter, Échap pour ignorer."
                                                      : "Complétion IA désactivée (inlineCompletion).";
        mod_.set_status(Json{{"id", "intelligence.model"},
                             {"text", text},
                             {"tooltip", tip},
                             {"command", "intelligence.openChat"}});
    }

    std::string base_url() const {
        const Backend b = backend();
        if (b.kind == BackendKind::LocalServer) return "http://127.0.0.1:" + std::to_string(settings_.server.port) + "/v1";
        return settings_.base_url();
    }

    // Racine du serveur (sans /v1) : /infill, /health de llama.cpp.
    std::string server_root() const {
        std::string u = base_url();
        if (u.ends_with("/v1")) u.resize(u.size() - 3);
        return u;
    }

    std::string describe() const {
        switch (backend_.kind) {
            case BackendKind::None: return "Aucun modèle configuré.";
            case BackendKind::LocalServer: return "Modèle local : " + backend_.label;
            case BackendKind::Endpoint: {
                std::string s = settings_.base_url();
                if (!settings_.model.empty()) s += " · " + settings_.model;
                return s;
            }
        }
        return {};
    }

    std::string api_key() const {
        if (settings_.api_key_env.empty() || backend().kind != BackendKind::Endpoint) return {};
        return eu::process::get_env(settings_.api_key_env).value_or("");
    }

    eu::process::Spec curl_spec(bool stream = true) const {
        eu::process::Spec spec;
        spec.program = eu::path_from_utf8(settings_.curl);
        // -N : pas de tampon (flux) ; -K - : configuration (URL, cle, corps) sur stdin.
        spec.args = {"-sS", "--fail-with-body", "--connect-timeout", "10", "-K", "-"};
        if (stream) spec.args.insert(spec.args.begin() + 1, "-N");
        return spec;
    }

    // Requete simple (GET ou POST non fluide) ; nullopt + message en cas d'echec.
    std::optional<std::string> http(const std::string& url, const std::optional<Json>& body, std::string& error) {
        auto r = eu::process::run(curl_spec(false), curl_config(url, api_key(), body));
        if (!r) {
            error = curl_error(127, base_url(), "");
            return std::nullopt;
        }
        if (r->exit_code != 0) {
            SseReader rd;
            rd.feed(r->out + "\n");
            std::string detail = rd.error();
            if (detail.empty()) detail = r->err;
            error = curl_error(r->exit_code, base_url(), detail);
            return std::nullopt;
        }
        return r->out;
    }

    // POST annulable (le processus curl est publie dans `slot`).
    std::optional<std::string> post(const std::string& url, const Json& body, std::shared_ptr<eu::process::Child>& slot,
                                    std::mutex& slot_mutex, std::string& error) {
        auto spawned = eu::process::Child::spawn(curl_spec(false));
        if (!spawned) {
            error = curl_error(127, base_url(), "");
            return std::nullopt;
        }
        std::shared_ptr<eu::process::Child> child = std::move(*spawned);
        {
            std::lock_guard lock(slot_mutex);
            slot = child;
        }
        (void)child->write(curl_config(url, api_key(), std::make_optional<Json>(body)));
        child->close_stdin();
        std::string err;
        std::thread errs([&] {
            char b[1024];
            while (auto n = child->read_stderr(b, sizeof b)) err.append(b, n);
        });
        std::string out;
        char buf[4096];
        while (auto n = child->read_stdout(buf, sizeof buf)) out.append(buf, n);
        const int code = child->wait();
        errs.join();
        {
            std::lock_guard lock(slot_mutex);
            slot.reset();
        }
        if (code != 0) {
            SseReader rd;
            rd.feed(out + "\n");
            std::string detail = rd.error();
            if (detail.empty()) detail = err;
            error = curl_error(code, base_url(), detail);
            return std::nullopt;
        }
        return out;
    }

    void stream(std::vector<Message> messages) {
        std::string error;
        int code = 0;
        SseReader reader;
        if (!ensure_server(error)) {
            // error deja rempli
        } else if (auto spawned = eu::process::Child::spawn(curl_spec()); !spawned) {
            error = curl_error(127, base_url(), "");
        } else {
            const auto body = chat_request(settings_, messages);
            std::shared_ptr<eu::process::Child> child = std::move(*spawned);
            {
                std::lock_guard lock(child_mutex_);
                request_ = child;
            }
            if (cancel_) child->kill();
            (void)child->write(curl_config(base_url() + "/chat/completions", api_key(), std::make_optional<Json>(body)));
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
                error = curl_error(code, base_url(), detail);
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

    void completion_loop() {
        for (;;) {
            Pending p;
            {
                std::unique_lock lock(complete_mutex_);
                complete_cv_.wait(lock, [&] { return quitting_ || complete_pending_.has_value(); });
                if (quitting_) {
                    if (complete_pending_) complete_pending_->reply(Json{{"text", ""}}, {});
                    return;
                }
                p = std::move(*complete_pending_);
                complete_pending_.reset();
            }
            std::string error;
            std::string text;
            if (ensure_server(error)) {
                const std::string prefix = p.args.value("prefix", std::string());
                const std::string suffix = p.args.value("suffix", std::string());
                const int n = std::clamp(p.args.value("maxTokens", 64), 8, 256);
                const bool local = backend().kind == BackendKind::LocalServer;
                const Json body = local ? infill_request(prefix, suffix, n) : fim_completion_request(settings_, prefix, suffix, n);
                const std::string url = local ? server_root() + "/infill" : base_url() + "/completions";
                if (auto out = post(url, body, complete_child_, complete_mutex_, error)) {
                    Json j = Json::parse(*out, nullptr, false);
                    if (!j.is_discarded()) {
                        text = clean_inline(completion_text(j), p.args.value("lineRest", std::string()),
                                            static_cast<std::size_t>(settings_.inline_max_lines));
                    }
                    error.clear();
                } else {
                    // Remplacee par une demande plus recente (curl arrete).
                    std::lock_guard lock(complete_mutex_);
                    if (complete_pending_ || quitting_) error.clear();
                }
            }
            // Une erreur de completion ne gene pas la frappe : texte vide,
            // l'erreur va dans la sortie (une fois par message different).
            if (!error.empty() && error != last_complete_error_) {
                last_complete_error_ = error;
                mod_.log("complétion : " + error);
            }
            p.reply(Json{{"text", text}}, {});
        }
    }

    void doc_loop() {
        for (;;) {
            Pending p;
            {
                std::unique_lock lock(doc_mutex_);
                doc_cv_.wait(lock, [&] { return quitting_ || !doc_queue_.empty(); });
                if (quitting_) {
                    for (auto& q : doc_queue_) q.reply(Json(), "arrêt");
                    doc_queue_.clear();
                    return;
                }
                p = std::move(doc_queue_.front());
                doc_queue_.pop_front();
            }
            std::string error;
            std::string text;
            mod_.progress("intelligence.doc", "Rédaction du commentaire", false);
            if (ensure_server(error)) {
                auto messages = doc_messages(p.args.value("kind", std::string("function")), p.args.value("language", std::string()),
                                             p.args.value("name", std::string()), p.args.value("code", std::string()),
                                             settings_.comment_language);
                Settings s = settings_;
                s.max_tokens = 320;
                s.temperature = 0.2;
                s.system_prompt = "Tu documentes du code source de façon brève et exacte.";
                if (auto out = post(base_url() + "/chat/completions", chat_request(s, messages, false), doc_child_, doc_mutex_, error)) {
                    Json j = Json::parse(*out, nullptr, false);
                    text = j.is_discarded() ? std::string() : clean_doc(chat_content(j));
                    if (text.empty()) error = "le modèle n'a rien proposé.";
                }
            }
            mod_.progress("intelligence.doc", "Rédaction du commentaire", true);
            if (error.empty()) p.reply(Json{{"text", text}}, {});
            else p.reply(Json(), error);
        }
    }

    // ── Serveur llama.cpp lance par le Mod ──

    // Le serveur est lance depuis un fil qui vit autant que le Mod : sous
    // Linux, un enfant meurt avec le fil qui l'a cree (PR_SET_PDEATHSIG).
    void launcher_loop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(launch_mutex_);
                launch_cv_.wait(lock, [&] { return launch_quit_ || !launch_tasks_.empty(); });
                if (launch_tasks_.empty()) return;
                task = std::move(launch_tasks_.front());
                launch_tasks_.pop_front();
            }
            task();
        }
    }

    bool on_launcher(const std::function<bool()>& f) {
        auto done = std::make_shared<std::promise<bool>>();
        auto result = done->get_future();
        {
            std::lock_guard lock(launch_mutex_);
            if (launch_quit_) return false;
            launch_tasks_.push_back([done, &f] { done->set_value(f()); });
        }
        launch_cv_.notify_one();
        return result.get();
    }

    // Lance le serveur au premier besoin et attend qu'il reponde.
    bool ensure_server(std::string& error) {
        const Backend b = backend();
        if (b.kind != BackendKind::LocalServer) return true;
        std::lock_guard lock(server_mutex_);
        if (server_ && server_->try_wait()) {
            // Arrete (plantage, modele illisible…) : relance.
            server_.reset();
            server_ready_ = false;
            for (auto& t : server_readers_) {
                if (t.joinable()) t.join();
            }
            server_readers_.clear();
        }
        if (server_ && server_ready_) return true;
        if (!server_ && !on_launcher([&] { return launch_server(b, error); })) return false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
        mod_.progress("intelligence", "Chargement du modèle", false);
        while (std::chrono::steady_clock::now() < deadline) {
            if (server_->try_wait()) {
                std::lock_guard l(log_mutex_);
                error = "llama-server s'est arrêté." + (server_log_.empty() ? std::string() : " " + server_log_);
                break;
            }
            auto r = eu::process::run(curl_spec(false), curl_config(server_root() + "/health", "", std::nullopt));
            if (r && r->exit_code == 0) {
                server_ready_ = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        mod_.progress("intelligence", "Chargement du modèle", true);
        if (!server_ready_ && error.empty()) error = "Le modèle local ne répond pas (délai dépassé).";
        return server_ready_;
    }

    bool launch_server(const Backend& b, std::string& error) {
        eu::process::Spec spec;
        spec.program = eu::path_from_utf8(b.server);
        spec.args = {"-m", b.model, "--host", "127.0.0.1", "--port", std::to_string(settings_.server.port), "-c", "8192"};
        const fs::path dir = spec.program.parent_path();
        if (!dir.empty() && dir.string().find(std::string(kLlamaBuild)) != std::string::npos) {
            // Version connue (telechargee) : reglages pour la completion
            // (deux requetes en parallele, reutilisation du cache).
            for (const char* a : {"-np", "2", "--cache-reuse", "256", "-ub", "1024", "-b", "1024", "--no-webui"}) spec.args.emplace_back(a);
        }
        spec.args.insert(spec.args.end(), settings_.server.args.begin(), settings_.server.args.end());
        if (!dir.empty()) {
            spec.cwd = dir;
#if !defined(_WIN32) && !defined(__APPLE__)
            std::string ld = eu::path_to_utf8(dir);
            if (auto cur = eu::process::get_env("LD_LIBRARY_PATH"); cur && !cur->empty()) ld += ":" + *cur;
            spec.env.emplace_back("LD_LIBRARY_PATH", ld);
#endif
        }
        auto child = eu::process::Child::spawn(spec);
        if (!child) {
            error = "llama-server introuvable (" + b.server + ") : téléchargez un modèle dans la vue Assistant ou réglez server.path.";
            return false;
        }
        mod_.log("llama-server lancé (port " + std::to_string(settings_.server.port) + ", " + b.label + ").");
        server_ = std::move(*child);
        server_ready_ = false;
        {
            std::lock_guard l(log_mutex_);
            server_log_.clear();
        }
        // Journaux du serveur : vidés en continu (sinon le tube se remplit).
        auto* s = server_.get();
        server_readers_.emplace_back([s] {
            char buf[4096];
            while (s->read_stdout(buf, sizeof buf) > 0) {
            }
        });
        server_readers_.emplace_back([this, s] {
            char buf[4096];
            std::string line;
            while (auto n = s->read_stderr(buf, sizeof buf)) {
                line.append(buf, n);
                for (auto nl = line.find('\n'); nl != std::string::npos; nl = line.find('\n')) {
                    const std::string l = line.substr(0, nl);
                    line.erase(0, nl + 1);
                    // Seules les erreurs remontent dans la sortie de l'IDE.
                    if (l.find("error") != std::string::npos || l.find("failed") != std::string::npos) {
                        mod_.log("llama-server : " + l);
                        std::lock_guard lk(log_mutex_);
                        server_log_ = l;
                    }
                }
            }
        });
        return true;
    }

    void stop_server() {
        std::lock_guard lock(server_mutex_);
        if (server_) {
            server_->kill();
            server_->wait();
            server_.reset();
        }
        server_ready_ = false;
        for (auto& t : server_readers_) {
            if (t.joinable()) t.join();
        }
        server_readers_.clear();
    }

    // ── Telechargement ──

    void set_progress(std::string text) {
        {
            std::lock_guard lock(mutex_);
            state_.setup.progress = std::move(text);
        }
        publish(false);
    }

    // curl -o `file` (reprise d'un .part), progression d'apres la taille.
    bool fetch(const std::string& url, const fs::path& file, std::uint64_t expected, const std::string& what, std::string& error) {
        eu::process::Spec spec;
        spec.program = eu::path_from_utf8(settings_.curl);
        spec.args = {"-fsSL", "--retry", "3", "-C", "-", "-o", eu::path_to_utf8(file), url};
        auto spawned = eu::process::Child::spawn(spec);
        if (!spawned) {
            error = curl_error(127, url, "");
            return false;
        }
        std::shared_ptr<eu::process::Child> child = std::move(*spawned);
        {
            std::lock_guard lock(child_mutex_);
            download_child_ = child;
        }
        if (download_cancel_) child->kill();
        child->close_stdin();
        std::string err;
        std::thread errs([&] {
            char b[1024];
            while (auto n = child->read_stderr(b, sizeof b)) err.append(b, n);
        });
        std::optional<int> code;
        while (!(code = child->try_wait())) {
            std::error_code ec;
            const auto got = fs::exists(file, ec) ? fs::file_size(file, ec) : 0;
            std::string p = "Téléchargement de " + what + " : " + human_size(got);
            if (expected > 0) {
                p += " / " + human_size(expected) + " (" + std::to_string(std::min<std::uint64_t>(99, got * 100 / expected)) + " %)";
            }
            set_progress(std::move(p));
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
        errs.join();
        {
            std::lock_guard lock(child_mutex_);
            download_child_.reset();
        }
        if (download_cancel_) {
            error = "Téléchargement annulé.";
            return false;
        }
        if (*code != 0) {
            while (!err.empty() && (err.back() == '\n' || err.back() == '\r')) err.pop_back();
            error = "Téléchargement de " + what + " impossible : " + (err.empty() ? "curl, code " + std::to_string(*code) : err);
            return false;
        }
        return true;
    }

    // llama-server : deja la (telecharge ou dans le PATH) ou archive officielle.
    bool ensure_llama(std::string& error) {
        if (!settings_.server.path.empty() && settings_.server.path != ServerSettings{}.path) return true;
        if (find_server(llama_dir())) return true;
        if (eu::process::find_executable("llama-server")) return true;
        const auto archive = llama_archive(mod_.init().value("platform", std::string("linux-x64")));
        if (!archive) {
            error = "Pas de llama.cpp précompilé pour cette plateforme : installez llama-server et réglez server.path.";
            return false;
        }
        std::error_code ec;
        const fs::path tmp = components_dir() / "llama.cpp" / "download";
        fs::create_directories(tmp, ec);
        const fs::path file = tmp / archive->file;
        if (!fetch(archive->url, file, 0, "llama.cpp", error)) return false;
        set_progress("Installation de llama.cpp…");
        const fs::path out = tmp / "extract";
        fs::remove_all(out, ec);
        fs::create_directories(out, ec);
        // tar lit aussi les .zip sous Windows 10+ (bsdtar) et macOS.
        auto r = eu::process::run({"tar", {"-xf", eu::path_to_utf8(file), "-C", eu::path_to_utf8(out)}, tmp, {}});
        if (!r || r->exit_code != 0) {
            error = "Extraction de llama.cpp impossible" + (r ? " : " + r->err : std::string(" (tar introuvable)"));
            return false;
        }
        const fs::path target = llama_dir();
        fs::remove_all(target, ec);
        fs::create_directories(target.parent_path(), ec);
        // Dossier unique de l'archive (llama-bXXXX/) ou contenu a plat.
        fs::path src = out;
        std::vector<fs::path> entries;
        for (const auto& e : fs::directory_iterator(out, ec)) entries.push_back(e.path());
        if (entries.size() == 1 && fs::is_directory(entries[0], ec)) src = entries[0];
        fs::rename(src, target, ec);
        if (ec) {
            error = "Installation de llama.cpp impossible : " + ec.message();
            return false;
        }
        fs::remove_all(tmp, ec);
        auto server = find_server(target);
        if (!server) {
            error = "llama-server absent de l'archive de llama.cpp.";
            return false;
        }
#if !defined(_WIN32)
        fs::permissions(*server, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
#endif
        return true;
    }

    void run_download(const CatalogModel m) {
        std::string error;
        bool ok = ensure_llama(error);
        if (ok) {
            std::error_code ec;
            fs::create_directories(models_dir(), ec);
            const fs::path final_file = models_dir() / m.file;
            const fs::path part = models_dir() / (m.file + ".part");
            if (!looks_like_gguf(final_file, m.bytes)) {
                ok = fetch(m.url, part, m.bytes, m.label, error);
                if (ok && !looks_like_gguf(part, m.bytes)) {
                    ok = false;
                    error = "Le fichier téléchargé n'est pas un modèle GGUF complet ; réessayez.";
                    fs::remove(part, ec);
                }
                if (ok) {
                    fs::rename(part, final_file, ec);
                    if (ec) {
                        ok = false;
                        error = "Installation du modèle impossible : " + ec.message();
                    }
                }
            }
            if (ok) {
                std::ofstream(state_dir() / "state.json", std::ios::binary) << Json{{"model", m.id}}.dump(2);
            }
        }
        {
            std::lock_guard lock(mutex_);
            state_.setup.downloading.clear();
            state_.setup.progress.clear();
            if (ok) state_.setup.show_models = false;
        }
        if (ok) {
            stop_server();  // autre modele : relance au prochain besoin
            resolve();
            {
                std::lock_guard lock(mutex_);
                state_.status = m.label + " installé. Tapez du code : les propositions apparaissent en gris (Tab pour accepter).";
            }
            mod_.show_message("info", m.label + " est installé : complétion IA et assistant prêts, sans connexion.");
            warming_ = false;
        } else {
            {
                std::lock_guard lock(mutex_);
                state_.status = error;
                state_.setup.error = download_cancel_ ? std::string() : error;
            }
            if (!download_cancel_) mod_.show_message("error", "Assistant : " + error);
        }
        publish(false);
    }

    eu::modsdk::Mod& mod_;
    Settings settings_;
    mutable std::mutex mutex_;
    ChatState state_;
    std::string doc_error_;
    Backend backend_;
    std::atomic<bool> cancel_{false};
    std::thread worker_;
    std::mutex child_mutex_;
    std::shared_ptr<eu::process::Child> request_;

    std::mutex server_mutex_;
    std::unique_ptr<eu::process::Child> server_;
    bool server_ready_ = false;
    std::vector<std::thread> server_readers_;
    std::mutex log_mutex_;
    std::string server_log_;
    std::atomic<bool> warming_{false};
    std::thread warm_thread_;
    std::thread launcher_;
    std::mutex launch_mutex_;
    std::condition_variable launch_cv_;
    std::deque<std::function<void()>> launch_tasks_;
    bool launch_quit_ = false;

    std::mutex complete_mutex_;
    std::condition_variable complete_cv_;
    std::optional<Pending> complete_pending_;
    std::shared_ptr<eu::process::Child> complete_child_;
    std::thread complete_thread_;
    std::string last_complete_error_;
    std::atomic<bool> quitting_{false};

    std::mutex doc_mutex_;
    std::condition_variable doc_cv_;
    std::deque<Pending> doc_queue_;
    std::shared_ptr<eu::process::Child> doc_child_;
    std::thread doc_thread_;

    bool documenting_ = false;  // fil de travail seulement

    std::thread download_thread_;
    std::atomic<bool> download_cancel_{false};
    std::shared_ptr<eu::process::Child> download_child_;
};

}  // namespace

int main() {
    eu::modsdk::Mod mod;
    AiMod ai(mod);
    mod.on_initialized([&] { ai.start(); });
    mod.on_view_opened([&](const std::string&) { ai.publish(false); });
    mod.on_view_action([&](const eu::modsdk::ViewAction& a) {
        const std::string model = a.item.starts_with("model:") ? a.item.substr(6) : std::string();
        if (a.action == "ask") ai.ask(a.value);
        else if (a.action == "new") {
            ai.new_chat();
            ai.publish(true);
        }
        else if (a.action == "stop") ai.stop();
        else if (a.action == "check") (void)ai.check();
        else if (a.action == "attach") ai.attach(true);
        else if (a.action == "detach") ai.attach(false);
        else if (a.action == "models") ai.toggle_models();
        else if ((a.action == "download" || a.action == "open") && !model.empty()) ai.download(model);
        else if (a.action == "cancelDownload") ai.cancel_download();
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
    // Etat du modele (pret, completion en ligne, nom).
    mod.command("intelligence.status", [&](const Json&) {
        ai.warm();
        return ai.status();
    });
    mod.command("intelligence.discuss", [&](const Json& args) {
        if (args.is_array() && !args.empty() && args[0].is_object()) ai.discuss(args[0]);
        return Json();
    });
    mod.command("intelligence.downloadModel", [&](const Json& args) {
        ai.download(args.is_array() && !args.empty() && args[0].is_string() ? args[0].get<std::string>() : catalog().front().id);
        return Json();
    });
    mod.command("intelligence.openChat", [&](const Json&) {
        ai.open_chat();
        return Json();
    });
    mod.command("intelligence.documentFunction", [&](const Json& args) {
        ai.document_function(args);
        return Json();
    });
    mod.command("intelligence.documentFile", [&](const Json& args) {
        ai.document_file(args);
        return Json();
    });
    mod.command("intelligence.explain", [&](const Json& args) {
        ai.discuss_code(args, false, "Explique ce code simplement : ce qu'il fait, comment, et les points d'attention.");
        return Json();
    });
    mod.command("intelligence.discussCode", [&](const Json& args) {
        ai.discuss_code(args, false, {});
        return Json();
    });
    mod.command("intelligence.discussFile", [&](const Json& args) {
        ai.discuss_code(args, true, {});
        return Json();
    });
    mod.command_async("intelligence.complete", [&](const Json& args, eu::modsdk::Mod::Reply reply) { ai.complete(args, std::move(reply)); });
    mod.command_async("intelligence.document", [&](const Json& args, eu::modsdk::Mod::Reply reply) { ai.document(args, std::move(reply)); });
    mod.on_shutdown([&] { ai.stop_all(); });
    return mod.run();
}
