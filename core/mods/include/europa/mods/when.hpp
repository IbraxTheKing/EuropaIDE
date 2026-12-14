#pragma once

// Clauses « when » / « enablement » des contributions (commandes, menus,
// raccourcis, vues), evaluees par le Core sur un contexte de cles :
//
//   editorLangId == java && !git.busy
//   resourceExtname in com.acme.extensions || (a > 2 && b =~ /^v[0-9]+$/i)
//
// Operateurs : ! && || ( ) == != < <= > >= in =~ ; litteraux 'texte',
// "texte", nombres, true, false ; a droite de == et != un mot nu est un
// texte. Une cle absente vaut faux. Une clause vide est toujours vraie.

#include <string>
#include <string_view>

#include "europa/base/json.hpp"

namespace eu::mods {

// Contexte : objet JSON plat { "editorLangId": "java", "git.hasChanges": true }.
[[nodiscard]] bool evaluate_when(std::string_view clause, const Json& context);
// Message d'erreur si la clause est illisible, vide sinon.
[[nodiscard]] std::string check_when(std::string_view clause);

}  // namespace eu::mods
