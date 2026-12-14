#include "uml_editor.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>
#include <vector>

namespace eu::javamod::uml {

namespace {

const std::vector<std::pair<std::string, std::string>> kRelationKinds = {
    {"association", "Association"}, {"extends", "Héritage"},       {"implements", "Réalisation"},
    {"aggregation", "Agrégation"},  {"composition", "Composition"}, {"dependency", "Dépendance"},
};

std::string str(const Json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool flag(const Json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() && it->get<bool>();
}

std::string trim(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::vector<std::string> words(std::string_view s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!cur.empty()) out.push_back(std::move(cur)), cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

// Lettres ASCII, chiffres, _ et $, ou octets UTF-8 (lettres accentuees).
bool ident_char(unsigned char c, bool first) {
    if (c >= 0x80) return true;
    if (std::isalpha(c) || c == '_' || c == '$') return true;
    return !first && std::isdigit(c);
}

bool is_identifier(std::string_view s) {
    if (s.empty() || !ident_char(static_cast<unsigned char>(s[0]), true)) return false;
    return std::all_of(s.begin() + 1, s.end(), [](char c) { return ident_char(static_cast<unsigned char>(c), false); });
}

std::string vis(const Json& v) {
    const std::string s = v.value("visibility", std::string("+"));
    if (s == "-" || s == "private") return "-";
    if (s == "#" || s == "protected") return "#";
    if (s == "~" || s == "package" || s == "internal") return "~";
    return "+";
}

std::string qualified(const std::string& package, const std::string& name) { return package.empty() ? name : package + "." + name; }

std::string class_id(const Json& c) {
    std::string id = str(c, "id");
    return id.empty() ? qualified(str(c, "package"), str(c, "name")) : id;
}

double snap(double v) { return std::round(v / 10.0) * 10.0; }

std::string stereotype(const std::string& kind) {
    if (kind == "interface") return "«interface»";
    if (kind == "enum") return "«enumeration»";
    if (kind == "record") return "«record»";
    if (kind == "annotation") return "«annotation»";
    if (kind == "data") return "«data»";
    if (kind == "object") return "«object»";
    return {};
}

// Visibilite et mots-cles en tete.
struct Prefix {
    char visibility = 0;
    bool is_static = false, is_abstract = false, is_final = false;
    std::string rest;
};

Prefix parse_prefix(std::string_view text) {
    Prefix p;
    std::string rest = trim(text);
    if (!rest.empty() && std::string_view("+-#~").find(rest[0]) != std::string_view::npos) {
        p.visibility = rest[0];
        rest = trim(std::string_view(rest).substr(1));
    }
    for (;;) {
        const auto w = words(rest);
        if (w.empty() || w[0].size() == rest.size()) break;
        const std::string& word = w[0];
        if (word == "static") p.is_static = true;
        else if (word == "abstract") p.is_abstract = true;
        else if (word == "final" || word == "val") p.is_final = true;
        else if (word == "public") p.visibility = '+';
        else if (word == "private") p.visibility = '-';
        else if (word == "protected") p.visibility = '#';
        else if (word == "internal") p.visibility = '~';
        else break;
        rest = trim(std::string_view(rest).substr(word.size()));
    }
    p.rest = rest;
    return p;
}

// Parametres separes par des virgules hors des chevrons (Map<K, V>).
std::vector<std::string> split_params(std::string_view s) {
    std::vector<std::string> out(1);
    int depth = 0;
    for (char c : s) {
        if (c == '<' || c == '(' || c == '[') ++depth;
        if (c == '>' || c == ')' || c == ']') --depth;
        if (c == ',' && depth == 0) {
            out.emplace_back();
            continue;
        }
        out.back() += c;
    }
    return out;
}

// « nom type » a la Java : dernier mot = nom.
std::pair<std::string, std::string> split_last_word(const std::string& s) {
    const auto t = trim(s);
    const auto pos = t.find_last_of(" \t");
    if (pos == std::string::npos) return {t, {}};
    return {trim(std::string_view(t).substr(pos + 1)), trim(std::string_view(t).substr(0, pos))};
}

// « commandes 0..* » -> (role, multiplicite).
std::pair<std::string, std::string> parse_role(std::string_view t) {
    std::string label, mult;
    for (const auto& w : words(t)) {
        const bool chars_ok = std::all_of(w.begin(), w.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) || c == '.' || c == '*' || c == 'n'; });
        const bool has = std::any_of(w.begin(), w.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) || c == '*'; });
        if (chars_ok && has) {
            mult = w;
        } else {
            label += (label.empty() ? "" : " ") + w;
        }
    }
    return {label, mult};
}

