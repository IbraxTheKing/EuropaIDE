#include <catch2/catch_test_macros.hpp>
#include <fstream>

#include "ai_model.hpp"
#include "europa/base/path.hpp"

using eu::Json;
using namespace eu::ai;

TEST_CASE("parametres et point d'acces", "[ai]") {
    auto s = parse_settings(Json::object());
    CHECK(s.base_url() == "http://127.0.0.1:8080/v1");
    CHECK_FALSE(s.launches_server());
    s = parse_settings(Json{{"endpoint", "http://127.0.0.1:11434/v1/"}, {"model", "qwen2.5-coder"}, {"maxTokens", 0}});
    CHECK(s.base_url() == "http://127.0.0.1:11434/v1");
    CHECK(s.max_tokens == 1);
    s = parse_settings(Json{{"server", {{"model", "/m/q.gguf"}, {"port", 9000}, {"args", {"-ngl", "99"}}}}});
    CHECK(s.launches_server());
    CHECK(s.base_url() == "http://127.0.0.1:9000/v1");
    CHECK(s.server.args.size() == 2);
}

TEST_CASE("corps de requete et configuration curl", "[ai]") {
    Settings s;
    s.model = "m";
    auto body = chat_request(s, {{"user", "Bonjour \"toi\"\nsuite"}});
    CHECK(body["stream"] == true);
    CHECK(body["messages"][0]["role"] == "system");
    CHECK(body["messages"][1]["content"] == "Bonjour \"toi\"\nsuite");
    CHECK(body["model"] == "m");

    const auto c = curl_config("http://h/v1/chat/completions", "sk-1", std::make_optional<Json>(body));
    CHECK(c.find("url = \"http://h/v1/chat/completions\"") != std::string::npos);
    CHECK(c.find("Authorization: Bearer sk-1") != std::string::npos);
    CHECK(c.find('\\') != std::string::npos);  // guillemets du JSON echappes
    CHECK(curl_quote("a\"b\\c\nd") == "\"a\\\"b\\\\c\\nd\"");
    CHECK(curl_config("http://h/v1/models", "", std::nullopt).find("Authorization") == std::string::npos);
}

TEST_CASE("lecture du flux SSE", "[ai]") {
    SseReader r;
    std::string text = r.feed("data: {\"choices\":[{\"delta\":{\"content\":\"Bon\"}}]}\n\ndata: {\"choi");
    CHECK(text == "Bon");
    text = r.feed("ces\":[{\"delta\":{\"content\":\"jour\"}}]}\r\n: commentaire\n");
    CHECK(text == "jour");
    CHECK_FALSE(r.done());
    r.feed("data: [DONE]\n");
    CHECK(r.done());
    CHECK(r.error().empty());

    SseReader e;
    e.feed("data: {\"error\":{\"message\":\"contexte trop long\"}}\n");
    CHECK(e.error() == "contexte trop long");
    SseReader body;
    body.feed("{\"error\":{\"message\":\"model not found\"}}");
    body.finish();
    CHECK(body.error() == "model not found");
}

TEST_CASE("messages d'erreur et modeles", "[ai]") {
    CHECK(curl_error(7, "http://127.0.0.1:8080/v1", "").find("Aucun serveur") != std::string::npos);
    CHECK(curl_error(22, "x", "quota") == "Erreur du serveur : quota");
    CHECK(model_ids(Json::parse(R"({"data":[{"id":"a"},{"id":"b"}]})")) == std::vector<std::string>{"a", "b"});
    CHECK(model_ids(Json::parse(R"({"models":[{"name":"llama3"}]})")) == std::vector<std::string>{"llama3"});
}

TEST_CASE("piece jointe", "[ai]") {
    auto q = with_attachment("Explique", "a.cpp", "int main() {}");
    CHECK(q == "Explique\n\nFichier joint : a.cpp\n```\nint main() {}\n```");
    auto t = with_attachment("Q", "b.txt", "éééé", 3);  // coupe sans casser « é »
    CHECK(t.find("(tronqué)") != std::string::npos);
    CHECK(t.find("\n```\né\n```") != std::string::npos);

}

