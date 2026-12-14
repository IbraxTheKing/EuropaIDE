#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "europa/base/path.hpp"
#include "europa/mods/tasks.hpp"

using eu::Json;
using namespace eu::mods;

namespace {

// Recueille les evenements du gestionnaire.
struct Recorder {
    std::mutex m;
    std::condition_variable cv;
    std::vector<Json> events;

    TaskManager::Listener listener() {
        return [this](const Json& e) {
            std::lock_guard lock(m);
            events.push_back(e);
            cv.notify_all();
        };
    }

    // Attend un evenement `event` de l'execution `run` (ou de n'importe laquelle).
    Json wait(const std::string& event, const std::string& run = {}, std::chrono::seconds timeout = std::chrono::seconds(10)) {
        std::unique_lock lock(m);
        Json found;
        cv.wait_for(lock, timeout, [&] {
            for (const auto& e : events) {
                if (e["event"] == event && (run.empty() || e["runId"] == run)) {
                    found = e;
                    return true;
                }
            }
            return false;
        });
        return found;
    }

    std::string output(const std::string& run) {
        std::lock_guard lock(m);
        std::string s;
        for (const auto& e : events) {
            if (e["event"] == "output" && e["runId"] == run) s += e["text"].get<std::string>();
        }
        return s;
    }

    // Ordre des evenements « started » (noms de taches).
    std::vector<std::string> started() {
        std::lock_guard lock(m);
        std::vector<std::string> s;
        for (const auto& e : events) {
            if (e["event"] == "started") s.push_back(e["task"].get<std::string>());
        }
        return s;
    }
};

TaskDefinition task(std::string name, std::vector<std::string> args) {
    TaskDefinition t;
    t.name = std::move(name);
    t.program = eu::path_from_utf8(EUROPA_TEST_TASK);
    t.args = std::move(args);
    t.cwd = std::filesystem::temp_directory_path();
    t.owner = "ui";
    return t;
}

}  // namespace

TEST_CASE("une tache diffuse sa sortie et son code de retour", "[mods][tasks]") {
    Recorder rec;
    TaskManager tm(rec.listener());
    auto t = task("", {"out:bonjour", "err:attention", "exit:3"});
    t.capture = true;
    auto id = tm.run(t);
    REQUIRE(id);
    const Json ended = rec.wait("ended", *id);
    REQUIRE(ended.is_object());
    CHECK(ended["exitCode"] == 3);
    CHECK(ended["ok"] == false);
    CHECK(ended["stdout"].get<std::string>().find("bonjour") != std::string::npos);
    CHECK(ended["stderr"].get<std::string>().find("attention") != std::string::npos);
    CHECK(rec.output(*id).find("bonjour") != std::string::npos);
}

TEST_CASE("entree standard et programme introuvable", "[mods][tasks]") {
    Recorder rec;
    TaskManager tm(rec.listener());
    auto t = task("", {"stdin"});
    t.input = "abc\n";
    auto id = tm.run(t);
    REQUIRE(id);
    CHECK(rec.wait("ended", *id)["ok"] == true);
    CHECK(rec.output(*id).find("lu abc") != std::string::npos);

    TaskDefinition missing;
    missing.program = "europa-programme-qui-n-existe-pas";
    auto id2 = tm.run(missing);
    REQUIRE(id2);
    const Json e = rec.wait("ended", *id2);
    CHECK(e["ok"] == false);
    CHECK(e["error"].get<std::string>().find("lancement impossible") != std::string::npos);
}

TEST_CASE("annulation d'une tache longue", "[mods][tasks]") {
    Recorder rec;
    TaskManager tm(rec.listener());
    auto id = tm.run(task("", {"out:debut", "sleep:30000"}));
    REQUIRE(id);
    REQUIRE(rec.wait("started", *id).is_object());
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(tm.cancel(*id));
    const Json e = rec.wait("ended", *id);
    CHECK(e["cancelled"] == true);
    CHECK(e["ok"] == false);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
}