std::string insert_after_vis(const std::string& text, const std::string& prefix) {
    if (prefix.empty()) return text;
    const auto sp = text.find(' ');
    return sp == std::string::npos ? prefix + text : text.substr(0, sp) + " " + prefix + text.substr(sp + 1);
}

std::string member_prefix(const Json& v) {
    std::string p;
    if (flag(v, "static")) p += "static ";
    if (flag(v, "abstract")) p += "abstract ";
    return p;
}

// Ligne d'un compartiment : « attr:2 », « op:0 », « lit:1 ».
std::pair<std::string, std::size_t> parse_item(const std::string& id) {
    const auto c = id.find(':');
    if (c == std::string::npos) return {{}, 0};
    try {
        return {id.substr(0, c), static_cast<std::size_t>(std::stoul(id.substr(c + 1)))};
    } catch (...) {
        return {{}, 0};
    }
}

const char* item_key(const std::string& kind) {
    if (kind == "attr") return "attributes";
    if (kind == "op") return "operations";
    if (kind == "lit") return "literals";
    return nullptr;
}

Json* find_class(Json& model, const Json& id) {
    if (!id.is_string()) return nullptr;
    for (auto& c : model["classes"]) {
        if (class_id(c) == id.get<std::string>()) return &c;
    }
    return nullptr;
}

Json prompt(const char* title, const char* message, const char* placeholder, const char* accept = "Ajouter") {
    return Json{{"title", title}, {"message", message}, {"placeholder", placeholder}, {"accept", accept}};
}

}  // namespace

std::string attribute_text(const Json& a) {
    const std::string ty = str(a, "type"), name = str(a, "name");
    return ty.empty() ? vis(a) + " " + name : vis(a) + " " + name + " : " + ty;
}

std::string operation_text(const Json& o) {
    std::string params;
    for (const auto& p : o.value("parameters", Json::array())) {
        if (!params.empty()) params += ", ";
        params += str(p, "name") + ": " + str(p, "type");
    }
    std::string base = vis(o) + " " + str(o, "name") + "(" + params + ")";
    const std::string ret = str(o, "returnType");
    return ret.empty() ? base : base + " : " + ret;
}

Json parse_attribute(std::string_view text) {
    const auto p = parse_prefix(text);
    std::string name, ty;
    if (const auto colon = p.rest.find(':'); colon != std::string::npos) {
        name = trim(std::string_view(p.rest).substr(0, colon));
        ty = trim(std::string_view(p.rest).substr(colon + 1));
    } else {
        std::tie(name, ty) = split_last_word(p.rest);
    }
    if (!is_identifier(name)) return nullptr;
    Json a{{"name", name}, {"type", ty}, {"visibility", std::string(1, p.visibility ? p.visibility : '-')}};
    if (p.is_static) a["static"] = true;
    if (p.is_final) a["final"] = true;
    return a;
}

