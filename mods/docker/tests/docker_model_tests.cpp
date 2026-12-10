#include <catch2/catch_test_macros.hpp>

#include <fstream>

#include "docker_model.hpp"

using namespace eu::dockermod;

TEST_CASE("listes docker et podman", "[docker]") {
    const auto c = parse_containers("abc\tweb\tnginx\trunning\tUp 2 minutes\r\ndef\tdb\tpostgres\tExited\tExited (0)\n\nmauvaise ligne\n");
    REQUIRE(c.size() == 2);
    CHECK(c[0].running());
    CHECK(c[1].state == "exited");
    CHECK_FALSE(c[1].running());
    const auto i = parse_images("nginx\tlatest\tsha256:a\t10MB\n<none>\t<none>\tsha256:b\t1MB\n");
    REQUIRE(i.size() == 2);
    CHECK(i[0].reference() == "nginx:latest");
    CHECK(i[1].reference() == "sha256:b");
    const auto v = parse_volumes("donnees\tlocal\n");
    REQUIRE(v.size() == 1);
    CHECK(v[0].driver == "local");
}

TEST_CASE("fichiers Compose et Dockerfile", "[docker]") {
    CHECK(is_compose_file("compose.yaml"));
    CHECK(is_compose_file("docker-compose.override.yml"));
    CHECK_FALSE(is_compose_file("config.yml"));
    CHECK(is_dockerfile("Dockerfile"));
    CHECK(is_dockerfile("Dockerfile.dev"));
    CHECK(is_dockerfile("api.dockerfile"));
    CHECK_FALSE(is_dockerfile("Dockerfiles.md"));
    CHECK(image_name_for("services/Mon API/Dockerfile", "ws") == "mon-api");
    CHECK(image_name_for("Dockerfile", "EuropaIDE") == "europaide");

    const auto root = std::filesystem::temp_directory_path() / "europa-docker-scan";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "api");
    std::filesystem::create_directories(root / "node_modules" / "x");
    std::ofstream(root / "compose.yaml") << "";
    std::ofstream(root / "api" / "Dockerfile") << "";
    std::ofstream(root / "node_modules" / "x" / "Dockerfile") << "";
    std::vector<std::string> compose, dockerfiles;
    scan_workspace(root, compose, dockerfiles);
    CHECK(compose == std::vector<std::string>{"compose.yaml"});
    CHECK(dockerfiles == std::vector<std::string>{"api/Dockerfile"});
}

TEST_CASE("vue et barre d'etat", "[docker]") {
    Snapshot s;
    s.engine = "Docker";
    s.version = "27.1";
    s.containers = parse_containers("abc\tweb\tnginx\trunning\tUp\ndef\tdb\tpostgres\texited\tExited\n");
    s.compose_files = {"compose.yaml"};
    UiState ui;
    auto v = build_view(s, ui);
    CHECK(v["message"] == "Docker 27.1 · 1 conteneur(s) actif(s)");
    CHECK(v["sections"][0]["items"][0]["id"] == "f:compose.yaml");
    CHECK(v["sections"][1]["items"][0]["actions"][0]["id"] == "stop");
    CHECK(v["sections"][1]["items"][1]["actions"][0]["id"] == "start");
    ui.armed = "c:def";
    v = build_view(s, ui);
    CHECK(v["sections"][1]["items"][1]["actions"][2]["destructive"] == true);
    CHECK(build_status_item(s)["text"] == "1");
    CHECK(build_unavailable_view(false, "", "")["actions"][0]["id"] == "refresh");
    CHECK(parse_item("c:abc")->kind == 'c');
}
