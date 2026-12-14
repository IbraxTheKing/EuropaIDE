#pragma once

// Editeur de diagrammes de classes UML (fichiers *.uml.json), pour
// l'editeur de graphes generique de l'interface (Mod API 1.5) : le modele
// UML et son sens restent ici ; l'interface dessine le document de graphe
// que ce module produit et renvoie les gestes de l'utilisateur.

#include <functional>
#include <map>
#include <string>
#include <string_view>

#include "europa/base/json.hpp"

namespace eu::javamod::uml {

class Editor {
public:
    // Outils lies au projet (relire le code, generer, exporter) : recoivent
    // le modele et le chemin du diagramme, renvoient la reponse de la
    // commande correspondante ({model} pour la relecture).
    using Tool = std::function<Json(const Json& model, const std::string& path)>;
    Tool extract, generate, export_plantuml;

    // Requetes de l'hote (editor/open, editor/edit, editor/save) et fermeture.
    Json open(const std::string& session, const std::string& path, const std::string& text);
    Json edit(const std::string& session, const Json& edit);
    Json save(const std::string& session);
    void close(const std::string& session);

    // Document de graphe d'un modele (tests).
    [[nodiscard]] static Json document(const Json& model);
    // Complete un modele lu : tableaux, ids et positions.
    static void normalize(Json& model);

private:
    struct Session {
        std::string path;
        Json model;
        bool modified = false;
    };
    std::map<std::string, Session> sessions_;

    Json reply(Session& s, std::string message = {}, Json select = nullptr) const;
};

// Syntaxe UML des membres (exposee pour les tests).
[[nodiscard]] Json parse_attribute(std::string_view text);   // null si illisible
[[nodiscard]] Json parse_operation(std::string_view text);   // null si illisible
[[nodiscard]] std::string attribute_text(const Json& a);
[[nodiscard]] std::string operation_text(const Json& o);

}  // namespace eu::javamod::uml
