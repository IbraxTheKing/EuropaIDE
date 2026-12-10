#pragma once

// Type JSON unique du Core. La bibliotheque sous-jacente (nlohmann/json)
// reste remplacable : le reste du code ne doit utiliser que eu::Json.
#include <nlohmann/json.hpp>

namespace eu {
using Json = nlohmann::json;
}  // namespace eu
