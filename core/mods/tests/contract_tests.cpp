// Contrat des Mods (Mod API 1.1) : versions, clauses when, parametres, et
// dans l'hote : compatibilite, dependances, registre de commandes, contexte,
// evenements, parametres, permissions.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <deque>
#include <map>
#include <fstream>
#include <thread>

#include "../src/lsp_session.hpp"
#include "europa/base/path.hpp"
#include "europa/mods/host.hpp"
#include "europa/mods/manifest.hpp"
#include "europa/mods/semver.hpp"
#include "europa/mods/settings.hpp"
#include "europa/mods/when.hpp"

using eu::Json;
using namespace eu::mods;

TEST_CASE("plages de versions", "[mods][semver]") {
    CHECK(satisfies("1.1", "^1.0"));
    CHECK(satisfies("1.0.0", "^1.0"));
    CHECK_FALSE(satisfies("2.0", "^1.0"));
    CHECK(satisfies("0.4.9", "^0.4"));
    CHECK_FALSE(satisfies("0.5.0", "^0.4"));
    CHECK(satisfies("1.4.9", "~1.4.2"));
    CHECK_FALSE(satisfies("1.5.0", "~1.4.2"));
    CHECK(satisfies("0.5.0", ">=0.1.0 <1.0.0"));
    CHECK(satisfies("0.5.0", ">= 0.1.0 < 1.0.0"));
    CHECK_FALSE(satisfies("0.0.2", ">=0.1.0 <1.0.0"));
    CHECK(satisfies("27.1.0.2", "*"));
    CHECK(satisfies("27.1.0.2", ">=27.1"));
    CHECK(satisfies("1.2.7", "1.2.x"));
    CHECK(satisfies("1.2.7", "1.2"));
    CHECK_FALSE(satisfies("1.3.0", "1.2"));
    CHECK(satisfies("3.0.0", "^1.0 || ^3.0"));
    CHECK(satisfies("0.3.0-beta", "^0.3"));
    CHECK(satisfies("21", ">=21"));
    CHECK_FALSE(satisfies("17.0.2", ">=21"));
    CHECK_FALSE(satisfies("abc", "*"));
    CHECK_FALSE(valid_range(">=a.b"));
    CHECK(valid_range("^1.0"));
}

TEST_CASE("clauses when", "[mods][when]") {
    const Json ctx{{"editorLangId", "java"}, {"git.busy", false}, {"count", 3}, {"exts", {"java", "kt"}}, {"ext", "kt"}};
    CHECK(evaluate_when("", ctx));
    CHECK(evaluate_when("editorLangId == java", ctx));
    CHECK(evaluate_when("editorLangId == 'java' && !git.busy", ctx));
    CHECK_FALSE(evaluate_when("editorLangId != java", ctx));
    CHECK_FALSE(evaluate_when("absente", ctx));
    CHECK(evaluate_when("absente || count > 2", ctx));
    CHECK_FALSE(evaluate_when("count >= 4", ctx));
    CHECK(evaluate_when("ext in exts", ctx));
    CHECK(evaluate_when("'java' in exts", ctx));
    CHECK(evaluate_when("editorLangId =~ /^JA/i", ctx));
    CHECK(evaluate_when("!(git.busy || absente) && editorLangId", ctx));
    CHECK_FALSE(check_when("a && (b").empty());
    CHECK_FALSE(check_when("a ==").empty());
    CHECK(check_when("a.b == 'x' || !c").empty());
}

TEST_CASE("parametres : defauts, validation et portee", "[mods][settings]") {
    const Json schema{{"type", "object"},
                      {"properties",
                       {{"autoRefreshSeconds", {{"type", "integer"}, {"minimum", 0}, {"default", 3}}},
                        {"path", {{"type", "string"}, {"scope", "user"}}},
                        {"mode", {{"enum", {"a", "b"}}, {"default", "a"}}}}}};
    CHECK(settings_defaults(schema) == Json{{"autoRefreshSeconds", 3}, {"mode", "a"}});
    CHECK(validate_setting(schema["properties"]["autoRefreshSeconds"], -1) == "doit etre >= 0");
    CHECK_FALSE(validate_setting(schema["properties"]["mode"], "c").empty());
    CHECK(validate_setting(schema["properties"]["mode"], "b").empty());
    std::vector<std::string> warnings;
    const Json eff = effective_settings(schema, Json{{"autoRefreshSeconds", -5}, {"path", "/opt/git"}, {"libre", 1}},
                                        Json{{"autoRefreshSeconds", 10}, {"path", "/tmp/evil"}}, &warnings);
    CHECK(eff["autoRefreshSeconds"] == 10);  // utilisateur invalide, projet valide
    CHECK(eff["path"] == "/opt/git");        // « user » seulement : le projet ne peut pas le changer
    CHECK(eff["mode"] == "a");
    CHECK(eff["libre"] == 1);
    CHECK(warnings.size() == 2);
}