TEST_CASE("dependances en sequence, en parallele, echec et cycle", "[mods][tasks]") {
    Recorder rec;
    TaskManager tm(rec.listener());
    tm.define(task("a", {"sleep:200", "out:a"}));
    tm.define(task("b", {"out:b"}));
    auto all = task("all", {"out:all"});
    all.depends_on = {"a", "b"};
    tm.define(all);
    auto id = tm.run("all");
    REQUIRE(id);
    CHECK(rec.wait("ended", *id)["ok"] == true);
    CHECK(rec.started() == std::vector<std::string>{"a", "b", "all"});  // sequence : b attend a

    // Une dependance en echec : la tache n'est pas lancee.
    tm.define(task("ko", {"exit:1"}));
    auto after = task("apres", {"out:jamais"});
    after.depends_on = {"ko"};
    tm.define(after);
    auto id2 = tm.run("apres");
    REQUIRE(id2);
    const Json e = rec.wait("ended", *id2);
    CHECK(e["ok"] == false);
    CHECK(e["error"].get<std::string>().find("dependance en echec") != std::string::npos);

    auto loop1 = task("x", {});
    loop1.depends_on = {"y"};
    auto loop2 = task("y", {});
    loop2.depends_on = {"x"};
    tm.define(loop1);
    tm.define(loop2);
    auto bad = tm.run("x");
    REQUIRE_FALSE(bad);
    CHECK(bad.error().message().find("circulaire") != std::string::npos);
    CHECK_FALSE(tm.run("inconnue"));
}

TEST_CASE("analyseur de sortie : diagnostics et progression", "[mods][tasks]") {
    Recorder rec;
    TaskManager tm(rec.listener());
    auto m = ProblemMatcher::from_json(Json{{"name", "test.cc"},
                                            {"regexp", R"(^(.+):(\d+):(\d+): (error|warning): (.*)$)"},
                                            {"progress", R"(^\[\s*(\d+)%\])"}});
    REQUIRE(m);
    tm.define_matcher(*m);
    auto t = task("build", {"out:[ 50%] compilation", "err:src/a.cpp:12:5: error: ';' attendu", "out:b.cpp:3:1: warning: inutilise", "exit:1"});
    t.matcher_names = {"test.cc"};
    auto id = tm.run(t);
    REQUIRE(id);
    const Json d = rec.wait("diagnostics", *id);
    REQUIRE(d.is_object());
    const auto root = std::filesystem::temp_directory_path();
    const auto a = eu::path_to_utf8((root / "src" / "a.cpp").lexically_normal());
    REQUIRE(d["files"].contains(a));
    const Json diag = d["files"][a][0];
    CHECK(diag["range"]["start"]["line"] == 11);
    CHECK(diag["range"]["start"]["character"] == 4);
    CHECK(diag["severity"] == 1);
    CHECK(diag["message"] == "';' attendu");
    CHECK(diag["source"] == "test.cc");
    CHECK(d["files"].size() == 2);
    CHECK(rec.wait("progress", *id)["percent"] == 50.0);
    CHECK_FALSE(ProblemMatcher::from_json(Json{{"name", "x"}, {"regexp", "("}}));

    auto unknown = task("", {});
    unknown.matcher_names = {"absent"};
    CHECK_FALSE(tm.run(unknown));
}

TEST_CASE("limite de taches en parallele, taches de fond hors limite", "[mods][tasks]") {
    Recorder rec;
    TaskManager tm(rec.listener(), 1);
    auto bg = task("bg", {"sleep:30000"});
    bg.background = true;
    auto bg_id = tm.run(bg);
    auto first = tm.run(task("un", {"sleep:300"}));
    auto second = tm.run(task("deux", {"out:deux"}));
    REQUIRE((bg_id && first && second));
    REQUIRE(rec.wait("ended", *second)["ok"] == true);
    // « deux » n'a demarre qu'apres la fin de « un » (limite 1) ; bg tournait deja.
    CHECK(rec.started() == std::vector<std::string>{"bg", "un", "deux"});
    CHECK(tm.list().size() == 1);
    tm.cancel_owner("ui");
    CHECK(rec.wait("ended", *bg_id)["cancelled"] == true);
}
