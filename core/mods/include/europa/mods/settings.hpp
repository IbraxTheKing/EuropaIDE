#pragma once

// Parametres des Mods : chaque Mod a sa cle (son identifiant) dans
// settings.json, decrite par le schema JSON de contributes.settings.
//
// Valeur effective d'un parametre = defaut du schema, puis valeur de
// l'utilisateur, puis valeur du projet (.europaide/settings.json). Une
// valeur invalide est ignoree (avec un avertissement) : la couche du dessous
// s'applique. « scope » d'une propriete : "user" (jamais par projet),
// "workspace" ou "any" (defaut).

#include <string>
#include <string_view>
#include <vector>

#include "europa/base/json.hpp"

namespace eu::mods {

// Valeurs par defaut des proprietes du schema (objet, recursif).
[[nodiscard]] Json settings_defaults(const Json& schema);

// Message d'erreur si `value` ne respecte pas `schema` (sous-ensemble de JSON
// Schema : type, enum, const, minimum, maximum, exclusiveMinimum,
// exclusiveMaximum, minLength, maxLength, pattern, items, properties,
// required, minItems, maxItems), vide sinon.
[[nodiscard]] std::string validate_setting(const Json& schema, const Json& value);

// Une propriete peut-elle etre ecrite dans cette couche ("user", "workspace") ?
[[nodiscard]] bool setting_scope_allows(const Json& schema, std::string_view key, std::string_view target);

// Parametres effectifs d'un Mod. `warnings` recoit une ligne par valeur
// ignoree (« autoRefreshSeconds (projet) : doit etre >= 0 »).
[[nodiscard]] Json effective_settings(const Json& schema, const Json& user, const Json& workspace, std::vector<std::string>* warnings = nullptr);

}  // namespace eu::mods