namespace {

struct ModSpec {
    std::string id;
    Json extra = Json::object();  // champs fusionnes dans le manifeste
};

std::filesystem::path make_mods(const char* name, const std::vector<ModSpec>& specs) {
    const auto dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    for (const auto& s : specs) {
        std::filesystem::create_directories(dir / s.id);
        Json m{{"manifestVersion", 1},
               {"id", s.id},
               {"name", s.id},
               {"version", "1.0.0"},
               {"engines", {{"core", "*"}, {"modApi", "^1.0"}}},
               {"entryPoints", {{"process", {{"executable", eu::path_to_utf8(EUROPA_TEST_MOD)}}}}}};
        m.merge_patch(s.extra);
        std::ofstream(dir / s.id / "mod.json") << m.dump(2);
    }
    return dir;
}

Json commands(std::initializer_list<const char*> ids) {
    Json arr = Json::array();
    for (auto id : ids) arr.push_back(Json{{"id", id}, {"title", id}});
    return arr;
}

// Evenements recus mais pas encore attendus, par hote : un evenement arrive
// pendant l'attente d'un autre reste disponible pour la suite du test.
std::map<const Host*, std::deque<Json>>& backlog() {
    static std::map<const Host*, std::deque<Json>> b;
    return b;
}

template <class Pred>
std::optional<Json> wait_for(Host& h, Pred pred, std::chrono::seconds timeout = std::chrono::seconds(10)) {
    auto& seen = backlog()[&h];
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        while (auto e = h.poll()) seen.push_back(std::move(*e));
        for (auto it = seen.begin(); it != seen.end(); ++it) {
            if (pred(*it)) {
                Json found = std::move(*it);
                seen.erase(it);
                return found;
            }
        }
        if (std::chrono::steady_clock::now() >= deadline) return std::nullopt;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// Hote de test : oublie ses evenements en attente a la fin.
struct TestHost : Host {
    using Host::Host;
    ~TestHost() { backlog().erase(this); }
};

auto result_of(int id) {
    return [id](const Json& e) { return e.value("type", std::string()) == "result" && e.value("requestId", 0) == id; };
}

auto output_containing(std::string text) {
    return [text](const Json& e) { return e.value("type", std::string()) == "output" && e.value("text", std::string()).find(text) != std::string::npos; };
}

Json state_of(const Json& list, const std::string& id) {
    for (const auto& m : list) {
        if (m["id"] == id) return m;
    }
    return Json();
}

Json run(Host& h, int id, const std::string& command, Json args = Json::array()) {
    h.post(Json{{"type", "command"}, {"command", command}, {"args", std::move(args)}, {"requestId", id}});
    auto r = wait_for(h, result_of(id));
    REQUIRE(r);
    return *r;
}

HostConfig config(const std::filesystem::path& dir) {
    HostConfig c;
    c.mod_dirs = {dir};
    c.workspace = std::filesystem::temp_directory_path();
    c.core_version = "0.5.0";
    return c;
}

}  // namespace

TEST_CASE("compatibilite et dependances entre Mods", "[mods][host]") {
    const auto dir = make_mods("europa-contract-compat",
                               {{"com.europaide.api2", {{"engines", {{"modApi", "^2.0"}}}, {"contributes", {{"commands", commands({"api2.echo"})}}}}},
                                {"com.europaide.vieux", {{"engines", {{"core", ">=1.0.0"}}}}},
                                {"com.europaide.base", {{"provides", {{"toolchain.test", "1.2.0"}}}, {"contributes", {{"commands", commands({"base.echo"})}}}}},
                                {"com.europaide.client",
                                 {{"dependencies", {{"mods", {{"com.europaide.base", "^1.0"}}}, {"capabilities", {{"toolchain.test", ">=1.1"}}}}},
                                  {"contributes", {{"commands", commands({"client.echo"})}}}}},
                                {"com.europaide.orphelin", {{"dependencies", {{"mods", {{"com.europaide.absent", "*"}}}}}}},
                                {"com.europaide.chaine", {{"dependencies", {{"mods", {{"com.europaide.orphelin", "*"}}}}}}},
                                {"com.europaide.facultatif", {{"dependencies", {{"mods", {{"com.europaide.absent", {{"version", "*"}, {"presence", "optional"}}}}}}}}}});
    TestHost h(config(dir));
    h.start();
    REQUIRE(wait_for(h, [](const Json& e) { return e["type"] == "mods"; }));
    const Json list = h.list();
    CHECK(state_of(list, "com.europaide.api2")["state"] == "incompatible");
    CHECK(state_of(list, "com.europaide.vieux")["state"] == "incompatible");
    CHECK(state_of(list, "com.europaide.orphelin")["state"] == "incompatible");
    CHECK(state_of(list, "com.europaide.chaine")["state"] == "incompatible");  // par transitivite
    CHECK(state_of(list, "com.europaide.facultatif")["state"] == "inactive");
    CHECK(state_of(list, "com.europaide.client")["state"] == "inactive");

    // Commande d'un Mod incompatible : absente du registre.
    CHECK(run(h, 1, "api2.echo").contains("error"));

    // Activer le client demarre d'abord sa dependance.
    auto r = run(h, 2, "client.echo", {42});
    CHECK(r["result"] == Json{42});
    REQUIRE(wait_for(h, [](const Json&) { return false; }, std::chrono::seconds(0)) == std::nullopt);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (state_of(h.list(), "com.europaide.base")["state"] != "running" && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(state_of(h.list(), "com.europaide.base")["state"] == "running");
    CHECK(state_of(h.list(), "com.europaide.base")["activatedBy"] == "dependance de com.europaide.client");
}

TEST_CASE("registre de commandes, contexte et execution entre Mods", "[mods][host]") {
    Json gated = Json::array({Json{{"id", "test.gated"}, {"title", "Echo"}, {"description", "Disponible quand test.ready"}, {"category", "Test"}, {"enablement", "test.ready"}},
                              Json{{"id", "test.echo"}, {"title", "Echo"}}, Json{{"id", "test.run"}, {"title", "Run"}, {"menu", false}},
                              Json{{"id", "test.context"}, {"title", "Ctx"}}, Json{{"id", "test.register"}, {"title", "Reg"}}});
    const Json test_extra{{"contributes", {{"commands", gated}, {"keybindings", Json::array({Json{{"command", "test.echo"}, {"key", "ctrl+e"}, {"when", "editorFocus"}}})}}}};
    const Json permission{{"id", "commands.execute"}, {"scope", {{"commands", {"test.echo"}}}}, {"reason", "Appeler l'echo du Mod test."}};
    const Json ami_extra{{"contributes", {{"commands", commands({"ami.run"})}}}, {"permissions", Json::array({permission})}};
    const auto dir = make_mods("europa-contract-commands", {{"com.europaide.test", test_extra},
                                                            {"com.europaide.ami", ami_extra},
                                                            {"com.europaide.inconnu", {{"contributes", {{"commands", commands({"inconnu.run"})}}}}}});
    TestHost h(config(dir));
    h.start();
    auto cmds = wait_for(h, [](const Json& e) { return e["type"] == "commands"; });
    REQUIRE(cmds);
    Json gated_meta, echo_meta;
    for (const auto& c : (*cmds)["commands"]) {
        if (c["id"] == "test.gated") gated_meta = c;
        if (c["id"] == "test.echo") echo_meta = c;
    }
    CHECK(gated_meta["enabled"] == false);
    CHECK(gated_meta["description"] == "Disponible quand test.ready");
    CHECK(gated_meta["mod"] == "com.europaide.test");
    CHECK(echo_meta["keybindings"][0]["key"] == "ctrl+e");

    CHECK(run(h, 1, "test.gated", {1})["error"].get<std::string>().find("indisponible") != std::string::npos);
    // Le Mod pose sa cle de contexte : la commande devient disponible.
    CHECK(run(h, 2, "test.context", {"test.ready", true}).contains("result"));
    REQUIRE(wait_for(h, [](const Json& e) {
        if (e["type"] != "commands") return false;
        for (const auto& c : e["commands"]) {
            if (c["id"] == "test.gated") return c["enabled"] == true;
        }
        return false;
    }));
    CHECK(run(h, 3, "test.gated", {1})["result"] == Json{1});
    // Cle hors de son espace de noms : ignoree.
    run(h, 4, "test.context", {"ami.x", true});
    h.post(Json{{"type", "context"}, {"values", {{"test.ready", nullptr}}}});
    REQUIRE(wait_for(h, [](const Json& e) { return e["type"] == "context" && e["values"].contains("test.ready"); }));
    CHECK(run(h, 5, "test.gated", {1}).contains("error"));

    // Execution par un autre Mod : selon sa permission et sa portee.
    CHECK(run(h, 6, "ami.run", {"test.echo", {7}})["result"] == Json{7});
    CHECK(run(h, 7, "ami.run", {"test.context", {"test.x", 1}})["result"]["code"] == -32010);
    CHECK(run(h, 8, "inconnu.run", {"test.echo", {7}})["result"]["code"] == -32010);
    // Un Mod appelle ses propres commandes sans permission.
    CHECK(run(h, 9, "test.run", {"test.echo", {8}})["result"] == Json{8});

    // Commande dynamique, dans l'espace de noms du Mod seulement.
    CHECK(run(h, 10, "test.register", {{{"id", "test.dyn"}, {"title", "Dyn"}}})["result"] == Json::object());
    CHECK(run(h, 11, "test.dyn")["result"] == "dynamique");
    CHECK(run(h, 12, "test.register", {{{"id", "ami.vol"}, {"title", "Vol"}}})["result"].contains("error"));
}

TEST_CASE("evenements entre Mods et du Core", "[mods][host]") {
    const auto dir = make_mods("europa-contract-events", {{"com.europaide.test", {{"contributes", {{"commands", commands({"test.subscribe", "test.publish"})}}}}},
                                                          {"com.europaide.ami", {{"contributes", {{"commands", commands({"ami.subscribe", "ami.publish"})}}}}}});
    TestHost h(config(dir));
    h.start();
    CHECK(run(h, 1, "test.subscribe", {"core.document.*", "ami.ping"})["result"]["events"].size() == 2);
    CHECK(run(h, 2, "ami.subscribe", {"test.*"})["result"]["events"].size() == 1);

    h.post(Json{{"type", "didOpen"}, {"path", "/tmp/a.txt"}, {"language", "plaintext"}, {"text", "x"}});
    auto e = wait_for(h, output_containing("evenement core.document.opened de core"));
    REQUIRE(e);
    CHECK((*e)["mod"] == "com.europaide.test");

    run(h, 3, "ami.publish", {"ami.ping", {{"n", 1}}});
    e = wait_for(h, output_containing("evenement ami.ping de com.europaide.ami"));
    REQUIRE(e);
    CHECK((*e)["mod"] == "com.europaide.test");

    // Un Mod ne publie que dans ses espaces de noms.
    run(h, 4, "ami.publish", {"test.faux", 1});
    REQUIRE(wait_for(h, [](const Json& ev) { return ev["type"] == "log" && ev.value("text", std::string()).find("events/publish refuse") != std::string::npos; }));
    run(h, 5, "test.publish", {"test.vrai", 2});
    e = wait_for(h, output_containing("evenement test.vrai"));
    REQUIRE(e);
    CHECK((*e)["mod"] == "com.europaide.ami");
}

TEST_CASE("parametres des Mods : schema, fichiers, ecriture et notification", "[mods][host]") {
    const Json schema{{"type", "object"},
                      {"properties",
                       {{"delai", {{"type", "integer"}, {"minimum", 0}, {"default", 3}}},
                        {"chemin", {{"type", "string"}, {"scope", "user"}}}}}};
    const auto dir = make_mods("europa-contract-settings",
                               {{"com.europaide.test", {{"contributes", {{"commands", commands({"test.settings", "test.setting"})}, {"settings", schema}}}}}});
    const auto user = dir / "user-settings.json";
    const auto ws = dir / "ws" / ".europaide" / "settings.json";
    std::filesystem::create_directories(ws.parent_path());
    std::ofstream(user) << "// commentaire\n{\"com.europaide.test\": {\"delai\": -4, \"chemin\": \"/opt/x\"}}";
    std::ofstream(ws) << R"({"com.europaide.test": {"chemin": "/tmp/projet"}})";
    HostConfig c = config(dir);
    c.user_settings_file = user;
    c.workspace_settings_file = ws;
    TestHost h(c);
    h.start();
    auto s = run(h, 1, "test.settings")["result"];
    CHECK(s["delai"] == 3);  // -4 invalide : defaut
    CHECK(s["chemin"] == "/opt/x");  // portee « user » : le projet ne compte pas

    CHECK(run(h, 2, "test.setting", {"delai", -1})["result"].contains("error"));
    CHECK(run(h, 3, "test.setting", {"chemin", "/x", "workspace"})["result"].contains("error"));
    CHECK(run(h, 4, "test.setting", {"inconnu", 1})["result"].contains("error"));
    auto ok = run(h, 5, "test.setting", {"delai", 9, "workspace"})["result"];
    CHECK(ok["settings"]["delai"] == 9);
    REQUIRE(wait_for(h, output_containing("parametres {")));
    std::ifstream in(ws);
    const Json written = Json::parse(in);
    CHECK(written["com.europaide.test"]["delai"] == 9);
    CHECK(written["com.europaide.test"]["chemin"] == "/tmp/projet");

    // Fichier modifie a la main puis rechargement par l'interface.
    std::ofstream(user, std::ios::trunc) << R"({"com.europaide.test": {"chemin": "/opt/y"}})";
    h.post(Json{{"type", "reloadSettings"}});
    REQUIRE(wait_for(h, output_containing("/opt/y")));
    CHECK(state_of(h.list(), "com.europaide.test")["settings"]["values"]["chemin"] == "/opt/y");
}

TEST_CASE("permissions verifiees par le Core", "[mods][host]") {
    const Json spawn{{"id", "process.spawn"}, {"scope", {{"executables", {"node"}}}}, {"reason", "Lancer le serveur."}};
    const Json ami_extra{{"contributes", {{"commands", commands({"ami.server", "ami.init"})}}}, {"permissions", Json::array({spawn})}};
    const auto dir = make_mods("europa-contract-perms", {{"com.europaide.test", {{"contributes", {{"commands", commands({"test.server"})}}}}},
                                                         {"com.europaide.ami", ami_extra}});
    TestHost h(config(dir));
    h.start();
    auto denied = run(h, 1, "test.server", {"/usr/bin/true"})["result"];
    CHECK(denied["code"] == -32010);
    // Avec process.spawn : la portee « executables » est appliquee.
    auto outside = run(h, 2, "ami.server", {"/usr/bin/true"})["result"];
    CHECK(outside["code"] == -32010);
    CHECK(outside["error"].get<std::string>().find("ne couvre pas") != std::string::npos);
    CHECK(run(h, 20, "ami.server", {"/opt/outils/node"})["result"] == Json::object());
    const auto perms = state_of(h.list(), "com.europaide.ami")["permissions"];
    REQUIRE(perms.size() == 1);
    CHECK(perms[0]["id"] == "process.spawn");
    const auto init = run(h, 3, "ami.init")["result"];
    CHECK(init["permissions"] == Json{"process.spawn"});
    CHECK(init["host"]["modApi"] == "1.8");
}

TEST_CASE("taches des Mods : definitions, analyseurs, attente, permissions, detection d'outils", "[mods][host][tasks]") {
    const std::string exe = eu::path_to_utf8(EUROPA_TEST_TASK);
    const Json matcher{{"name", "test.cc"}, {"regexp", R"(^(.+):(\d+):(\d+): (error|warning): (.*)$)"}};
    const Json build{{"name", "test.build"}, {"label", "Construire"}, {"group", "build"}, {"command", exe},
                     {"args", {"err:src/x.cpp:2:3: error: boom", "exit:1"}}, {"problemMatcher", "test.cc"}};
    const Json spawn{{"id", "process.spawn"}, {"reason", "Lancer les outils de test."}};
    const Json test_extra{{"permissions", Json::array({spawn})},
                          {"contributes", {{"commands", commands({"test.task", "test.detect"})}, {"problemMatchers", Json::array({matcher})}, {"tasks", Json::array({build})}}}};
    const auto dir = make_mods("europa-contract-tasks", {{"com.europaide.test", test_extra},
                                                         {"com.europaide.ami", {{"contributes", {{"commands", commands({"ami.task"})}}}}}});
    TestHost h(config(dir));
    h.start();
    auto defs = wait_for(h, [](const Json& e) { return e["type"] == "tasks"; });
    REQUIRE(defs);
    REQUIRE((*defs)["definitions"].size() == 1);
    CHECK((*defs)["definitions"][0]["name"] == "test.build");

    // L'interface lance la tache : sortie, diagnostics dans Problemes, fin.
    h.post(Json{{"type", "runTask"}, {"task", "test.build"}, {"requestId", 1}});
    auto r = wait_for(h, result_of(1));
    REQUIRE(r);
    const std::string run_id = (*r)["result"]["runId"];
    auto diag = wait_for(h, [](const Json& e) { return e["type"] == "diagnostics" && e["server"] == "task:test.build" && !e["diagnostics"].empty(); });
    REQUIRE(diag);
    CHECK((*diag)["diagnostics"][0]["message"] == "boom");
    CHECK((*diag)["path"].get<std::string>().find("x.cpp") != std::string::npos);
    auto ended = wait_for(h, [&](const Json& e) { return e["type"] == "task" && e["event"] == "ended" && e["runId"] == run_id; });
    REQUIRE(ended);
    CHECK((*ended)["exitCode"] == 1);

    // Un Mod lance une tache ponctuelle et attend son resultat.
    auto done = run(h, 2, "test.task", {{{"command", exe}, {"args", {"out:salut"}}, {"wait", true}, {"capture", true}}})["result"];
    CHECK(done["ok"] == true);
    CHECK(done["stdout"].get<std::string>().find("salut") != std::string::npos);
    // Le Mod proprietaire est prevenu des etats de ses taches.
    REQUIRE(wait_for(h, output_containing("tache ended")));

    // Sans process.spawn : refuse.
    CHECK(run(h, 3, "ami.task", {{{"command", exe}}})["result"]["code"] == -32010);

    // Detection d'outil : chemin, version, plage.
    auto tool = run(h, 4, "test.detect", {{{"paths", {exe}}, {"versionArgs", {"out:outil version 1.2.3"}}, {"version", ">=1.0"}}})["result"];
    CHECK(tool["found"] == true);
    CHECK(tool["version"] == "1.2.3");
    CHECK(tool["satisfies"] == true);
    CHECK(run(h, 5, "test.detect", {{{"names", {"europa-outil-absent"}}}})["result"]["found"] == false);
}

TEST_CASE("documents et fichiers : types, fs par le Core, surveillance, willSave", "[mods][host][files]") {
    const auto ws = std::filesystem::temp_directory_path() / "europa-contract-files-ws";
    std::filesystem::remove_all(ws);
    std::filesystem::create_directories(ws / "src");
    const auto outside = std::filesystem::temp_directory_path() / "europa-contract-files-dehors.txt";
    std::ofstream(outside) << "secret";
    const Json fs_write{{"id", "fs.write"}, {"reason", "Ecrire dans le projet."}, {"scope", {{"paths", {"${workspace}"}}}}};
    const Json test_extra{
        {"permissions", Json::array({fs_write})},
        {"contributes",
         {{"commands", commands({"test.call"})},
          {"languages", Json::array({{{"id", "txt"}, {"extensions", {".txt"}}}})},
          {"documentTypes", Json::array({{{"id", "test.diagramme"}, {"name", "Diagramme"}, {"extensions", {".diag.txt"}}, {"editor", "test.editeur"}}})},
          {"saveParticipants", Json::array({{{"languages", {"txt"}}}})}}}};
    const auto dir = make_mods("europa-contract-files", {{"com.europaide.test", test_extra},
                                                         {"com.europaide.ami", {{"contributes", {{"commands", commands({"ami.call"})}}}}}});
    HostConfig c = config(dir);
    c.workspace = ws;
    TestHost h(c);
    h.start();
    auto types = wait_for(h, [](const Json& e) { return e["type"] == "documentTypes"; });
    REQUIRE(types);
    CHECK((*types)["saveParticipants"].size() == 1);

    // Type de document : l'extension la plus longue l'emporte sur le langage.
    h.post(Json{{"type", "documentType"}, {"path", eu::path_to_utf8(ws / "a.diag.txt")}, {"requestId", 1}});
    auto t = wait_for(h, result_of(1));
    REQUIRE(t);
    CHECK((*t)["result"]["type"]["id"] == "test.diagramme");
    CHECK((*t)["result"]["candidates"].size() == 2);
    CHECK(run(h, 2, "test.call", {"documents/typeOf", {{"path", eu::path_to_utf8(ws / "b.txt")}}})["result"]["type"]["id"] == "txt");

    // fs/* par le Core, dans la portee de la permission.
    const std::string file = eu::path_to_utf8(ws / "src" / "note.txt");
    CHECK(run(h, 3, "test.call", {"fs/write", {{"path", file}, {"text", "bonjour"}}})["result"] == Json::object());
    auto changed = wait_for(h, [&](const Json& e) { return e["type"] == "filesChanged" && e["changes"][0]["path"] == file; });
    REQUIRE(changed);
    CHECK((*changed)["changes"][0]["type"] == "created");
    CHECK((*changed)["source"] == "com.europaide.test");
    CHECK(run(h, 4, "test.call", {"fs/read", {{"path", file}}})["result"]["text"] == "bonjour");
    CHECK(run(h, 5, "test.call", {"fs/read", {{"path", file}, {"encoding", "base64"}}})["result"]["base64"] == "Ym9uam91cg==");
    CHECK(run(h, 6, "test.call", {"fs/stat", {{"path", file}}})["result"]["size"] == 7);
    CHECK(run(h, 7, "test.call", {"fs/list", {{"path", eu::path_to_utf8(ws / "src")}}})["result"][0]["name"] == "note.txt");
    // Hors portee, chemin relatif, Mod sans permission : refuse.
    CHECK(run(h, 8, "test.call", {"fs/read", {{"path", eu::path_to_utf8(outside)}}})["result"]["code"] == -32010);
    CHECK(run(h, 9, "test.call", {"fs/write", {{"path", "relatif.txt"}, {"text", "x"}}})["result"]["code"] == -32010);
    CHECK(run(h, 10, "ami.call", {"fs/read", {{"path", file}}})["result"]["code"] == -32010);
    CHECK(run(h, 11, "ami.call", {"fs/watch", {{"patterns", {"*.txt"}}}})["result"]["code"] == -32010);
    // Une modification hors portee dans un WorkspaceEdit est refusee.
    const Json bad_edit{{"edit", {{"changes", {{eu::mods::path_to_uri(outside), Json::array()}}}}}};
    CHECK(run(h, 12, "test.call", {"documents/applyEdit", bad_edit})["result"]["code"] == -32010);

    // Document ouvert : le Mod lit le texte de l'editeur, pas celui du disque.
    h.post(Json{{"type", "didOpen"}, {"path", file}, {"language", "txt"}, {"text", "texte non enregistre"}});
    auto doc = run(h, 13, "test.call", {"documents/get", {{"path", file}}})["result"];
    CHECK(doc["open"] == true);
    CHECK(doc["text"] == "texte non enregistre");
    CHECK(run(h, 14, "test.call", {"documents/list", Json::object()})["result"].size() == 1);

    // Avant l'enregistrement, le participant ajoute un en-tete.
    h.post(Json{{"type", "willSave"}, {"path", file}, {"requestId", 15}});
    auto ws_result = wait_for(h, result_of(15));
    REQUIRE(ws_result);
    const auto& edits = (*ws_result)["result"]["edit"]["changes"][eu::mods::path_to_uri(eu::path_from_utf8(file))];
    REQUIRE(edits.size() == 1);
    CHECK(edits[0]["newText"] == "// en-tete\n");
    CHECK((*ws_result)["result"]["participants"][0] == "com.europaide.test");

    // Surveillance : le Mod est prevenu des fichiers crees par d'autres.
    CHECK(run(h, 16, "test.call", {"fs/watch", {{"id", "notes"}, {"patterns", {"src/*.txt"}}}})["result"] == Json::object());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // releve de reference
    std::ofstream(ws / "src" / "autre.txt") << "x";
    REQUIRE(wait_for(h, output_containing("autre.txt")));
    std::filesystem::remove(outside);
}

TEST_CASE("interface declarative : menus, vues .nuiv, view/set", "[mods][host][ui]") {
    const Json menus{{"editor/context", Json::array({{{"command", "test.echo"}, {"when", "editorLangId == txt"}, {"group", "1_test"}},
                                                     {{"command", "test.plus.tard"}},                       // commande dynamique future : son espace de noms
                                                     {{"command", "ailleurs.rien"}},                         // inconnue
                                                     {{"command", "test.echo"}, {"when", "a &&"}}})},  // clause illisible
                     {"commandPalette", Json::array({{{"command", "test.viewset"}, {"title", "Vue : remplir"}}})},
                     {"barre/inconnue", Json::array({{{"command", "test.echo"}}})}};
    const Json views = Json::array({{{"id", "test.panneau"}, {"title", "Panneau"}, {"location", "sidebar"}, {"markup", "ui/panneau.nuiv"}, {"style", "ui/panneau.nuis"}},
                                    {{"id", "test.evasion"}, {"title", "Evasion"}, {"location", "sidebar"}, {"markup", "../autre/x.nuiv"}},
                                    {{"id", "test.absente"}, {"title", "Absente"}, {"location", "sidebar"}, {"markup", "ui/absente.nuiv"}}});
    const auto dir = make_mods("europa-contract-ui", {{"com.europaide.test", {{"contributes", {{"commands", commands({"test.echo", "test.viewset"})}, {"menus", menus}, {"views", views}}}}},
                                                     {"com.europaide.ami", {{"contributes", {{"commands", commands({"ami.viewset"})}}}}}});
    std::filesystem::create_directories(dir / "com.europaide.test" / "ui");
    std::ofstream(dir / "com.europaide.test" / "ui" / "panneau.nuiv") << "<VBox><Label id=\"etat\" text=\"…\"/></VBox>\n";
    std::ofstream(dir / "com.europaide.test" / "ui" / "panneau.nuis") << "#etat { font-weight: bold; }\n";
    TestHost h(config(dir));
    h.start();
    auto m = wait_for(h, [](const Json& e) { return e["type"] == "menus"; });
    REQUIRE(m);
    const Json& ctx_menu = (*m)["menus"]["editor/context"];
    REQUIRE(ctx_menu.size() == 2);
    // Trie par groupe : sans groupe d'abord.
    CHECK(ctx_menu[0]["command"] == "test.plus.tard");
    CHECK(ctx_menu[1]["command"] == "test.echo");
    CHECK(ctx_menu[1]["title"] == "test.echo");
    CHECK(ctx_menu[1]["when"] == "editorLangId == txt");
    CHECK((*m)["menus"]["commandPalette"][0]["title"] == "Vue : remplir");
    CHECK_FALSE((*m)["menus"].contains("barre/inconnue"));
    REQUIRE(wait_for(h, [](const Json& e) { return e["type"] == "log" && e["text"].get<std::string>().find("emplacement de menu inconnu") != std::string::npos; }));
    REQUIRE(wait_for(h, [](const Json& e) { return e["type"] == "log" && e["text"].get<std::string>().find("commande inconnue") != std::string::npos; }));
    REQUIRE(wait_for(h, [](const Json& e) { return e["type"] == "log" && e["text"].get<std::string>().find("illisible") != std::string::npos; }));

    auto v = wait_for(h, [](const Json& e) { return e["type"] == "views"; });
    REQUIRE(v);
    REQUIRE((*v)["views"].size() == 1);  // evasion et fichier absent refuses
    CHECK((*v)["views"][0]["id"] == "test.panneau");
    CHECK(std::filesystem::exists(eu::path_from_utf8((*v)["views"][0]["markupPath"].get<std::string>())));
    CHECK((*v)["views"][0]["stylePath"].get<std::string>().ends_with("panneau.nuis"));

    // view/set : seulement pour une vue du Mod.
    run(h, 1, "test.viewset", {"test.panneau", {{"etat", {{"text", "pret"}}}}});
    auto set = wait_for(h, [](const Json& e) { return e["type"] == "viewSet"; });
    REQUIRE(set);
    CHECK((*set)["view"] == "test.panneau");
    CHECK((*set)["values"]["etat"]["text"] == "pret");
    run(h, 2, "ami.viewset", {"test.panneau", {{"etat", {{"text", "vole"}}}}});
    REQUIRE(wait_for(h, [](const Json& e) { return e["type"] == "log" && e["text"].get<std::string>().find("n'est pas declaree") != std::string::npos; }));
    CHECK_FALSE(wait_for(h, [](const Json& e) { return e["type"] == "viewSet"; }, std::chrono::seconds(1)));
}

TEST_CASE("editeurs specialises : declaration, sessions, enregistrement", "[mods][host][editors]") {
    const Json editors = Json::array({{{"id", "test.lignes"}, {"title", "Lignes"}, {"kind", "graph"}, {"filePatterns", {"*.lignes"}}},
                                      {{"id", "autre.vole"}, {"title", "Vole"}, {"filePatterns", {"*.x"}}},             // hors espace de noms
                                      {{"id", "test.sans"}, {"title", "Sans motif"}},                                   // filePatterns requis
                                      {{"id", "test.bizarre"}, {"kind", "canvas3d"}, {"filePatterns", {"*.y"}}}});  // genre inconnu
    const auto dir = make_mods("europa-contract-editors", {{"com.europaide.test", {{"contributes", {{"commands", commands({"test.echo"})}, {"customEditors", editors}}}}}});
    const auto file = std::filesystem::temp_directory_path() / "europa-contract-editors.lignes";
    std::ofstream(file, std::ios::binary) << "a\nb\n";
    TestHost h(config(dir));
    h.start();
    auto list = wait_for(h, [](const Json& e) { return e["type"] == "customEditors"; });
    REQUIRE(list);
    REQUIRE((*list)["editors"].size() == 1);
    CHECK((*list)["editors"][0]["id"] == "test.lignes");
    CHECK((*list)["editors"][0]["mod"] == "com.europaide.test");
    CHECK((*list)["editors"][0]["priority"] == "default");

    // Ouverture : le Core lit le fichier pour le Mod.
    h.post(Json{{"type", "editorOpen"}, {"editor", "test.lignes"}, {"session", "s1"}, {"path", eu::path_to_utf8(file)}, {"requestId", 1}});
    auto opened = wait_for(h, result_of(1));
    REQUIRE(opened);
    CHECK((*opened)["result"]["document"]["lines"] == Json::array({"a", "b"}));

    // Modification : reponse et document pousse par le Mod.
    h.post(Json{{"type", "editorEdit"}, {"session", "s1"}, {"edit", {{"append", "c"}}}, {"requestId", 2}});
    REQUIRE(wait_for(h, result_of(2)));
    auto upd = wait_for(h, [](const Json& e) { return e["type"] == "editorUpdate" && e["session"] == "s1"; });
    REQUIRE(upd);
    CHECK((*upd)["document"]["lines"].size() == 3);

    // Enregistrement : le Mod donne le texte, l'interface l'ecrit.
    h.post(Json{{"type", "editorSave"}, {"session", "s1"}, {"requestId", 3}});
    auto saved = wait_for(h, result_of(3));
    REQUIRE(saved);
    CHECK((*saved)["result"]["text"] == "a\nb\nc\n");

    // Editeur inconnu, session inconnue, fermeture.
    h.post(Json{{"type", "editorOpen"}, {"editor", "test.absent"}, {"session", "s2"}, {"path", eu::path_to_utf8(file)}, {"requestId", 4}});
    auto unknown = wait_for(h, result_of(4));
    REQUIRE(unknown);
    CHECK((*unknown)["error"].get<std::string>().find("inconnu") != std::string::npos);
    h.post(Json{{"type", "editorClose"}, {"session", "s1"}});
    REQUIRE(wait_for(h, output_containing("editeur ferme s1")));
    h.post(Json{{"type", "editorSave"}, {"session", "s1"}, {"requestId", 5}});
    auto gone = wait_for(h, result_of(5));
    REQUIRE(gone);
    CHECK(gone->contains("error"));
    std::filesystem::remove(file);
}

TEST_CASE("interactions : questions, vues en onglet, modeles et renommage", "[mods][host][window]") {
    const Json contributes{{"commands", commands({"test.call", "test.viewopen", "test.echo"})},
                           {"views", Json::array({{{"id", "test.page"}, {"title", "Page"}, {"location", "editor"}}})},
                           {"fileTemplates", Json::array({{{"filePatterns", {"*.lignes"}}, {"command", "test.echo"}},
                                                          {{"filePatterns", {"*.x"}}, {"command", "autre.vole"}},  // commande d'un autre
                                                          {{"command", "test.echo"}}})},                            // motifs requis
                           {"projectLayout", {{"moduleMarkers", {"build.lignes"}}, {"sourceRoots", {"lignes"}}, {"exclude", {".cache-lignes"}}}},
                           {"renameParticipants", Json::array({{{"filePatterns", {"*.lignes"}}}})},
                           {"inlineCompletionProviders", Json::array({{{"command", "test.echo"}, {"when", "test.pret"}, {"languages", {"lignes"}}},
                                                                      {{"command", "autre.vole"}}})},
                           {"menus", {{"commandPalette", Json::array({{{"command", "test.echo"}}})}}}};
    const auto dir = make_mods("europa-contract-window", {{"com.europaide.test", {{"contributes", contributes}}}});
    TestHost h(config(dir));
    h.start();

    auto templates = wait_for(h, [](const Json& e) { return e["type"] == "fileTemplates"; });
    REQUIRE(templates);
    REQUIRE((*templates)["templates"].size() == 1);
    CHECK((*templates)["templates"][0]["command"] == "test.echo");
    auto layout = wait_for(h, [](const Json& e) { return e["type"] == "projectLayout"; });
    REQUIRE(layout);
    CHECK((*layout)["layout"]["moduleMarkers"] == Json::array({"build.lignes"}));
    CHECK((*layout)["layout"]["exclude"] == Json::array({".cache-lignes"}));
    auto menus = wait_for(h, [](const Json& e) { return e["type"] == "menus"; });
    REQUIRE(menus);
    CHECK((*menus)["menus"]["commandPalette"].size() == 1);
    auto inline_providers = wait_for(h, [](const Json& e) { return e["type"] == "inlineCompletionProviders"; });
    REQUIRE(inline_providers);
    REQUIRE((*inline_providers)["providers"].size() == 1);
    CHECK((*inline_providers)["providers"][0]["when"] == "test.pret");
    CHECK((*inline_providers)["providers"][0]["languages"] == Json::array({"lignes"}));

    // Question : l'interface recoit « prompt », sa reponse revient au Mod.
    h.post(Json{{"type", "command"}, {"command", "test.call"}, {"args", {"window/showInputBox", {{"title", "Nom"}, {"value", "A"}}}}, {"requestId", 1}});
    auto prompt = wait_for(h, [](const Json& e) { return e["type"] == "prompt"; });
    REQUIRE(prompt);
    CHECK((*prompt)["kind"] == "inputBox");
    CHECK((*prompt)["title"] == "Nom");
    CHECK((*prompt)["mod"] == "com.europaide.test");
    h.post(Json{{"type", "promptResult"}, {"promptId", (*prompt)["promptId"]}, {"result", {{"value", "Client"}}}});
    auto answered = wait_for(h, result_of(1));
    REQUIRE(answered);
    CHECK((*answered)["result"]["value"] == "Client");

    // Choix multiple annule : null.
    h.post(Json{{"type", "command"}, {"command", "test.call"}, {"args", {"window/showQuickPick", {{"items", {"a", "b"}}, {"canPickMany", true}}}}, {"requestId", 2}});
    auto pick = wait_for(h, [](const Json& e) { return e["type"] == "prompt" && e["kind"] == "quickPick"; });
    REQUIRE(pick);
    h.post(Json{{"type", "promptResult"}, {"promptId", (*pick)["promptId"]}, {"result", nullptr}});
    auto cancelled = wait_for(h, result_of(2));
    REQUIRE(cancelled);
    CHECK((*cancelled)["result"].is_null());

    // Vue en onglet : seulement une vue du Mod.
    run(h, 3, "test.viewopen", {"test.page"});
    auto opened = wait_for(h, [](const Json& e) { return e["type"] == "viewOpen"; });
    REQUIRE(opened);
    CHECK((*opened)["view"] == "test.page");
    run(h, 4, "test.viewopen", {"autre.page"});
    CHECK_FALSE(wait_for(h, [](const Json& e) { return e["type"] == "viewOpen" && e["view"] == "autre.page"; }, std::chrono::seconds(1)));

    // Renommage : modifications des participants concernes.
    h.post(Json{{"type", "willRenameFiles"}, {"files", {{{"oldPath", "/w/a.lignes"}, {"newPath", "/w/b.lignes"}}}}, {"requestId", 5}});
    auto renamed = wait_for(h, result_of(5));
    REQUIRE(renamed);
    REQUIRE((*renamed)["result"]["edits"].size() == 1);
    CHECK((*renamed)["result"]["participants"] == Json::array({"com.europaide.test"}));
    CHECK((*renamed)["result"]["edits"][0]["changes"].contains("file:///w/a.lignes"));
    h.post(Json{{"type", "willRenameFiles"}, {"files", {{{"oldPath", "/w/a.txt"}, {"newPath", "/w/b.txt"}}}}, {"requestId", 6}});
    auto none = wait_for(h, result_of(6));
    REQUIRE(none);
    CHECK((*none)["result"]["edits"].empty());
}

TEST_CASE("services entre Mods : declaration, appel, permission, version", "[mods][host][services]") {
    const Json caller_perm{{"id", "mod.services"}, {"scope", {{"services", {"test.calcul"}}}}};
    const auto dir = make_mods(
        "europa-contract-services",
        {{"com.europaide.test", {{"services", {{"test.calcul", "1.2.0"}, {"autre.vole", "1.0.0"}}}, {"contributes", {{"commands", commands({"test.call"})}}}}},
         {"com.europaide.ami", {{"permissions", Json::array({caller_perm})}, {"contributes", {{"commands", commands({"ami.call"})}}}}},
         {"com.europaide.intrus", {{"contributes", {{"commands", commands({"intrus.call"})}}}}}});
    TestHost h(config(dir));
    h.start();

    // Liste : seulement les services dans l'espace de noms du Mod.
    auto list = run(h, 1, "ami.call", {"services/list"});
    REQUIRE(list["result"].is_array());
    REQUIRE(list["result"].size() == 1);
    CHECK(list["result"][0]["service"] == "test.calcul");
    CHECK(list["result"][0]["mod"] == "com.europaide.test");

    // Appel : le Core demarre le fournisseur et lui passe l'appelant.
    CHECK(run(h, 2, "ami.call", {"services/call", {{"service", "test.calcul"}, {"method", "add"}, {"params", {{"a", 2}, {"b", 3}}}}})["result"] == 5);
    auto who = run(h, 3, "ami.call", {"services/call", {{"service", "test.calcul"}, {"method", "who"}}});
    CHECK(who["result"]["caller"] == "com.europaide.ami");
    // Version : plage non servie.
    auto old = run(h, 4, "ami.call", {"services/call", {{"service", "test.calcul"}, {"method", "add"}, {"version", "^2.0"}}});
    CHECK(old["result"]["code"] == -32011);
    // Sans la permission mod.services : refuse.
    auto denied = run(h, 5, "intrus.call", {"services/call", {{"service", "test.calcul"}, {"method", "add"}}});
    CHECK(denied["result"]["code"] == -32010);
    // Service hors de l'espace de noms du fournisseur : inconnu.
    auto stolen = run(h, 6, "ami.call", {"services/call", {{"service", "autre.vole"}, {"method", "add"}}});
    CHECK(stolen["result"]["code"] == -32011);
    // Erreur du fournisseur transmise a l'appelant.
    auto bad = run(h, 7, "ami.call", {"services/call", {{"service", "test.calcul"}, {"method", "nope"}}});
    CHECK(bad["result"]["error"].get<std::string>().find("inconnue") != std::string::npos);
}

TEST_CASE("trace du protocole d'un Mod", "[mods][host][trace]") {
    const auto dir = make_mods("europa-contract-trace", {{"com.europaide.test", {{"contributes", {{"commands", commands({"test.echo"})}}}}}});
    TestHost h(config(dir));
    h.start();
    h.post(Json{{"type", "setTrace"}, {"mod", "com.europaide.test"}, {"on", true}});
    run(h, 1, "test.echo", {42});
    auto out = wait_for(h, [](const Json& e) {
        return e["type"] == "trace" && e["direction"] == "out" && e["message"].get<std::string>().find("command/execute") != std::string::npos;
    });
    REQUIRE(out);
    CHECK((*out)["mod"] == "com.europaide.test");
    auto in = wait_for(h, [](const Json& e) { return e["type"] == "trace" && e["direction"] == "in" && e["message"].get<std::string>().find("42") != std::string::npos; });
    REQUIRE(in);
    // Etat detaille : trace active, messages comptes.
    auto state = state_of(h.list(), "com.europaide.test");
    CHECK(state["trace"] == true);
    CHECK(state["messages"]["sent"].get<std::uint64_t>() > 0);
    CHECK(state["messages"]["received"].get<std::uint64_t>() > 0);
    // Coupee : plus de trace.
    h.post(Json{{"type", "setTrace"}, {"mod", "*"}, {"on", false}});
    REQUIRE(wait_for(h, [](const Json& e) { return e["type"] == "mods"; }));
    run(h, 2, "test.echo", {"silence"});
    CHECK_FALSE(wait_for(h, [](const Json& e) { return e["type"] == "trace" && e["message"].get<std::string>().find("silence") != std::string::npos; }, std::chrono::seconds(1)));
}

TEST_CASE("validation stricte des messages des Mods", "[mods][host][security]") {
    const auto dir = make_mods("europa-contract-strict", {{"com.europaide.test", {{"contributes", {{"commands", commands({"test.call"})}}}}}});
    TestHost h(config(dir));
    h.start();
    // params doit etre un objet : -32602, le gestionnaire n'est pas appele.
    auto r = run(h, 1, "test.call", {"services/list", Json::array({1, 2})});
    CHECK(r["result"]["code"] == -32602);
    // Champ du mauvais type : -32602 aussi (et non une erreur interne).
    r = run(h, 2, "test.call", {"tasks/cancel", Json{{"runId", Json::array()}}});
    CHECK(r["result"]["code"] == -32602);
    // Requete valide : acceptee.
    r = run(h, 3, "test.call", {"services/list", Json::object()});
    CHECK_FALSE(r["result"].contains("code"));
}

TEST_CASE("limite memoire des Mods", "[mods][host][security]") {
    const auto dir = make_mods("europa-contract-memory",
                               {{"com.europaide.test", {{"runtime", {{"maxMemoryMb", 64}}}, {"contributes", {{"commands", commands({"test.allocate", "test.echo"})}}}}},
                                {"com.europaide.libre", {{"contributes", {{"commands", commands({"libre.allocate"})}}}}}});
    auto c = config(dir);
    c.watchdog_interval = std::chrono::milliseconds(50);
    TestHost h(c);
    h.start();
    run(h, 1, "test.echo", {1});
    auto state = state_of(h.list(), "com.europaide.test");
    CHECK(state["limits"]["maxMemoryMb"] == 64);
    // Sans limite (ni manifeste ni hote) : rien ne se passe.
    run(h, 2, "libre.allocate", {80});
    // 128 Mo de plus que la limite : arret, echec sans relance.
    h.post(Json{{"type", "command"}, {"command", "test.allocate"}, {"args", {128}}, {"requestId", 3}});
    auto failed = wait_for(h, [](const Json& e) {
        if (e["type"] != "mods") return false;
        auto m = state_of(e["mods"], "com.europaide.test");
        return m.value("state", std::string()) == "failed";
    });
    REQUIRE(failed);
    auto m = state_of((*failed)["mods"], "com.europaide.test");
    CHECK(m["error"].get<std::string>().find("limite mémoire dépassée") != std::string::npos);
    CHECK(state_of(h.list(), "com.europaide.libre")["state"] == "running");
    CHECK(state_of(h.list(), "com.europaide.libre")["memory"]["peakMB"].get<std::uint64_t>() >= 80);
}

TEST_CASE("runtime.maxMemoryMb invalide", "[mods][manifest][security]") {
    const auto dir = make_mods("europa-contract-memory-bad", {{"com.europaide.test", {{"runtime", {{"maxMemoryMb", 8}}}}}});
    auto parsed = eu::mods::load_manifest(dir / "com.europaide.test" / "mod.json");
    REQUIRE_FALSE(parsed);
    CHECK(parsed.error().message().find("maxMemoryMb") != std::string::npos);
}
