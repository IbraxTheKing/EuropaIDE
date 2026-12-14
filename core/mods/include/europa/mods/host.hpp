#pragma once

// Hote des Mods : decouvre les Mods installes, les active selon leurs
// evenements d'activation et dialogue avec chacun en JSON-RPC sur
// stdin/stdout (protocole : docs/mods/protocole.md).
//
// L'interface parle a l'hote par messages JSON :
//  - post() : ce que fait l'utilisateur (commande, action dans une vue,
//    fichier enregistre…), depuis n'importe quel thread ;
//  - poll() : ce que les Mods demandent d'afficher (vues, barre d'etat,
//    sortie, notifications), a vider regulierement sur le thread UI.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "europa/base/json.hpp"

namespace eu::mods {

struct HostConfig {
    std::vector<std::filesystem::path> mod_dirs;
    std::filesystem::path workspace;
    // Mods desactives (identifiants) : decouverts mais jamais lances.
    std::vector<std::string> disabled;
    // Parametres par Mod : { "com.europaide.git": { ... } } (deja fusionnes),
    // utilises quand aucun fichier n'est donne ci-dessous.
    Json settings = Json::object();
    std::string core_version;
    // Relances apres un arret anormal (runtime.restartPolicy = on-failure).
    int max_restarts = 3;
    // Autres dossiers de l'espace de travail (multi-racine), apres
    // `workspace` qui reste le dossier principal (cwd des Mods…).
    std::vector<std::filesystem::path> folders;
    // Fichiers de parametres (JSON avec commentaires) : utilisateur et projet
    // (.europaide/settings.json). Donnes, l'hote les lit lui-meme et y ecrit
    // ce que demandent les Mods (settings/update).
    std::filesystem::path user_settings_file;
    std::filesystem::path workspace_settings_file;
    // Limite de memoire residente des Mods sans runtime.maxMemoryMb
    // (0 = aucune). Au-dela, le Mod est arrete et marque en echec.
    std::uint64_t default_memory_limit_mb = 0;
    // Intervalle de surveillance des ressources des Mods.
    std::chrono::milliseconds watchdog_interval{2000};
};

class Host {
public:
    explicit Host(HostConfig config);
    // Arrete proprement tous les Mods (shutdown puis exit, puis kill).
    ~Host();
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // Decouvre les Mods, parcourt une fois tout l'espace de travail et
    // active ceux dont l'activation correspond (onStartup,
    // workspaceContains:…) ; la raison est dans « activatedBy ».
    void start();

    // Message de l'interface (voir docs/mods/protocole.md, « Interface »).
    void post(Json message);

    // Prochain evenement pour l'interface, s'il y en a un.
    [[nodiscard]] std::optional<Json> poll();

    // Appele (depuis n'importe quel thread) quand un evenement arrive.
    void set_wakeup(std::function<void()> wakeup);

    // Etat de tous les Mods (meme contenu que l'evenement « mods »).
    [[nodiscard]] Json list() const;

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

}  // namespace eu::mods
