// Modele de Mod EuropaIDE (com.europaide.modele).
//
// A copier pour commencer un Mod : il montre, en peu de lignes, ce qu'un Mod
// fait avec le SDK (europa::modsdk) :
// - une commande (modele.bonjour) qui lit un parametre et met la vue a jour ;
// - une vue .nuiv/.nuis dont les boutons arrivent en view/action ;
// - un service (modele.compteur) offert aux autres Mods via le Core, et son
//   appel (modele.compter : le Mod s'appelle lui-meme, sans permission ;
//   un autre Mod declarerait la permission mod.services) ;
// - un abonnement a un evenement du Core (document ouvert).
//
// Les commandes, actions et requetes s'executent une a une sur le fil de
// travail du Mod : pas de verrou necessaire pour `clics`.

#include <functional>
#include <stdexcept>
#include <string>

#include "europa/modsdk/mod.hpp"

using eu::Json;

int main() {
    eu::modsdk::Mod mod;
    int clics = 0;
    std::string dernier_document;

    auto afficher = [&](const std::string& texte) { mod.set_view("modele.vue", Json{{"etat", {{"text", texte}}}}); };

    auto bonjour = [&] {
        const std::string mot = mod.settings().value("salutation", std::string("Bonjour"));
        std::string texte = mot + " depuis le Modèle !";
        if (!dernier_document.empty()) texte += " (dernier document ouvert : " + dernier_document + ")";
        afficher(texte);
        mod.show_message("info", texte);
        return texte;
    };

    // Service : « incrementer » et « valeur ». L'appelant est donne par le Core.
    mod.provide_service("modele.compteur", [&](const std::string& method, const Json& params, const std::string& caller) -> Json {
        if (method == "incrementer") clics += params.value("pas", 1);
        else if (method != "valeur") throw std::runtime_error("méthode inconnue : " + method);
        return Json{{"valeur", clics}, {"appelant", caller}};
    });

    // Appel du service sans bloquer le fil de travail (qui sert aussi le service).
    auto compter = [&](std::function<void(Json)> fini) {
        mod.call_service_async("modele.compteur", "incrementer", Json{{"pas", 1}}, [&, fini](Json r, std::string erreur) {
            if (!erreur.empty()) {
                afficher("Erreur : " + erreur);
                return fini(Json());
            }
            afficher("Clics comptés par le service : " + std::to_string(r.value("valeur", 0)));
            fini(r);
        });
    };

    mod.command("modele.bonjour", [&](const Json&) { return Json(bonjour()); });
    mod.command_async("modele.compter", [&](const Json&, eu::modsdk::Mod::Reply reply) {
        compter([reply](Json r) { reply(std::move(r), {}); });
    });
    mod.on_view_action([&](const eu::modsdk::ViewAction& a) {
        if (a.action == "bonjour") bonjour();
        else if (a.action == "compter") compter([](Json) {});
    });
    mod.subscribe("core.document.opened", [&](const std::string&, const std::string&, const Json& data) {
        dernier_document = data.value("path", std::string());
    });
    mod.on_initialized([&] { afficher("Prêt."); });
    return mod.run();
}
