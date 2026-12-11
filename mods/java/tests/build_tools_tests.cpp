#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

#include "build_tools.hpp"

namespace fs = std::filesystem;
using namespace eu::javamod;

namespace {

void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

const char* kParentPom = R"(<project>
    <modelVersion>4.0.0</modelVersion>
    <parent><groupId>org.springframework.boot</groupId><artifactId>spring-boot-starter-parent</artifactId><version>3.5.0</version></parent>
    <groupId>com.acme</groupId>
    <artifactId>boutique</artifactId>
    <version>2.0</version>
    <!-- <modules><module>ancien</module></modules> -->
    <modules>
        <module>api</module>
    </modules>
    <dependencies><dependency><artifactId>junit</artifactId></dependency></dependencies>
</project>
)";

}  // namespace

TEST_CASE("lecture d'un pom Maven") {
    CHECK(maven_artifact_id(kParentPom) == "boutique");
    CHECK(maven_group_id(kParentPom) == "com.acme");
    CHECK(maven_version(kParentPom) == "2.0");
    CHECK(maven_modules(kParentPom) == std::vector<std::string>{"api"});
    CHECK(maven_group_id("<project><parent><groupId>g</groupId></parent><artifactId>a</artifactId></project>") == "g");
}

TEST_CASE("ajout d'un module Maven") {
    const auto pom = maven_add_module(kParentPom, "facturation");
    CHECK(maven_modules(pom) == std::vector<std::string>{"api", "facturation"});
    CHECK(maven_add_module(pom, "api") == pom);
    // Projet simple : <modules> et <packaging>pom</packaging> ajoutes.
    const auto simple = maven_add_module("<project>\n    <groupId>g</groupId>\n    <artifactId>a</artifactId>\n    <version>1</version>\n</project>\n", "core");
    CHECK(maven_modules(simple) == std::vector<std::string>{"core"});
    CHECK(simple.find("<packaging>pom</packaging>") != std::string::npos);
    const auto jar = maven_add_module("<project><artifactId>a</artifactId><packaging>jar</packaging></project>", "x");
    CHECK(jar.find("<packaging>pom</packaging>") != std::string::npos);
    CHECK(jar.find("jar") == std::string::npos);
}

TEST_CASE("settings.gradle : modules et ajout") {
    const std::string groovy = "rootProject.name = 'boutique'\ninclude 'api', 'web'\ninclude(':services:paiement')\n// include 'ancien'\n";
    CHECK(gradle_root_name(groovy) == "boutique");
    CHECK(gradle_includes(groovy) == std::vector<std::string>{":api", ":web", ":services:paiement"});
    const std::string kts = "rootProject.name = \"b\"\ninclude(\"app\")";
    const auto added = gradle_add_include(kts, "core", true);
    CHECK(gradle_includes(added) == std::vector<std::string>{":app", ":core"});
    CHECK(added.find("include(\"core\")") != std::string::npos);
    CHECK(gradle_add_include(added, "core", true) == added);
}

TEST_CASE("projets d'un espace de travail et commandes des taches") {
    const fs::path d = fs::temp_directory_path() / "europa-build-tools-test";
    fs::remove_all(d);
    write(d / "pom.xml", kParentPom);
    write(d / "api" / "pom.xml", "<project><artifactId>api</artifactId></project>");
    write(d / "api" / "src" / "main" / "kotlin" / "A.kt", "");
    auto projects = scan_projects(d);
    REQUIRE(projects.size() == 2);
    CHECK(projects[0].name == "boutique");
    CHECK(projects[1].name == "api");
    CHECK(projects[1].depth == 1);
    CHECK(projects[1].kotlin);
    auto cmd = task_command(projects[1], "test", false);
    CHECK(cmd.cwd == d);
    CHECK(cmd.program == "mvn");
    CHECK(cmd.args == std::vector<std::string>{"-B", "-pl", "api", "-am", "test"});
    write(d / "mvnw", "");
    CHECK(task_command(projects[0], "package", false).program == d / "mvnw");
    fs::remove_all(d);

    write(d / "settings.gradle.kts", "rootProject.name = \"jeu\"\ninclude(\"moteur\")\n");
    write(d / "build.gradle.kts", "plugins { kotlin(\"jvm\") }\n");
    write(d / "moteur" / "build.gradle.kts", "");
    projects = scan_projects(d);
    REQUIRE(projects.size() == 2);
    CHECK(projects[0].name == "jeu");
    CHECK(projects[0].kotlin);
    CHECK(projects[1].gradle_path == ":moteur");
    CHECK(task_command(projects[1], "build", false).args == std::vector<std::string>{"--console=plain", ":moteur:build"});
    CHECK(task_command(projects[0], "run", true).program == "gradle.bat");
    fs::remove_all(d);
}

TEST_CASE("fichiers d'un nouveau module et d'un nouveau projet") {
    NewModule m;
    m.name = "facturation";
    m.group = "com.acme";
    const auto files = maven_module_files(m, kParentPom);
    REQUIRE(files.size() == 4);
    CHECK(files[0].path == fs::path("facturation") / "pom.xml");
    CHECK(files[0].content.find("<artifactId>boutique</artifactId>") != std::string::npos);
    CHECK(files[0].content.find("<artifactId>facturation</artifactId>") != std::string::npos);
    CHECK(files[1].path.generic_string() == "facturation/src/main/java/com/acme/facturation/Main.java");
    CHECK(files[1].content.starts_with("package com.acme.facturation;"));

    m.kotlin = true;
    const auto g = gradle_module_files(m, true);
    CHECK(g[0].content.find("kotlin(\"jvm\")") != std::string::npos);
    CHECK(g[1].path.generic_string() == "facturation/src/main/kotlin/com/acme/facturation/Main.kt");
    CHECK(g[0].content.find("com.acme.facturation.MainKt") != std::string::npos);

    m.kotlin = false;
    m.name = "demo-app";
    const auto p = new_project_files(BuildTool::Gradle, m);
    CHECK(p[0].path == "settings.gradle.kts");
    CHECK(p[2].path.generic_string() == "src/main/java/com/acme/demoapp/Main.java");
    CHECK(valid_module_name("demo-app"));
    CHECK_FALSE(valid_module_name("../x"));
    CHECK_FALSE(valid_module_name("a b"));
}