TEST_CASE("vue de conversation", "[ai]") {
    ChatState st;
    st.status = "llama.cpp";
    auto v = build_view(st, false);
    CHECK(v["message"] == "llama.cpp");
    CHECK_FALSE(v["input"].contains("value"));
    CHECK(v["conversation"]["messages"].empty());
    CHECK_FALSE(v["conversation"]["empty"].get<std::string>().empty());

    st.messages = {{"user", "Que fait ce code ?\n\nFichier joint : a.cpp\n```\nx\n```"}, {"assistant", "Il **affiche** x."}};
    st.last_opened = "/w/a.cpp";
    st.busy = true;
    st.streaming = "En cours";
    v = build_view(st, true);
    CHECK(v["input"]["value"] == "");
    const auto& m = v["conversation"]["messages"];
    REQUIRE(m.size() == 3);
    CHECK(m[0]["role"] == "user");
    // Fichier joint : nom seulement, pas son contenu.
    CHECK(m[0]["markdown"] == "Que fait ce code ?\n\n📎 a.cpp");
    // Markdown transmis tel quel : l'interface le rend.
    CHECK(m[1]["markdown"] == "Il **affiche** x.");
    CHECK(m[2]["markdown"] == "En cours");
    CHECK(m[2]["pending"] == true);
    CHECK_FALSE(v.contains("sections"));
    CHECK(v.dump().find("\"stop\"") != std::string::npos);
    CHECK(v.dump().find("Joindre a.cpp") != std::string::npos);
}