Json parse_operation(std::string_view text) {
    const auto p = parse_prefix(text);
    const auto open = p.rest.find('('), close = p.rest.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close < open) return nullptr;
    // « void payer(...) » a la Java : type avant le nom.
    auto [name, java_ret] = split_last_word(p.rest.substr(0, open));
    if (!is_identifier(name)) return nullptr;
    Json params = Json::array();
    for (const auto& raw : split_params(std::string_view(p.rest).substr(open + 1, close - open - 1))) {
        const auto t = trim(raw);
        if (t.empty()) continue;
        std::string n, ty;
        if (const auto colon = t.find(':'); colon != std::string::npos) {
            n = trim(std::string_view(t).substr(0, colon));
            ty = trim(std::string_view(t).substr(colon + 1));
        } else {
            std::tie(n, ty) = split_last_word(t);
            if (ty.empty()) continue;
        }
        params.push_back(Json{{"name", n}, {"type", ty}});
    }
    std::string after = trim(std::string_view(p.rest).substr(close + 1));
    std::string ret = !after.empty() && after[0] == ':' ? trim(std::string_view(after).substr(1)) : java_ret;
    Json o{{"name", name}, {"returnType", ret}, {"parameters", params}, {"visibility", std::string(1, p.visibility ? p.visibility : '+')}};
    if (p.is_static) o["static"] = true;
    if (p.is_abstract) o["abstract"] = true;
    return o;
}

void Editor::normalize(Json& m) {
    if (!m.is_object()) m = Json::object();
    for (const char* k : {"classes", "relations"}) {
        if (!m.contains(k) || !m[k].is_array()) m[k] = Json::array();
    }
    if (!m.contains("version")) m["version"] = 1;
    std::size_t i = 0;
    for (auto& c : m["classes"]) {
        if (str(c, "id").empty()) c["id"] = class_id(c);
        if (!c.contains("x") || !c["x"].is_number() || !c.contains("y") || !c["y"].is_number()) {
            c["x"] = 40.0 + static_cast<double>(i % 4) * 260.0;
            c["y"] = 40.0 + static_cast<double>(i / 4) * 240.0;
        }
        ++i;
    }
}

