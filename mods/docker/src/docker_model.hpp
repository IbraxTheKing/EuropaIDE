#pragma once

// Modele du Mod Docker/Podman, sans entree/sortie : lecture des listes
// `ps`, `images`, `volume ls` (formats a tabulations, communs a docker et
// podman) et construction de la vue « docker.explorer ».

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "europa/base/json.hpp"

namespace eu::dockermod {

// Formats passes a --format (identiques pour docker et podman).
inline constexpr std::string_view kPsFormat = "{{.ID}}\t{{.Names}}\t{{.Image}}\t{{.State}}\t{{.Status}}";
inline constexpr std::string_view kImagesFormat = "{{.Repository}}\t{{.Tag}}\t{{.ID}}\t{{.Size}}";
inline constexpr std::string_view kVolumesFormat = "{{.Name}}\t{{.Driver}}";

struct Container {
    std::string id, name, image, state, status;
    [[nodiscard]] bool running() const { return state == "running" || state == "restarting" || state == "paused"; }
};

struct Image {
    std::string repository, tag, id, size;
    [[nodiscard]] std::string reference() const;  // depot:tag, ou id si <none>
};

struct Volume {
    std::string name, driver;
};

struct Snapshot {
    std::string engine;   // « Docker » ou « Podman »
    std::string version;  // version du serveur
    std::vector<Container> containers;
    std::vector<Image> images;
    std::vector<Volume> volumes;
    std::vector<std::string> compose_files;  // relatifs a l'espace de travail, '/'
    std::vector<std::string> dockerfiles;
};

[[nodiscard]] std::vector<Container> parse_containers(std::string_view text);
[[nodiscard]] std::vector<Image> parse_images(std::string_view text);
[[nodiscard]] std::vector<Volume> parse_volumes(std::string_view text);

// Fichiers Compose et Dockerfile de l'espace de travail (profondeur et
// nombre d'entrees bornes ; .git, node_modules, build… ignores).
void scan_workspace(const std::filesystem::path& root, std::vector<std::string>& compose,
                    std::vector<std::string>& dockerfiles);
[[nodiscard]] bool is_compose_file(std::string_view name);
[[nodiscard]] bool is_dockerfile(std::string_view name);

// Nom d'image par defaut pour un Dockerfile : nom du dossier, en minuscules,
// limite aux caracteres autorises.
[[nodiscard]] std::string image_name_for(std::string_view dockerfile, std::string_view workspace_name);

struct UiState {
    std::string armed;  // element dont la suppression attend confirmation
    std::string busy;
};

[[nodiscard]] Json build_view(const Snapshot& s, const UiState& ui);
// Moteur introuvable (found = false) ou serveur injoignable.
[[nodiscard]] Json build_unavailable_view(bool found, std::string_view engine, std::string_view detail);
[[nodiscard]] Json build_status_item(const Snapshot& s);

struct ItemRef {
    char kind = 0;  // c conteneur, i image, v volume, f Compose, d Dockerfile
    std::string value;
};
[[nodiscard]] std::optional<ItemRef> parse_item(std::string_view id);

}  // namespace eu::dockermod