TEST_CASE("modeles telechargeables et llama.cpp", "[ai]") {
    REQUIRE(catalog().size() >= 2);
    for (const auto& m : catalog()) {
        CHECK(m.url.starts_with("https://huggingface.co/"));
        CHECK(m.url.ends_with(m.file));
        CHECK(m.bytes > 100'000'000);
    }
    CHECK(find_model("qwen2.5-coder-0.5b") == &catalog()[0]);
    CHECK(find_model(catalog()[1].file) == &catalog()[1]);
    CHECK(find_model("autre") == nullptr);

    auto w = llama_archive("windows-x64", "b1");
    REQUIRE(w);
    CHECK(w->url == "https://github.com/ggml-org/llama.cpp/releases/download/b1/llama-b1-bin-win-cpu-x64.zip");
    CHECK(llama_archive("linux-x64")->file.ends_with("-bin-ubuntu-x64.tar.gz"));
    CHECK(llama_archive("macos-arm64")->file.ends_with("-bin-macos-arm64.tar.gz"));
    CHECK_FALSE(llama_archive("freebsd-x64"));
    CHECK(human_size(676'000'000) == "676 Mo");
    CHECK(human_size(1'120'000'000) == "1,1 Go");
}

TEST_CASE("choix du modele : parametres puis modele telecharge", "[ai]") {
    const std::filesystem::path srv = "/c/llama/llama-server", gguf = "/c/models/qwen2.5-coder-0.5b-instruct-q8_0.gguf";
    auto b = resolve_backend(parse_settings(Json::object()), std::nullopt, std::nullopt);
    CHECK(b.kind == BackendKind::None);
    b = resolve_backend(parse_settings(Json::object()), srv, gguf);
    CHECK(b.kind == BackendKind::LocalServer);
    CHECK(b.server == eu::path_to_utf8(srv));
    CHECK(b.label == "Qwen2.5-Coder 0.5B");
    // Sans llama.cpp telecharge : celui du PATH.
    CHECK(resolve_backend(parse_settings(Json::object()), std::nullopt, gguf).server == "llama-server");
    // Point d'acces choisi par l'utilisateur : prioritaire sur le modele telecharge.
    b = resolve_backend(parse_settings(Json{{"endpoint", "http://127.0.0.1:11434/v1"}, {"model", "qwen"}}), srv, gguf);
    CHECK(b.kind == BackendKind::Endpoint);
    b = resolve_backend(parse_settings(Json{{"server", {{"model", "/m/x.gguf"}, {"path", "/opt/llama-server"}}}}), srv, gguf);
    CHECK(b.kind == BackendKind::LocalServer);
    CHECK(b.server == "/opt/llama-server");
    CHECK(b.model == "/m/x.gguf");
    CHECK(parse_settings(Json::object()).server.port == 8012);
    CHECK(parse_settings(Json::object()).inline_completion);
    CHECK_FALSE(parse_settings(Json{{"inlineCompletion", false}}).inline_completion);
}

TEST_CASE("completion en ligne", "[ai]") {
    auto body = infill_request("def f(", ")\n", 64);
    CHECK(body["input_prefix"] == "def f(");
    CHECK(body["input_suffix"] == ")\n");
    CHECK(body["n_predict"] == 64);
    CHECK(body["cache_prompt"] == true);
    Settings s;
    s.model = "m";
    CHECK(fim_completion_request(s, "a", "b", 8)["suffix"] == "b");
    CHECK(completion_text(Json{{"content", "x + y"}}) == "x + y");
    CHECK(completion_text(Json{{"choices", {{{"text", "z"}}}}}) == "z");

    CHECK(clean_inline("a + b   \n\n\n", "", 6) == "a + b");
    CHECK(clean_inline("  \n ", "", 6).empty());
    CHECK(clean_inline("1\n2\n3\n4", "", 2) == "1\n2");
    // Fin de ligne deja presente : pas recopiee ; plusieurs lignes au milieu
    // d'une ligne : seule la premiere.
    CHECK(clean_inline("a, b)", ")", 6) == "a, b");
    CHECK(clean_inline("a, b)\nreturn", ")", 6) == "a, b");
    CHECK(clean_inline("\n    return x;\n}", "", 6) == "\n    return x;\n}");
}

TEST_CASE("documentation generee", "[ai]") {
    auto m = doc_messages("function", "java", "add", "int add(int a, int b) { return a + b; }", "français");
    REQUIRE(m.size() == 1);
    CHECK(m[0].content.find("@param") != std::string::npos);
    CHECK(m[0].content.find("français") != std::string::npos);
    CHECK(m[0].content.find("int add(") != std::string::npos);
    CHECK(doc_messages("file", "python", "a.py", "x = 1", "English")[0].content.find("Résume") != std::string::npos);

    CHECK(clean_doc("/**\n * Additionne a et b.\n * @param a premier\n */") == "Additionne a et b.\n@param a premier");
    CHECK(clean_doc("```java\n/** Somme. */\nint add(int a, int b) {\n```") == "Somme.");
    CHECK(clean_doc("\"\"\"Lit le fichier.\"\"\"") == "Lit le fichier.");
    CHECK(clean_doc("Un.\n\n\n\nDeux.") == "Un.\n\nDeux.");
    CHECK(clean_doc("a\nb\nc", 2) == "a\nb");
}

TEST_CASE("vue : installation d'un modele", "[ai]") {
    ChatState st;
    st.setup.needed = true;
    auto v = build_view(st, false);
    CHECK_FALSE(v.contains("input"));
    CHECK(v["message"].get<std::string>().find("Télécharger") != std::string::npos);
    const auto& items = v["sections"][0]["items"];
    REQUIRE(items.size() == catalog().size());
    CHECK(items[0]["id"] == "model:qwen2.5-coder-0.5b");
    CHECK(items[0]["actions"][0]["id"] == "download");
    CHECK(items[0]["open"] == false);  // pas de telechargement sur un simple clic

    st.setup.downloading = "qwen2.5-coder-0.5b";
    st.setup.progress = "Téléchargement : 10 %";
    v = build_view(st, false);
    CHECK(v["message"] == "Téléchargement : 10 %");
    CHECK(v["sections"][0]["items"][0]["actions"][0]["id"] == "cancelDownload");
    CHECK(v["sections"][0]["items"][1]["actions"].empty());

    ChatState ready;
    ready.setup.installed = "qwen2.5-coder-0.5b";
    ready.snippet = Snippet{"add (a.py)", "python", "def add(): pass"};
    v = build_view(ready, false);
    CHECK(v.contains("input"));
    CHECK(v["input"]["placeholder"] == "Question sur add (a.py)…");
    CHECK(v.dump().find("Retirer add (a.py)") != std::string::npos);
    CHECK(v.dump().find("\"models\"") != std::string::npos);
}

TEST_CASE("le point d'acces n'a pas de valeur par defaut dans le schema", "[ai]") {
    // Une valeur par defaut serait appliquee par le Core et masquerait le
    // modele telecharge (toutes les requetes partiraient vers ce point d'acces).
    std::ifstream in(std::string(EUROPA_INTELLIGENCE_DIR) + "/resources/configuration/settings.schema.json");
    REQUIRE(in);
    const Json schema = Json::parse(in);
    CHECK_FALSE(schema["properties"]["endpoint"].contains("default"));
    CHECK_FALSE(parse_settings(Json{{"inlineCompletion", true}}).endpoint_set);
}
