#pragma once

// Mod Java et Kotlin : ou trouver un JDK, quels serveurs telecharger
// (Eclipse JDT LS, java-debug, Kotlin LSP de JetBrains) et comment les
// lancer. Fonctions sans entree/sortie, testees a part.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "europa/base/json.hpp"

namespace eu::javamod {

// Version de JDT LS selon le Java qui l'execute : la plus recente exige
// Java 25, la precedente se contente de Java 21.
struct JdtlsRelease {
    int min_java = 0;
    std::string version;
    std::string stamp;  // horodatage du nom d'archive
};
[[nodiscard]] const std::vector<JdtlsRelease>& jdtls_releases();
// Version a utiliser avec un Java de version majeure `java_major` (aucune
// en dessous de Java 21).
[[nodiscard]] std::optional<JdtlsRelease> jdtls_for(int java_major);
[[nodiscard]] std::string jdtls_url(const JdtlsRelease& r);

inline constexpr std::string_view kJavaDebugVersion = "0.53.1";
[[nodiscard]] std::string java_debug_url();

// Version de repli : les builds du serveur Kotlin expirent (« This build of
// kotlin-server has expired »), le Mod prend donc la derniere publiee.
inline constexpr std::string_view kKotlinServerVersion = "271.3588.0";
// Version de la reponse de l'API GitHub releases/latest de Kotlin/kotlin-lsp
// (tag « kotlin-lsp/v271.3588.0 ») ; vide si illisible.
[[nodiscard]] std::string kotlin_version_from_release(std::string_view github_json);
// Archive autonome du serveur Kotlin de JetBrains pour `platform`
// (linux-x64, macos-arm64, windows-x64…).
[[nodiscard]] std::string kotlin_server_url(std::string_view platform, std::string_view version = kKotlinServerVersion);

// JDK Temurin telecharge quand aucun Java >= 21 n'est installe.
inline constexpr int kTemurinMajor = 25;
[[nodiscard]] std::string temurin_url(std::string_view platform, int major);

// « openjdk version "21.0.3" 2024-04-16 » ou « java version "1.8.0_392" »
// (sortie de java -version) -> 21, 8 ; 0 si illisible.
[[nodiscard]] int java_major(std::string_view version_output);

// bin/java(.exe) d'un JDK : `home` lui-meme ou Contents/Home (macOS).
[[nodiscard]] std::filesystem::path java_in(const std::filesystem::path& home, bool windows);
// Premier JDK sous `dir` (dossier extrait d'une archive), ou vide.
[[nodiscard]] std::filesystem::path find_jdk_home(const std::filesystem::path& dir, bool windows);

// JDK installe : dossier, version lue dans son fichier `release`.
struct JdkInfo {
    std::filesystem::path home;
    std::string version;  // « 21.0.3 »
    int major = 0;
    std::string vendor;   // « Eclipse Adoptium », « Oracle Corporation »…
};
// Contenu d'un fichier `release` de JDK (JAVA_VERSION, IMPLEMENTOR).
[[nodiscard]] std::optional<JdkInfo> parse_jdk_release(std::string_view text);
// JDK dont `home` est le dossier (ou Contents/Home sous macOS) : lu dans
// son fichier `release`, sans lancer java.
[[nodiscard]] std::optional<JdkInfo> read_jdk(const std::filesystem::path& home, bool windows);
// Dossiers ou les JDK s'installent d'habitude (leurs sous-dossiers sont des
// JDK) : /usr/lib/jvm, /Library/Java/JavaVirtualMachines, C:\Program
// Files\Eclipse Adoptium, ~/.jdks (IntelliJ), ~/.sdkman…
[[nodiscard]] std::vector<std::filesystem::path> jdk_search_dirs(std::string_view platform, const std::filesystem::path& home,
                                                                 const std::vector<std::filesystem::path>& program_files);
// Nom d'environnement d'execution d'Eclipse : JavaSE-1.8, JavaSE-21…
[[nodiscard]] std::string execution_environment(int major);
// Applique le JDK du projet aux parametres de JDT LS : runtime par defaut
// (compilation, execution) et JDK de Gradle.
void apply_project_jdk(Json& settings, const JdkInfo& jdk);

// Dossier de configuration de JDT LS pour la plateforme (config_linux…).
[[nodiscard]] std::string jdtls_config_dir(std::string_view platform);
// Ligne de commande de JDT LS (sans le programme java).
[[nodiscard]] std::vector<std::string> jdtls_args(const std::filesystem::path& jdtls_dir, const std::filesystem::path& config_dir,
                                                  const std::filesystem::path& data_dir, const std::filesystem::path& lombok = {});
// Dossier de donnees de JDT LS propre a un espace de travail.
[[nodiscard]] std::string workspace_hash(const std::filesystem::path& workspace);

// Lanceur du serveur Kotlin dans son dossier extrait, ou vide.
[[nodiscard]] std::filesystem::path find_kotlin_launcher(const std::filesystem::path& dir, bool windows);

// URI file:// d'un chemin (encodage pour cent).
[[nodiscard]] std::string file_uri(const std::filesystem::path& path);

// Dossier des composants partages par utilisateur (meme que le Mod Web).
[[nodiscard]] std::filesystem::path default_components_dir();

// Options d'initialisation et parametres de JDT LS.
[[nodiscard]] Json jdtls_settings(const Json& user);
[[nodiscard]] Json jdtls_initialization_options(const std::filesystem::path& workspace, const std::vector<std::filesystem::path>& bundles,
                                                const Json& settings);

}  // namespace eu::javamod
