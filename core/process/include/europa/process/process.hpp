#pragma once

// Processus enfants : lancement avec stdin/stdout/stderr rediriges vers des
// tubes, lecture et ecriture bloquantes, attente et arret.
//
// Sert a l'hote des Mods (un Mod = un processus), au client LSP et aux Mods
// eux-memes (git, docker…). Implementations : fork/exec sous POSIX,
// CreateProcessW sous Windows (sans fenetre de console, tue avec l'IDE).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "europa/base/error.hpp"

namespace eu::process {

struct Spec {
    // Chemin ou nom de l'executable ; un nom sans separateur est cherche
    // dans le PATH (et PATHEXT sous Windows).
    std::filesystem::path program;
    std::vector<std::string> args;
    // Dossier de travail ; vide = celui du processus courant.
    std::filesystem::path cwd;
    // Variables ajoutees ou remplacees dans l'environnement herite.
    std::vector<std::pair<std::string, std::string>> env;
    // kill() arrete aussi les processus lances par l'enfant (groupe de
    // processus sous POSIX, Job Object sous Windows) : taches de
    // construction (make, gradle…) dont les sous-processus doivent suivre.
    bool kill_tree = false;
};

class Child {
public:
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    // Tue le processus s'il tourne encore et ferme les tubes.
    ~Child();

    [[nodiscard]] static Expected<std::unique_ptr<Child>> spawn(const Spec& spec);

    // Ecrit tout `data` sur l'entree standard de l'enfant (bloquant).
    Expected<void> write(std::string_view data);
    void close_stdin();

    // Lecture bloquante ; 0 = fin du flux (enfant termine ou tube ferme).
    std::size_t read_stdout(char* buffer, std::size_t size);
    std::size_t read_stderr(char* buffer, std::size_t size);

    // Attend la fin du processus et renvoie son code de sortie
    // (128 + signal sous POSIX s'il a ete tue).
    int wait();
    [[nodiscard]] std::optional<int> try_wait();
    void kill();

    [[nodiscard]] long pid() const noexcept;

    struct Impl;

private:
    explicit Child(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

struct Output {
    int exit_code = -1;
    std::string out;
    std::string err;
};

// Lance, envoie `input` sur stdin, lit stdout et stderr jusqu'a la fin.
[[nodiscard]] Expected<Output> run(const Spec& spec, std::string_view input = {});

// Cherche un executable dans le PATH ; NotFound s'il n'y est pas.
[[nodiscard]] Expected<std::filesystem::path> find_executable(std::string_view name);

// Valeur d'une variable d'environnement du processus courant (UTF-8).
[[nodiscard]] std::optional<std::string> get_env(std::string_view name);

// Memoire residente (octets) du processus `pid` ; vide s'il n'existe plus
// ou si le systeme ne la donne pas. Linux : /proc/<pid>/statm ; macOS :
// proc_pidinfo ; Windows : WorkingSetSize.
[[nodiscard]] std::optional<std::uint64_t> resident_bytes(long pid);

// Chemin de l'executable courant.
[[nodiscard]] std::filesystem::path current_executable();

}  // namespace eu::process