Json Editor::document(const Json& model) {
    Json nodes = Json::array(), edges = Json::array();
    for (const auto& c : model["classes"]) {
        const std::string kind = c.value("kind", std::string("class"));
        Json header = Json::array();
        if (auto s = stereotype(kind); !s.empty()) header.push_back(Json{{"text", s}, {"dim", true}});
        header.push_back(Json{{"text", c.value("name", std::string("?"))}, {"bold", true}, {"italic", kind == "abstract" || kind == "interface"}});
        if (auto pkg = str(c, "package"); !pkg.empty()) header.push_back(Json{{"text", pkg}, {"dim", true}});
        Json first = Json::array(), ops = Json::array();
        std::size_t i = 0;
        for (const auto& l : c.value("literals", Json::array())) {
            first.push_back(Json{{"id", "lit:" + std::to_string(i++)}, {"text", l.is_string() ? l.get<std::string>() : std::string()}});
        }
        i = 0;
        for (const auto& a : c.value("attributes", Json::array())) {
            first.push_back(Json{{"id", "attr:" + std::to_string(i)},
                                 {"text", attribute_text(a)},
                                 {"underline", flag(a, "static")},
                                 {"edit", {{"title", "Modifier le membre"}, {"message", "Laissez vide pour le supprimer."}, {"text", insert_after_vis(attribute_text(a), member_prefix(a))}}}});
            ++i;
        }
        i = 0;
        for (const auto& o : c.value("operations", Json::array())) {
            ops.push_back(Json{{"id", "op:" + std::to_string(i)},
                               {"text", operation_text(o)},
                               {"italic", flag(o, "abstract")},
                               {"underline", flag(o, "static")},
                               {"edit", {{"title", "Modifier le membre"}, {"message", "Laissez vide pour le supprimer."}, {"text", insert_after_vis(operation_text(o), member_prefix(o))}}}});
            ++i;
        }
        const std::string name = c.value("name", std::string());
        Json node{{"id", class_id(c)},
                  {"x", c.value("x", 0.0)},
                  {"y", c.value("y", 0.0)},
                  {"header", header},
                  {"sections", Json::array({first, ops})},
                  {"edit", {{"title", "Renommer « " + name + " »"}, {"message", "Le code sera renommé à la prochaine génération (nouvelle classe)."}, {"accept", "Renommer"}, {"text", name}}}};
        if (auto f = str(c, "file"); !f.empty()) node["file"] = f;
        nodes.push_back(std::move(node));
    }
    std::size_t ri = 0;
    for (const auto& r : model["relations"]) {
        const std::string kind = r.value("kind", std::string("association"));
        Json e{{"id", "r" + std::to_string(ri++)}, {"from", r.value("from", std::string())}, {"to", r.value("to", std::string())}};
        e["line"] = kind == "implements" || kind == "dependency" ? "dashed" : "solid";
        e["start"] = kind == "aggregation" ? "diamond" : kind == "composition" ? "diamond-filled" : "none";
        e["end"] = kind == "extends" || kind == "implements" ? "triangle" : kind == "association" || kind == "dependency" ? "arrow" : "none";
        std::string label = str(r, "label"), mult = str(r, "multiplicity");
        e["label"] = label.empty() ? mult : mult.empty() ? label : label + "  " + mult;
        e["edit"] = Json{{"title", "Relation"}, {"message", "Nom du rôle et multiplicité côté arrivée."}, {"placeholder", "rôle multiplicité (ex. commandes 0..*)"},
                         {"text", label.empty() ? mult : mult.empty() ? label : label + " " + mult}};
        edges.push_back(std::move(e));
    }
    Json kinds = Json::array();
    for (const auto& [id, title] : kRelationKinds) kinds.push_back(Json{{"id", id}, {"title", title}});
    const char* class_hint = "Nom (ex. Client, ou « abstract Compte », « data Point »)";
    Json tools = Json::array({
        {{"id", "addClass"}, {"title", "Classe"}, {"icon", "add"}, {"tooltip", "Ajouter une classe (ou double-clic sur le fond)"}, {"prompt", prompt("Nouvelle classe", "", class_hint)}},
        {{"id", "addInterface"}, {"title", "Interface"}, {"prompt", prompt("Nouvelle interface", "", "Nom")}},
        {{"id", "addEnum"}, {"title", "Énumération"}, {"prompt", prompt("Nouvelle énumération", "", "Nom")}},
        {{"id", "addAttribute"}, {"title", "Attribut"}, {"icon", "add"}, {"needsSelection", true}, {"tooltip", "Ajouter un attribut à la classe sélectionnée"},
         {"prompt", prompt("Nouvel attribut", "Syntaxe UML : visibilité (+ - # ~), nom, type.", "- nom : String")}},
        {{"id", "addOperation"}, {"title", "Opération"}, {"icon", "add"}, {"needsSelection", true}, {"tooltip", "Ajouter une opération à la classe sélectionnée"},
         {"prompt", prompt("Nouvelle opération", "Syntaxe UML : visibilité (+ - # ~), nom, paramètres, type.", "+ calculer(montant: double) : double")}},
        {{"id", "extract"}, {"title", "Relire le code"}, {"icon", "refresh"}, {"tooltip", "Mettre le diagramme à jour depuis le code du projet"}},
        {{"id", "generate"}, {"title", "Générer le code"}, {"icon", "code"}, {"accent", true}, {"tooltip", "Créer ou compléter les classes Java/Kotlin du diagramme"}},
        {{"id", "export"}, {"title", "PlantUML"}, {"icon", "document"}, {"tooltip", "Exporter le diagramme en PlantUML (.puml)"}},
    });
    return Json{{"nodes", nodes},
                {"edges", edges},
                {"tools", tools},
                {"edgeKinds", kinds},
                {"create", prompt("Nouvelle classe", "", class_hint)},
                {"empty", "Diagramme vide : « Relire le code » pour l'extraire du projet, ou double-cliquez pour ajouter une classe."}};
}

Json Editor::reply(Session& s, std::string message, Json select) const {
    Json r{{"document", document(s.model)}, {"modified", s.modified}};
    if (!message.empty()) r["message"] = std::move(message);
    if (!select.is_null()) r["select"] = std::move(select);
    return r;
}

