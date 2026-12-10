#include <catch2/catch_test_macros.hpp>

#include "ai_model.hpp"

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

TEST_CASE("piece jointe et mise en lignes", "[ai]") {
    auto q = with_attachment("Explique", "a.cpp", "int main() {}");
    CHECK(q == "Explique\n\nFichier joint : a.cpp\n```\nint main() {}\n```");
    auto t = with_attachment("Q", "b.txt", "éééé", 3);  // coupe sans casser « é »
    CHECK(t.find("(tronqué)") != std::string::npos);
    CHECK(t.find("\n```\né\n```") != std::string::npos);

    auto lines = wrap("un deux trois quatre\n\n```\ncode\n```\n\n", 10);
    CHECK(lines == std::vector<std::string>{"un deux", "trois", "quatre", "", "```", "code", "```"});
    CHECK(wrap("ééééééééééé", 5).size() == 3);
}

TEST_CASE("vue de conversation", "[ai]") {
    ChatState st;
    st.status = "llama.cpp";
    auto v = build_view(st, false);
    CHECK(v["message"] == "llama.cpp");
    CHECK_FALSE(v["input"].contains("value"));
    CHECK(v["sections"][0]["items"].empty());

    st.messages = {{"user", "Que fait ce code ?\n\nFichier joint : a.cpp\n```\nx\n```"}, {"assistant", "Il affiche x."}};
    st.last_opened = "/w/a.cpp";
    st.busy = true;
    st.streaming = "En cours";
    v = build_view(st, true);
    CHECK(v["input"]["value"] == "");
    const auto& items = v["sections"][0]["items"];
    CHECK(items[0]["label"] == "Vous");
    CHECK(items[1]["label"] == "Que fait ce code ?");
    CHECK(items[2]["label"] == "📎 a.cpp");
    CHECK(items.back()["label"] == "En cours");
    CHECK(v.dump().find("\"stop\"") != std::string::npos);
    CHECK(v.dump().find("Joindre a.cpp") != std::string::npos);
}
