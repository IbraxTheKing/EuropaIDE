#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>

#include "java_setup.hpp"

namespace fs = std::filesystem;
using namespace eu::javamod;

TEST_CASE("version de Java lue dans java -version") {
    CHECK(java_major("openjdk version \"21.0.13.1\" 2026-11-17\nOpenJDK Runtime Environment") == 21);
    CHECK(java_major("java version \"1.8.0_392\"") == 8);
    CHECK(java_major("openjdk version \"25\" 2025-09-16") == 25);
    CHECK(java_major("Picked up JAVA_TOOL_OPTIONS: x\nopenjdk version \"17.0.2\"") == 17);
    CHECK(java_major("rien") == 0);
}

TEST_CASE("version de JDT LS selon le Java disponible") {
    CHECK(jdtls_for(25)->version == "1.64.0");
    CHECK(jdtls_for(26)->version == "1.64.0");
    CHECK(jdtls_for(21)->version == "1.54.0");
    CHECK_FALSE(jdtls_for(17).has_value());
    CHECK(jdtls_url(*jdtls_for(21)) ==
          "https://download.eclipse.org/jdtls/milestones/1.54.0/jdt-language-server-1.54.0-202511261751.tar.gz");
}

TEST_CASE("adresses de telechargement par plateforme") {
    CHECK(kotlin_server_url("linux-x64", "263.4702.0").ends_with("/263.4702.0/kotlin-server-263.4702.0.tar.gz"));
    CHECK(kotlin_server_url("macos-arm64", "263.4702.0").ends_with("kotlin-server-263.4702.0-aarch64.sit"));
    CHECK(kotlin_server_url("windows-x64", "271.3588.0") ==
          "https://download.jetbrains.com/language-server/kotlin-server/271.3588.0/kotlin-server-271.3588.0.win.zip");
    CHECK(kotlin_version_from_release(R"({"url":"x","tag_name": "kotlin-lsp/v271.3588.0","name":"v271.3588.0"})") == "271.3588.0");
    CHECK(kotlin_version_from_release("{}").empty());
    CHECK(temurin_url("windows-arm64", 25) == "https://api.adoptium.net/v3/binary/latest/25/ga/windows/aarch64/jdk/hotspot/normal/eclipse");
    CHECK(temurin_url("macos-x64", 25).find("/mac/x64/") != std::string::npos);
    CHECK(java_debug_url().ends_with("com.microsoft.java.debug.plugin-0.53.1.jar"));
    CHECK(jdtls_config_dir("linux-arm64") == "config_linux_arm");
    CHECK(jdtls_config_dir("macos-x64") == "config_mac");
    CHECK(jdtls_config_dir("windows-arm64") == "config_win");
}

TEST_CASE("JDK et lanceurs trouves dans les dossiers extraits") {
    const fs::path d = fs::temp_directory_path() / "europa-java-setup-test";
    fs::remove_all(d);
    fs::create_directories(d / "jdk-25+36" / "Contents" / "Home" / "bin");
    std::ofstream(d / "jdk-25+36" / "Contents" / "Home" / "bin" / "java") << "";
    CHECK(find_jdk_home(d, false) == d / "jdk-25+36" / "Contents" / "Home");
    fs::create_directories(d / "kls" / "kotlin-server" / "bin");
    std::ofstream(d / "kls" / "kotlin-server" / "bin" / "intellij-server") << "";
    CHECK(find_kotlin_launcher(d / "kls", false) == d / "kls" / "kotlin-server" / "bin" / "intellij-server");
    fs::create_directories(d / "jdtls" / "plugins");
    std::ofstream(d / "jdtls" / "plugins" / "org.eclipse.equinox.launcher_1.8.0.v2026.jar") << "";
    const auto args = jdtls_args(d / "jdtls", d / "jdtls" / "config_linux", d / "data");
    REQUIRE(args.size() > 6);
    CHECK(args[args.size() - 6] == "-jar");
    CHECK(args[args.size() - 5].ends_with("org.eclipse.equinox.launcher_1.8.0.v2026.jar"));
    CHECK(args.back().ends_with("data"));
    fs::remove_all(d);
}

TEST_CASE("parametres de JDT LS fusionnes avec ceux de l'utilisateur") {
    const auto s = jdtls_settings(eu::Json{{"java", {{"format", {{"enabled", false}}}}}});
    CHECK(s["java"]["format"]["enabled"] == false);
    CHECK(s["java"]["import"]["maven"]["enabled"] == true);
    const auto init = jdtls_initialization_options("/tmp/mon projet", {"/x/debug.jar"}, s);
    CHECK(init["bundles"][0] == "/x/debug.jar");
    CHECK(init["workspaceFolders"][0] == "file:///tmp/mon%20projet");
    CHECK(workspace_hash("/tmp/a") != workspace_hash("/tmp/b"));
    CHECK(workspace_hash("/tmp/a") == workspace_hash("/tmp/a"));
}

TEST_CASE("JDK installes reconnus par leur fichier release") {
    auto r = parse_jdk_release("IMPLEMENTOR=\"Eclipse Adoptium\"\r\nJAVA_VERSION=\"21.0.5\"\r\n");
    REQUIRE(r);
    CHECK(r->major == 21);
    CHECK(r->version == "21.0.5");
    CHECK(r->vendor == "Eclipse Adoptium");
    CHECK(parse_jdk_release("JAVA_VERSION=\"1.8.0_402\"")->major == 8);
    CHECK_FALSE(parse_jdk_release("OS_NAME=\"Linux\""));

    const fs::path d = fs::temp_directory_path() / "europa-jdk-scan-test";
    fs::remove_all(d);
    fs::create_directories(d / "temurin-17.jdk" / "Contents" / "Home" / "bin");
    std::ofstream(d / "temurin-17.jdk" / "Contents" / "Home" / "bin" / "java") << "";
    std::ofstream(d / "temurin-17.jdk" / "Contents" / "Home" / "release") << "JAVA_VERSION=\"17.0.12\"\n";
    const auto jdk = read_jdk(d / "temurin-17.jdk", false);
    REQUIRE(jdk);
    CHECK(jdk->major == 17);
    CHECK(jdk->home == d / "temurin-17.jdk" / "Contents" / "Home");
    CHECK_FALSE(read_jdk(d, false));
    fs::remove_all(d);

    const auto win = jdk_search_dirs("windows-x64", "C:/Users/a", {"C:/Program Files"});
    CHECK(std::find(win.begin(), win.end(), fs::path("C:/Program Files") / "Eclipse Adoptium") != win.end());
    CHECK(std::find(win.begin(), win.end(), fs::path("C:/Users/a") / ".jdks") != win.end());
    const auto lin = jdk_search_dirs("linux-x64", "/home/a", {});
    CHECK(lin.front() == fs::path("/usr/lib/jvm"));

    eu::Json s = jdtls_settings(eu::Json::object());
    apply_project_jdk(s, JdkInfo{"/usr/lib/jvm/java-17", "17.0.12", 17, ""});
    CHECK(s["java"]["configuration"]["runtimes"][0]["name"] == "JavaSE-17");
    CHECK(s["java"]["configuration"]["runtimes"][0]["default"] == true);
    CHECK(s["java"]["configuration"]["updateBuildConfiguration"] == "automatic");
    CHECK(s["java"]["import"]["gradle"]["java"]["home"] == "/usr/lib/jvm/java-17");
    CHECK(s["java"]["import"]["gradle"]["enabled"] == true);
    CHECK(execution_environment(8) == "JavaSE-1.8");
}