Json Editor::open(const std::string& session, const std::string& path, const std::string& text) {
    Json model = Json::object();
    if (!trim(text).empty()) {
        model = Json::parse(text, nullptr, false);
        if (model.is_discarded() || !model.is_object()) throw std::runtime_error("le fichier ne contient pas un diagramme UML (objet JSON attendu)");
    }
    normalize(model);
    auto& s = sessions_[session];
    s = Session{path, std::move(model), false};
    return reply(s);
}

Json Editor::save(const std::string& session) {
    auto it = sessions_.find(session);
    if (it == sessions_.end()) throw std::runtime_error("session inconnue");
    it->second.modified = false;
    return Json{{"text", it->second.model.dump(2) + "\n"}};
}

void Editor::close(const std::string& session) { sessions_.erase(session); }

Json Editor::edit(const std::string& session, const Json& e) {
    auto it = sessions_.find(session);
    if (it == sessions_.end()) throw std::runtime_error("session inconnue");
    Session& s = it->second;
    Json& m = s.model;
    const std::string kind = e.value("kind", std::string());
    const std::string value = trim(e.value("value", std::string()));
    const Json sel = e.value("selection", Json());
    auto changed = [&](std::string message = {}, Json select = nullptr) {
        s.modified = true;
        return reply(s, std::move(message), std::move(select));
    };

    // Paquet et langage des nouvelles classes : ceux de la classe choisie, sinon de la premiere.
    auto defaults = [&]() {
        const Json* c = nullptr;
        if (sel.is_object() && sel.contains("node")) c = find_class(m, sel["node"]);
        if (!c && !m["classes"].empty()) c = &m["classes"][0];
        std::string package = c ? str(*c, "package") : str(m, "package");
        std::string language = c ? str(*c, "language") : std::string();
        if (language.empty()) language = m.value("language", std::string("java"));
        return std::pair{package, language};
    };
    auto add_class = [&](const std::string& default_kind, const Json& at) -> Json {
        const auto w = words(value);
        std::string k = default_kind, name;
        if (w.size() == 1) {
            name = w[0];
        } else if (w.size() == 2 || (w.size() == 3 && w[1] == "class")) {
            static const std::map<std::string, std::string> kinds = {{"abstract", "abstract"}, {"interface", "interface"}, {"enum", "enum"},
                                                                     {"record", "record"},     {"data", "data"},           {"object", "object"},
                                                                     {"annotation", "annotation"}, {"@interface", "annotation"}, {"class", "class"}};
            auto f = kinds.find(w[0]);
            if (f == kinds.end()) return reply(s, "Genre de classe inconnu : " + w[0]);
            k = f->second;
            name = w.back();
        }
        if (!is_identifier(name)) return reply(s, "Nom de classe invalide.");
        auto [package, language] = defaults();
        const std::string id = qualified(package, name);
        if (find_class(m, id)) return reply(s, "La classe " + name + " existe déjà.");
        const double x = at.is_array() && at.size() == 2 ? at[0].get<double>() : 40.0;
        const double y = at.is_array() && at.size() == 2 ? at[1].get<double>() : 40.0;
        m["classes"].push_back(Json{{"id", id}, {"name", name}, {"package", package}, {"kind", k}, {"language", language},
                                    {"attributes", Json::array()}, {"operations", Json::array()}, {"x", snap(x)}, {"y", snap(y)}});
        return changed({}, Json{{"node", id}});
    };
    // Ajoute (index absent) ou remplace un membre ; texte vide : supprime.
    auto apply_member = [&](Json& c, const std::string& item, bool operation) -> Json {
        const auto [ik, idx] = parse_item(item);
        if (const char* key = item_key(ik); key && c.contains(key) && idx < c[key].size()) c[key].erase(idx);
        if (value.empty()) return changed();
        const bool is_enum = c.value("kind", std::string()) == "enum";
        const std::string cid = class_id(c);
        if (operation || value.find('(') != std::string::npos) {
            Json o = parse_operation(value);
            if (o.is_null()) return reply(s, "Syntaxe non reconnue.");
            c["operations"].push_back(o);
            return changed({}, Json{{"node", cid}, {"item", "op:" + std::to_string(c["operations"].size() - 1)}});
        }
        if (is_enum && is_identifier(value)) {
            if (!c.contains("literals") || !c["literals"].is_array()) c["literals"] = Json::array();
            c["literals"].push_back(value);
            return changed({}, Json{{"node", cid}, {"item", "lit:" + std::to_string(c["literals"].size() - 1)}});
        }
        Json a = parse_attribute(value);
        if (a.is_null()) return reply(s, "Syntaxe non reconnue.");
        if (!c.contains("attributes") || !c["attributes"].is_array()) c["attributes"] = Json::array();
        c["attributes"].push_back(a);
        return changed({}, Json{{"node", cid}, {"item", "attr:" + std::to_string(c["attributes"].size() - 1)}});
    };

    if (kind == "move") {
        Json* c = find_class(m, e.value("node", Json()));
        if (!c) return reply(s);
        (*c)["x"] = e.value("x", 0.0);
        (*c)["y"] = e.value("y", 0.0);
        return changed();
    }
    if (kind == "create") return add_class("class", e.value("at", Json()));
    if (kind == "tool") {
        const std::string tool = e.value("tool", std::string());
        if (tool == "addClass") return add_class("class", e.value("at", Json()));
        if (tool == "addInterface") return add_class("interface", e.value("at", Json()));
        if (tool == "addEnum") return add_class("enum", e.value("at", Json()));
        if (tool == "addAttribute" || tool == "addOperation") {
            Json* c = sel.is_object() ? find_class(m, sel.value("node", Json())) : nullptr;
            if (!c) return reply(s, "Sélectionnez d'abord une classe.");
            return apply_member(*c, {}, tool == "addOperation");
        }
        if (tool == "extract" && extract) {
            Json r = extract(m, s.path);
            if (r.contains("model") && r["model"].is_object()) {
                m = r["model"];
                normalize(m);
            }
            return changed("Diagramme mis à jour depuis le code (Ctrl+S pour l'enregistrer).");
        }
        if (tool == "generate" && generate) {
            Json r = generate(m, s.path);
            auto n = [&](const char* k) { return r.contains(k) && r[k].is_array() ? r[k].size() : 0; };
            return reply(s, "Code généré : " + std::to_string(n("created")) + " fichier(s) créé(s), " + std::to_string(n("updated")) + " complété(s), " +
                                std::to_string(n("skipped")) + " ignoré(s).");
        }
        if (tool == "export" && export_plantuml) {
            (void)export_plantuml(m, s.path);
            return reply(s, "Diagramme exporté en PlantUML.");
        }
        return reply(s, "Outil inconnu : " + tool);
    }
    if (kind == "connect") {
        const std::string rk = e.value("edgeKind", std::string("association"));
        Json* a = find_class(m, e.value("from", Json()));
        Json* b = find_class(m, e.value("to", Json()));
        if (!a || !b) return reply(s);
        const std::string fid = class_id(*a), tid = class_id(*b);
        if (fid == tid && (rk == "extends" || rk == "implements")) return reply(s, "Une classe ne peut pas hériter d'elle-même.");
        for (std::size_t i = 0; i < m["relations"].size(); ++i) {
            const auto& r = m["relations"][i];
            if (str(r, "from") == fid && str(r, "to") == tid && str(r, "kind") == rk) return reply(s, {}, Json{{"edge", "r" + std::to_string(i)}});
        }
        m["relations"].push_back(Json{{"from", fid}, {"to", tid}, {"kind", rk}});
        // Heritage et realisation : aussi dans la classe (code genere).
        if (rk == "extends" || rk == "implements") {
            if (!a->contains(rk) || !(*a)[rk].is_array()) (*a)[rk] = Json::array();
            const std::string name = str(*b, "name");
            if (std::find((*a)[rk].begin(), (*a)[rk].end(), Json(name)) == (*a)[rk].end()) (*a)[rk].push_back(name);
        }
        return changed({}, Json{{"edge", "r" + std::to_string(m["relations"].size() - 1)}});
    }
    if (kind == "edit") {
        if (e.contains("edge")) {
            const std::string eid = e.value("edge", std::string());
            const std::size_t ri = eid.size() > 1 ? std::stoul(eid.substr(1)) : m["relations"].size();
            if (ri >= m["relations"].size()) return reply(s);
            auto [label, mult] = parse_role(value);
            m["relations"][ri]["label"] = label;
            m["relations"][ri]["multiplicity"] = mult;
            return changed();
        }
        Json* c = find_class(m, e.value("node", Json()));
        if (!c) return reply(s);
        if (e.contains("item")) {
            const auto [ik, idx] = parse_item(e.value("item", std::string()));
            return apply_member(*c, e.value("item", std::string()), ik == "op");
        }
        // Renommer la classe : relations et heritages suivent.
        if (!is_identifier(value) || value == str(*c, "name")) return reply(s);
        const std::string old_id = class_id(*c), old_name = str(*c, "name");
        const std::string new_id = qualified(str(*c, "package"), value);
        (*c)["name"] = value;
        (*c)["id"] = new_id;
        c->erase("file");  // nouveau fichier : l'ancien reste tel quel
        for (auto& r : m["relations"]) {
            for (const char* k : {"from", "to"}) {
                if (str(r, k) == old_id) r[k] = new_id;
            }
        }
        for (auto& other : m["classes"]) {
            for (const char* k : {"extends", "implements"}) {
                if (!other.contains(k) || !other[k].is_array()) continue;
                for (auto& x : other[k]) {
                    if (x == old_name || x == old_id) x = value;
                }
            }
        }
        return changed({}, Json{{"node", new_id}});
    }
    if (kind == "delete") {
        if (e.contains("edge")) {
            const std::string eid = e.value("edge", std::string());
            const std::size_t ri = eid.size() > 1 ? std::stoul(eid.substr(1)) : m["relations"].size();
            if (ri >= m["relations"].size()) return reply(s);
            const Json r = m["relations"][ri];
            m["relations"].erase(ri);
            const std::string rk = str(r, "kind");
            if (rk == "extends" || rk == "implements") {
                std::string to = str(r, "to");
                to = to.substr(to.rfind('.') == std::string::npos ? 0 : to.rfind('.') + 1);
                if (Json* from = find_class(m, r["from"]); from && from->contains(rk) && (*from)[rk].is_array()) {
                    auto& list = (*from)[rk];
                    for (std::size_t i = list.size(); i-- > 0;) {
                        std::string x = list[i].is_string() ? list[i].get<std::string>() : std::string();
                        x = x.substr(x.rfind('.') == std::string::npos ? 0 : x.rfind('.') + 1);
                        if (x == to) list.erase(i);
                    }
                }
            }
            return changed();
        }
        Json* c = find_class(m, e.value("node", Json()));
        if (!c) return reply(s);
        if (e.contains("item")) {
            const auto [ik, idx] = parse_item(e.value("item", std::string()));
            if (const char* key = item_key(ik); key && c->contains(key) && idx < (*c)[key].size()) (*c)[key].erase(idx);
            return changed();
        }
        const std::string id = class_id(*c);
        auto& classes = m["classes"];
        for (std::size_t i = 0; i < classes.size(); ++i) {
            if (class_id(classes[i]) == id) {
                classes.erase(i);
                break;
            }
        }
        auto& rels = m["relations"];
        for (std::size_t i = rels.size(); i-- > 0;) {
            if (str(rels[i], "from") == id || str(rels[i], "to") == id) rels.erase(i);
        }
        return changed();
    }
    return reply(s);
}

}  // namespace eu::javamod::uml
