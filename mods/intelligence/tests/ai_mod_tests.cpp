// Le Mod Intelligence lance par l'hote, avec un faux curl (tests/fake_curl.cpp).
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <fstream>
#include <sstream>
#include <thread>

#include "europa/base/path.hpp"
#include "europa/mods/host.hpp"

namespace fs = std::filesystem;
using eu::Json;

namespace {

template <class Pred>
std::optional<Json> wait_event(eu::mods::Host& h, Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        while (auto e = h.poll()) {
            if (pred(*e)) return e;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return std::nullopt;
}

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

std::string read(const fs::path& p) {
    std::ifstream in(p);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

eu::mods::HostConfig config(const fs::path& ws, const std::string& endpoint) {
    eu::mods::HostConfig c;
    c.mod_dirs = {EUROPA_MODS_BUILD_DIR};
    c.workspace = ws;
    c.disabled = {"com.europaide.git", "com.europaide.docker", "com.europaide.web"};
    c.settings = Json{{"com.europaide.intelligence",
                       {{"enabled", true}, {"endpoint", endpoint}, {"apiKeyEnv", "EUROPA_TEST_AI_KEY"},
                        {"curlPath", eu::path_to_utf8(EUROPA_FAKE_CURL)}}}};
    return c;
}

bool is_chat(const Json& e) {
    return e.value("type", "") == "view" && e.value("view", "") == "intelligence.chat";
}

}  // namespace

TEST_CASE("le Mod Intelligence converse en flux avec le modele", "[ai][integration]") {
    const auto ws = fs::temp_directory_path() / "europa-ai-mod-test";
    fs::remove_all(ws);
    fs::create_directories(ws);
    std::ofstream(ws / "a.cpp") << "int main() { return 0; }\n";
    const auto log = ws / "curl.log";
    set_env("FAKE_CURL_LOG", eu::path_to_utf8(log));
    set_env("EUROPA_TEST_AI_KEY", "sk-secret");

    eu::mods::Host h(config(ws, "http://127.0.0.1:8080/v1"));
    h.start();
    h.post(Json{{"type", "viewOpened"}, {"view", "intelligence.chat"}});
    REQUIRE(wait_event(h, [](const Json& e) { return is_chat(e) && e.value("message", "") == "http://127.0.0.1:8080/v1"; }));

    // Fichier ouvert dans l'IDE : proposé en pièce jointe.
    h.post(Json{{"type", "didOpen"}, {"path", eu::path_to_utf8(ws / "a.cpp")}, {"language", "cpp"}});
    REQUIRE(wait_event(h, [](const Json& e) { return is_chat(e) && e.dump().find("Joindre a.cpp") != std::string::npos; }));
    h.post(Json{{"type", "viewAction"}, {"view", "intelligence.chat"}, {"action", "attach"}});
    REQUIRE(wait_event(h, [](const Json& e) { return is_chat(e) && e.dump().find("Retirer a.cpp") != std::string::npos; }));

    h.post(Json{{"type", "viewAction"}, {"view", "intelligence.chat"}, {"action", "ask"}, {"value", "Que fait ce programme ?"}});
    auto done = wait_event(h, [](const Json& e) {
        return is_chat(e) && e.value("message", "") != "Réponse en cours…" && e.dump().find("Bonjour !") != std::string::npos;
    });
    REQUIRE(done);
    const auto& messages = (*done)["conversation"]["messages"];
    REQUIRE(messages.size() == 2);
    CHECK(messages[0]["role"] == "user");
    CHECK(messages[0]["markdown"] == "Que fait ce programme ?\n\n📎 a.cpp");
    CHECK(messages[1]["role"] == "assistant");
    CHECK(messages[1]["markdown"] == "Bonjour !");

    // La cle passe par la configuration sur stdin, jamais par les arguments.
    const auto calls = read(log);
    CHECK(calls.find("ARGS -sS -N --fail-with-body --connect-timeout 10 -K -") != std::string::npos);
    CHECK(calls.find("Authorization: Bearer sk-secret") != std::string::npos);
    CHECK(calls.find("int main() { return 0; }") != std::string::npos);

    h.post(Json{{"type", "command"}, {"command", "intelligence.checkConnection"}, {"requestId", 1}});
    auto r = wait_event(h, [](const Json& e) { return e.value("type", "") == "result"; });
    REQUIRE(r);
    CHECK((*r)["result"].get<std::string>().find("qwen2.5-coder-7b") != std::string::npos);

    h.post(Json{{"type", "viewAction"}, {"view", "intelligence.chat"}, {"action", "new"}});
    REQUIRE(wait_event(h, [](const Json& e) { return is_chat(e) && e.contains("conversation") && e["conversation"]["messages"].empty(); }));
}

TEST_CASE("le Mod Intelligence explique les erreurs de connexion", "[ai][integration]") {
    const auto ws = fs::temp_directory_path() / "europa-ai-mod-test-err";
    fs::remove_all(ws);
    fs::create_directories(ws);
    std::ofstream(ws / "b.css") << "a {}\n";
    eu::mods::Host h(config(ws, "http://refused:1/v1"));
    h.start();
    // Document ouvert avant le demarrage du Mod : l'hote le lui annonce.
    h.post(Json{{"type", "didOpen"}, {"path", eu::path_to_utf8(ws / "b.css")}, {"language", "css"}, {"text", "a {}\n"}});
    h.post(Json{{"type", "viewOpened"}, {"view", "intelligence.chat"}});
    REQUIRE(wait_event(h, [](const Json& e) { return is_chat(e) && e.dump().find("Joindre b.css") != std::string::npos; }));
    h.post(Json{{"type", "viewAction"}, {"view", "intelligence.chat"}, {"action", "ask"}, {"value", "Bonjour"}});
    auto m = wait_event(h, [](const Json& e) { return e.value("type", "") == "message" && e.value("level", "") == "error"; });
    REQUIRE(m);
    CHECK((*m)["text"].get<std::string>().find("Aucun serveur ne répond") != std::string::npos);
    auto v = wait_event(h, [](const Json& e) { return is_chat(e) && e.value("message", "").find("Aucun serveur") != std::string::npos; });
    REQUIRE(v);
}

TEST_CASE("le Mod Intelligence complete le code et redige la documentation", "[ai][integration]") {
    const auto ws = fs::temp_directory_path() / "europa-ai-mod-test-inline";
    fs::remove_all(ws);
    fs::create_directories(ws);
    eu::mods::Host h(config(ws, "http://127.0.0.1:8080/v1"));
    h.start();
    // L'interface annonce les propositions en ligne du Mod (clause when).
    auto providers = wait_event(h, [](const Json& e) { return e.value("type", "") == "inlineCompletionProviders"; });
    REQUIRE(providers);
    REQUIRE((*providers)["providers"].size() == 1);
    CHECK((*providers)["providers"][0]["command"] == "intelligence.complete");
    CHECK((*providers)["providers"][0]["when"] == "intelligence.inline");
    // Demarre au premier document ouvert ; cles de contexte et barre d'etat :
    // modele pret, completion en ligne active.
    h.post(Json{{"type", "didOpen"}, {"path", eu::path_to_utf8(ws / "A.java")}, {"language", "java"}, {"text", "class A {}"}});
    // (Les deux evenements arrivent dans un ordre quelconque.)
    bool inline_on = false;
    Json st;
    auto both = wait_event(h, [&](const Json& e) {
        if (e.value("type", "") == "context" && e.contains("values") && e["values"].value("intelligence.inline", false)) inline_on = true;
        if (e.value("type", "") == "status" && e.value("id", "") == "intelligence.model") st = e;
        return inline_on && !st.is_null();
    });
    REQUIRE(both);
    CHECK(st["command"] == "intelligence.openChat");
    h.post(Json{{"type", "command"}, {"command", "intelligence.status"}, {"requestId", 6}});
    auto ready = wait_event(h, [](const Json& e) { return e.value("type", "") == "result" && e.value("requestId", 0) == 6; });
    REQUIRE(ready);
    CHECK((*ready)["result"]["ready"] == true);

    h.post(Json{{"type", "command"},
                {"command", "intelligence.complete"},
                {"args", Json::array({Json{{"prefix", "int add(int a, int b) { return "}, {"suffix", ")"}, {"lineRest", ")"}}})},
                {"requestId", 7}});
    auto r = wait_event(h, [](const Json& e) { return e.value("type", "") == "result" && e.value("requestId", 0) == 7; });
    REQUIRE(r);
    CHECK((*r)["result"]["text"] == "a + b");

    h.post(Json{{"type", "command"},
                {"command", "intelligence.document"},
                {"args", Json::array({Json{{"kind", "function"}, {"language", "java"}, {"name", "add"}, {"code", "int add(int a, int b) {}"}}})},
                {"requestId", 8}});
    r = wait_event(h, [](const Json& e) { return e.value("type", "") == "result" && e.value("requestId", 0) == 8; });
    REQUIRE(r);
    CHECK((*r)["result"]["text"] == "Additionne a et b.\n@param a premier terme");

    // Menu de l'editeur : le Mod repere la fonction au curseur, fait rediger
    // le commentaire et l'insere au-dessus (modification d'espace de travail).
    const auto calc = ws / "Calc.java";
    h.post(Json{{"type", "didOpen"}, {"path", eu::path_to_utf8(calc)}, {"language", "java"},
                {"text", "class Calc {\n    int add(int a, int b) {\n        return a + b;\n    }\n}\n"}});
    h.post(Json{{"type", "command"},
                {"command", "intelligence.documentFunction"},
                {"args", Json::array({eu::path_to_utf8(calc), Json{{"line", 2}, {"column", 8}}})},
                {"requestId", 10}});
    auto edit = wait_event(h, [](const Json& e) { return e.value("type", "") == "applyEdit"; });
    REQUIRE(edit);
    const Json changes = (*edit)["edit"]["changes"];
    REQUIRE(changes.size() == 1);
    const Json first = changes.begin().value()[0];
    CHECK(first["range"]["start"]["line"] == 1);
    CHECK(first["range"]["start"]["character"] == 0);
    CHECK(first["newText"] == "    /**\n     * Additionne a et b.\n     * @param a premier terme\n     */\n");

    // Fichier hors du projet : l'hote refuse la modification ; le Mod le dit
    // au lieu d'annoncer un commentaire ajoute.
    const auto outside = fs::temp_directory_path() / "europa-ai-hors-projet" / "Out.java";
    fs::create_directories(outside.parent_path());
    std::ofstream(outside) << "class Out {\n    int add(int a, int b) {\n        return a + b;\n    }\n}\n";
    h.post(Json{{"type", "didOpen"}, {"path", eu::path_to_utf8(outside)}, {"language", "java"},
                {"text", "class Out {\n    int add(int a, int b) {\n        return a + b;\n    }\n}\n"}});
    h.post(Json{{"type", "command"},
                {"command", "intelligence.documentFunction"},
                {"args", Json::array({eu::path_to_utf8(outside), Json{{"line", 2}, {"column", 8}}})},
                {"requestId", 11}});
    auto refused = wait_event(h, [](const Json& e) {
        return e.value("type", "") == "message" && e.value("text", "").find("non ajouté") != std::string::npos;
    });
    REQUIRE(refused);
    CHECK((*refused)["level"] == "error");

    // Extrait joint a la conversation, question posee tout de suite.
    h.post(Json{{"type", "command"},
                {"command", "intelligence.discuss"},
                {"args", Json::array({Json{{"title", "add (A.java)"}, {"code", "int add() {}"}, {"question", "Explique ce code."}}})},
                {"requestId", 9}});
    auto v = wait_event(h, [](const Json& e) { return is_chat(e) && e.dump().find("📎 add (A.java)") != std::string::npos; });
    REQUIRE(v);
}
