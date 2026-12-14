#include "lsp_session.hpp"

#include <cctype>
#include <cstdio>

#include "europa/base/path.hpp"

namespace eu::mods {

std::string path_to_uri(const std::filesystem::path& path) {
    const auto generic = path.lexically_normal().generic_u8string();
    const std::string p(reinterpret_cast<const char*>(generic.data()), generic.size());
    std::string out = "file://";
    if (!p.empty() && p.front() != '/') out += '/';  // C:/… sous Windows
    for (unsigned char c : p) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || (c == ':' && out.size() <= 10)) {
            out += static_cast<char>(c);
        } else {
            char buf[4];
            std::snprintf(buf, sizeof buf, "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

std::filesystem::path uri_to_path(std::string_view uri) {
    if (uri.starts_with("file://")) uri.remove_prefix(7);
    std::string out;
    for (std::size_t i = 0; i < uri.size(); ++i) {
        if (uri[i] == '%' && i + 2 < uri.size() && std::isxdigit(static_cast<unsigned char>(uri[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(uri[i + 2]))) {
            out += static_cast<char>(std::stoi(std::string(uri.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else {
            out += uri[i];
        }
    }
    // /C:/… -> C:/…
    if (out.size() >= 3 && out[0] == '/' && std::isalpha(static_cast<unsigned char>(out[1])) && out[2] == ':') out.erase(0, 1);
    return path_from_utf8(out).make_preferred();
}

Json configuration_section(const Json& settings, std::string_view section) {
    if (section.empty()) return settings;
    const Json* cur = &settings;
    while (!section.empty()) {
        const auto dot = section.find('.');
        const std::string key(section.substr(0, dot));
        if (!cur->is_object() || !cur->contains(key)) return Json::object();
        cur = &(*cur)[key];
        if (dot == std::string_view::npos) break;
        section.remove_prefix(dot + 1);
    }
    return *cur;
}

namespace {

Json client_capabilities() {
    const Json symbol_kinds = [] {
        Json k = Json::array();
        for (int i = 1; i <= 26; ++i) k.push_back(i);
        return k;
    }();
    return Json{
        {"general", {{"positionEncodings", {"utf-16"}}}},
        {"workspace",
         {{"configuration", true},
          {"workspaceFolders", true},
          {"applyEdit", true},
          {"workspaceEdit", {{"documentChanges", true}, {"resourceOperations", {"create", "rename", "delete"}}}},
          {"fileOperations", {{"willRename", true}, {"didRename", true}}},
          {"executeCommand", {{"dynamicRegistration", false}}},
          {"symbol", {{"symbolKind", {{"valueSet", symbol_kinds}}}}},
          {"didChangeConfiguration", {{"dynamicRegistration", false}}},
          {"diagnostics", {{"refreshSupport", true}}}}},
        {"window", {{"workDoneProgress", true}, {"showDocument", {{"support", true}}}}},
        {"textDocument",
         {{"synchronization", {{"didSave", true}, {"dynamicRegistration", false}}},
          {"completion",
           {{"completionItem", {{"snippetSupport", true}, {"documentationFormat", {"plaintext", "markdown"}}, {"insertReplaceSupport", false}}},
            {"contextSupport", true}}},
          {"hover", {{"contentFormat", {"plaintext", "markdown"}}}},
          {"signatureHelp", {{"signatureInformation", {{"documentationFormat", {"plaintext"}}}}}},
          {"definition", {{"linkSupport", false}}},
          {"declaration", {{"linkSupport", false}}},
          {"typeDefinition", {{"linkSupport", false}}},
          {"implementation", {{"linkSupport", false}}},
          {"references", {{"dynamicRegistration", false}}},
          {"documentHighlight", {{"dynamicRegistration", false}}},
          {"rename", {{"prepareSupport", true}}},
          {"codeAction",
           {{"codeActionLiteralSupport",
             {{"codeActionKind",
               {{"valueSet", {"", "quickfix", "refactor", "refactor.extract", "refactor.inline", "refactor.rewrite", "source",
                              "source.organizeImports", "source.generate"}}}}}},
            {"isPreferredSupport", true},
            {"resolveSupport", {{"properties", {"edit"}}}},
            {"dataSupport", true}}},
          {"formatting", {{"dynamicRegistration", false}}},
          {"rangeFormatting", {{"dynamicRegistration", false}}},
          {"publishDiagnostics", {{"relatedInformation", false}}},
          {"documentSymbol", {{"hierarchicalDocumentSymbolSupport", true}, {"symbolKind", {{"valueSet", symbol_kinds}}}}},
          {"typeHierarchy", {{"dynamicRegistration", false}}},
          {"callHierarchy", {{"dynamicRegistration", false}}},
          {"colorProvider", {{"dynamicRegistration", false}}}}}};
}

}  // namespace

Expected<std::shared_ptr<LspSession>> LspSession::start(LspServerSpec spec, const std::vector<std::filesystem::path>& roots, Callbacks callbacks) {
    const std::filesystem::path root = roots.empty() ? std::filesystem::path() : roots.front();
    auto conn = rpc::ChildConnection::spawn(spec.process);
    if (!conn) return std::unexpected(conn.error());
    std::shared_ptr<LspSession> s(new LspSession(std::move(spec), std::move(*conn)));
    for (const auto& r : roots) s->folders_.push_back(Json{{"uri", path_to_uri(r)}, {"name", path_to_utf8(r.filename())}});
    s->install_handlers(callbacks);
    std::weak_ptr<LspSession> weak = s;
    auto on_notification = callbacks.on_notification;
    s->on_notification_ = on_notification;
    s->conn_->peer().on_other_notification([on_notification](std::string_view method, const Json& params) {
        if (on_notification) on_notification(std::string(method), params);
    });
    auto on_exit = callbacks.on_exit;
    s->conn_->start({callbacks.on_stderr, [weak, on_exit](int code) {
                         bool was_ready = false;
                         if (auto self = weak.lock()) was_ready = self->ready();
                         if (on_exit) on_exit(code, was_ready);
                     }});

    const std::string root_uri = path_to_uri(root);
    Json params{{"processId", nullptr},
                {"clientInfo", {{"name", "EuropaIDE"}}},
                {"rootUri", root_uri},
                {"rootPath", path_to_utf8(root)},
                {"workspaceFolders", [&] {
                     Json folders = Json::array();
                     for (const auto& r : roots) folders.push_back(Json{{"uri", path_to_uri(r)}, {"name", path_to_utf8(r.filename())}});
                     return folders;
                 }()},
                {"capabilities", client_capabilities()},
                {"initializationOptions", s->spec_.initialization_options}};
    auto on_ready = callbacks.on_ready;
    s->conn_->peer().request("initialize", std::move(params), [weak, on_ready](rpc::Result r) {
        auto self = weak.lock();
        if (!self) return;
        if (!r) {
            if (on_ready) on_ready(false, r.error().message);
            return;
        }
        std::vector<std::function<void()>> queued;
        {
            std::lock_guard lock(self->mutex_);
            self->capabilities_ = r->value("capabilities", Json::object());
            self->ready_ = true;
            queued.swap(self->queued_);
        }
        self->conn_->peer().notify("initialized", Json::object());
        self->conn_->peer().notify("workspace/didChangeConfiguration", Json{{"settings", self->spec_.settings}});
        for (auto& q : queued) q();
        if (on_ready) on_ready(true, {});
    });
    return s;
}

LspSession::LspSession(LspServerSpec spec, std::unique_ptr<rpc::ChildConnection> conn)
    : spec_(std::move(spec)), conn_(std::move(conn)) {}

LspSession::~LspSession() { conn_.reset(); }

void LspSession::install_handlers(const Callbacks& callbacks) {
    auto& p = conn_->peer();
    const Json settings = spec_.settings;
    p.on_request("workspace/configuration", [settings](const Json& params) -> rpc::Result {
        Json out = Json::array();
        for (const auto& item : params.value("items", Json::array())) {
            out.push_back(configuration_section(settings, item.value("section", std::string())));
        }
        return out;
    });
    p.on_request("client/registerCapability", [](const Json&) -> rpc::Result { return nullptr; });
    p.on_request("client/unregisterCapability", [](const Json&) -> rpc::Result { return nullptr; });
    p.on_request("window/workDoneProgress/create", [](const Json&) -> rpc::Result { return nullptr; });
    p.on_request("window/showMessageRequest", [](const Json&) -> rpc::Result { return nullptr; });
    auto apply_edit = callbacks.on_apply_edit;
    p.on_request("workspace/applyEdit", [apply_edit](const Json& params) -> rpc::Result {
        if (!apply_edit) return Json{{"applied", false}};
        apply_edit(params);
        return Json{{"applied", true}};
    });
    auto show_document = callbacks.on_show_document;
    p.on_request("window/showDocument", [show_document](const Json& params) -> rpc::Result {
        if (!show_document) return Json{{"success", false}};
        show_document(params);
        return Json{{"success", true}};
    });
    std::weak_ptr<LspSession> weak = weak_from_this();
    p.on_request("workspace/workspaceFolders", [weak](const Json&) -> rpc::Result {
        auto self = weak.lock();
        if (!self) return nullptr;
        std::lock_guard lock(self->mutex_);
        return self->folders_;
    });
    p.on_request("workspace/diagnostic/refresh", [weak](const Json&) -> rpc::Result {
        if (auto self = weak.lock()) self->pull_all_diagnostics();
        return nullptr;
    });
}

void LspSession::notify(const std::string& method, Json params) {
    if (method == "workspace/didChangeWorkspaceFolders") {
        std::lock_guard lock(mutex_);
        const auto& ev = params.value("event", Json::object());
        Json kept = Json::array();
        for (const auto& f : folders_) {
            bool gone = false;
            for (const auto& r : ev.value("removed", Json::array())) gone = gone || r.value("uri", std::string()) == f.value("uri", std::string());
            if (!gone) kept.push_back(f);
        }
        for (const auto& a : ev.value("added", Json::array())) kept.push_back(a);
        folders_ = std::move(kept);
    }
    send_or_queue([this, method, params = std::move(params)]() mutable { conn_->peer().notify(method, std::move(params)); });
}

bool LspSession::ready() const {
    std::lock_guard lock(mutex_);
    return ready_;
}

Json LspSession::capabilities() const {
    std::lock_guard lock(mutex_);
    return capabilities_;
}

void LspSession::send_or_queue(std::function<void()> send) {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        if (!ready_) {
            queued_.push_back(std::move(send));
            return;
        }
    }
    send();
}

void LspSession::did_open(const std::filesystem::path& path, const std::string& language, int version, const std::string& text) {
    send_or_queue([this, uri = path_to_uri(path), language, version, text] {
        {
            std::lock_guard lock(mutex_);
            open_uris_.insert(uri);
        }
        conn_->peer().notify("textDocument/didOpen",
                             Json{{"textDocument", {{"uri", uri}, {"languageId", language}, {"version", version}, {"text", text}}}});
        pull_diagnostics(uri);
    });
}

void LspSession::did_change(const std::filesystem::path& path, int version, const std::string& text) {
    send_or_queue([this, uri = path_to_uri(path), version, text] {
        conn_->peer().notify("textDocument/didChange", Json{{"textDocument", {{"uri", uri}, {"version", version}}},
                                                             {"contentChanges", Json::array({{{"text", text}}})}});
        pull_all_diagnostics(uri);
    });
}

void LspSession::did_save(const std::filesystem::path& path) {
    send_or_queue([this, uri = path_to_uri(path)] {
        conn_->peer().notify("textDocument/didSave", Json{{"textDocument", {{"uri", uri}}}});
        pull_all_diagnostics(uri);
    });
}

void LspSession::did_close(const std::filesystem::path& path) {
    send_or_queue([this, uri = path_to_uri(path)] {
        {
            std::lock_guard lock(mutex_);
            open_uris_.erase(uri);
            pull_seq_.erase(uri);
        }
        conn_->peer().notify("textDocument/didClose", Json{{"textDocument", {{"uri", uri}}}});
    });
}

bool LspSession::pulls_diagnostics() const {
    std::lock_guard lock(mutex_);
    return capabilities_.contains("diagnosticProvider") && !capabilities_["diagnosticProvider"].is_null() &&
           capabilities_["diagnosticProvider"] != false;
}

void LspSession::pull_diagnostics(const std::string& uri) {
    if (!pulls_diagnostics() || !on_notification_) return;
    std::uint64_t seq;
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        seq = ++pull_seq_[uri];
    }
    std::weak_ptr<LspSession> weak = weak_from_this();
    conn_->peer().request("textDocument/diagnostic", Json{{"textDocument", {{"uri", uri}}}}, [weak, uri, seq](rpc::Result r) {
        auto self = weak.lock();
        if (!self || !r || !r->is_object()) return;
        {
            std::lock_guard lock(self->mutex_);
            // Reponse depassee par une demande plus recente, ou document ferme.
            auto it = self->pull_seq_.find(uri);
            if (it == self->pull_seq_.end() || it->second != seq) return;
        }
        // « unchanged » : rien a remettre (aucun previousResultId n'est envoye).
        if (r->value("kind", std::string()) != "full") return;
        self->on_notification_("textDocument/publishDiagnostics",
                               Json{{"uri", uri}, {"diagnostics", r->value("items", Json::array())}});
        // Documents lies (relatedDocuments) : diagnostics complets eux aussi.
        if (r->contains("relatedDocuments") && (*r)["relatedDocuments"].is_object()) {
            for (const auto& [other, report] : (*r)["relatedDocuments"].items()) {
                if (report.value("kind", std::string()) == "full") {
                    self->on_notification_("textDocument/publishDiagnostics",
                                           Json{{"uri", other}, {"diagnostics", report.value("items", Json::array())}});
                }
            }
        }
    });
}

void LspSession::pull_all_diagnostics(const std::string& first) {
    if (!pulls_diagnostics()) return;
    std::vector<std::string> uris;
    {
        std::lock_guard lock(mutex_);
        uris.assign(open_uris_.begin(), open_uris_.end());
    }
    if (!first.empty()) pull_diagnostics(first);
    for (const auto& u : uris) {
        if (u != first) pull_diagnostics(u);
    }
}

void LspSession::request(const std::string& method, Json params, rpc::Peer::ResponseCallback callback) {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) {
            callback(std::unexpected(rpc::ResponseError{rpc::codes::ConnectionClosed, "serveur arrete", nullptr}));
            return;
        }
        if (!ready_) {
            queued_.push_back([this, method, params = std::move(params), callback]() mutable {
                conn_->peer().request(method, std::move(params), std::move(callback));
            });
            return;
        }
    }
    conn_->peer().request(method, std::move(params), std::move(callback));
}

void LspSession::stop() {
    bool was_ready;
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
        was_ready = ready_;
        queued_.clear();
    }
    if (was_ready) {
        (void)conn_->peer().call("shutdown", nullptr, std::chrono::milliseconds(1500));
        conn_->peer().notify("exit", nullptr);
    }
    conn_->stop(std::chrono::milliseconds(1500));
}

}  // namespace eu::mods
