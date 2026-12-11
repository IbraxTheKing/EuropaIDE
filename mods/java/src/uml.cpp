#include "uml.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "europa/base/path.hpp"

namespace fs = std::filesystem;

namespace eu::javamod::uml {

// ── Modele ──────────────────────────────────────────────────────────────

Class* Model::find(std::string_view name) {
    return const_cast<Class*>(static_cast<const Model*>(this)->find(name));
}

const Class* Model::find(std::string_view name) const {
    for (const auto& c : classes) {
        if (c.qualified() == name) return &c;
    }
    const Class* found = nullptr;
    for (const auto& c : classes) {
        if (c.name == name) {
            if (found) return found;  // ambigu : le premier
            found = &c;
        }
    }
    return found;
}

namespace {

std::string vis_string(char v) { return std::string(1, v); }

char vis_char(const Json& j) {
    const std::string v = j.value("visibility", std::string("+"));
    if (v == "-" || v == "private") return '-';
    if (v == "#" || v == "protected") return '#';
    if (v == "~" || v == "package" || v == "internal") return '~';
    return '+';
}

std::vector<std::string> strings(const Json& j, const char* key) {
    std::vector<std::string> out;
    for (const auto& v : j.value(key, Json::array())) {
        if (v.is_string()) out.push_back(v.get<std::string>());
    }
    return out;
}

}  // namespace

Json to_json(const Model& m) {
    Json classes = Json::array();
    for (const auto& c : m.classes) {
        Json attrs = Json::array();
        for (const auto& a : c.attributes) {
            Json j{{"name", a.name}, {"type", a.type}, {"visibility", vis_string(a.visibility)}};
            if (a.is_static) j["static"] = true;
            if (a.is_final) j["final"] = true;
            attrs.push_back(std::move(j));
        }
        Json ops = Json::array();
        for (const auto& o : c.operations) {
            Json params = Json::array();
            for (const auto& p : o.parameters) params.push_back({{"name", p.name}, {"type", p.type}});
            Json j{{"name", o.name}, {"returnType", o.return_type}, {"parameters", params}, {"visibility", vis_string(o.visibility)}};
            if (o.is_static) j["static"] = true;
            if (o.is_abstract) j["abstract"] = true;
            ops.push_back(std::move(j));
        }
        Json j{{"id", c.qualified()},
               {"name", c.name},
               {"package", c.package},
               {"kind", c.kind},
               {"language", c.language == Language::Kotlin ? "kotlin" : "java"},
               {"attributes", attrs},
               {"operations", ops},
               {"x", c.x},
               {"y", c.y}};
        if (!c.extends.empty()) j["extends"] = c.extends;
        if (!c.implements.empty()) j["implements"] = c.implements;
        if (!c.literals.empty()) j["literals"] = c.literals;
        if (!c.file.empty()) j["file"] = c.file;
        classes.push_back(std::move(j));
    }
    Json relations = Json::array();
    for (const auto& r : m.relations) {
        Json j{{"from", r.from}, {"to", r.to}, {"kind", r.kind}};
        if (!r.label.empty()) j["label"] = r.label;
        if (!r.multiplicity.empty()) j["multiplicity"] = r.multiplicity;
        relations.push_back(std::move(j));
    }
    return Json{{"version", 1}, {"classes", classes}, {"relations", relations}};
}

Model from_json(const Json& j) {
    Model m;
    for (const auto& cj : j.value("classes", Json::array())) {
        Class c;
        c.name = cj.value("name", std::string());
        c.package = cj.value("package", std::string());
        if (c.name.empty()) {
            // « id » seul : nom qualifie.
            const std::string id = cj.value("id", std::string());
            const auto dot = id.rfind('.');
            c.name = dot == std::string::npos ? id : id.substr(dot + 1);
            if (dot != std::string::npos && c.package.empty()) c.package = id.substr(0, dot);
        }
        if (c.name.empty()) continue;
        c.kind = cj.value("kind", std::string("class"));
        c.language = cj.value("language", std::string("java")) == "kotlin" ? Language::Kotlin : Language::Java;
        c.extends = strings(cj, "extends");
        c.implements = strings(cj, "implements");
        c.literals = strings(cj, "literals");
        c.file = cj.value("file", std::string());
        c.x = cj.value("x", 0.0);
        c.y = cj.value("y", 0.0);
        for (const auto& a : cj.value("attributes", Json::array())) {
            Attribute at{a.value("name", std::string()), a.value("type", std::string()), vis_char(a), a.value("static", false),
                         a.value("final", false)};
            if (!at.name.empty()) c.attributes.push_back(std::move(at));
        }
        for (const auto& o : cj.value("operations", Json::array())) {
            Operation op;
            op.name = o.value("name", std::string());
            op.return_type = o.value("returnType", std::string());
            op.visibility = vis_char(o);
            op.is_static = o.value("static", false);
            op.is_abstract = o.value("abstract", false);
            for (const auto& p : o.value("parameters", Json::array())) op.parameters.push_back({p.value("name", std::string()), p.value("type", std::string())});
            if (!op.name.empty()) c.operations.push_back(std::move(op));
        }
        m.classes.push_back(std::move(c));
    }
    for (const auto& rj : j.value("relations", Json::array())) {
        Relation r{rj.value("from", std::string()), rj.value("to", std::string()), rj.value("kind", std::string("association")),
                   rj.value("label", std::string()), rj.value("multiplicity", std::string())};
        if (!r.from.empty() && !r.to.empty()) m.relations.push_back(std::move(r));
    }
    return m;
}

// ── Analyse lexicale ────────────────────────────────────────────────────

namespace {

enum class K { Ident, Sym, Str, Num, Annot };

struct Tok {
    K kind;
    std::string text;
    std::size_t off = 0;
    int line = 0;
};

bool ident_start(unsigned char c) { return std::isalpha(c) || c == '_' || c == '$' || c >= 0x80; }
bool ident_char(unsigned char c) { return ident_start(c) || std::isdigit(c); }

std::vector<Tok> lex(std::string_view s, bool kotlin) {
    std::vector<Tok> out;
    std::size_t i = 0;
    int line = 1;
    const std::size_t n = s.size();
    auto at = [&](std::size_t k) -> char { return k < n ? s[k] : '\0'; };
    while (i < n) {
        const char c = s[i];
        if (c == '\n') {
            ++line;
            ++i;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }
        if (c == '/' && at(i + 1) == '/') {
            while (i < n && s[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && at(i + 1) == '*') {
            i += 2;
            while (i < n && !(s[i] == '*' && at(i + 1) == '/')) {
                if (s[i] == '\n') ++line;
                ++i;
            }
            i += 2;
            continue;
        }
        const std::size_t start = i;
        const int start_line = line;
        if (c == '"' && at(i + 1) == '"' && at(i + 2) == '"') {
            i += 3;
            while (i < n && !(s[i] == '"' && at(i + 1) == '"' && at(i + 2) == '"')) {
                if (s[i] == '\n') ++line;
                ++i;
            }
            i += 3;
            while (i < n && s[i] == '"') ++i;
            out.push_back({K::Str, "\"\"", start, start_line});
            continue;
        }
        if (c == '"' || c == '\'') {
            ++i;
            int template_depth = 0;
            while (i < n) {
                if (s[i] == '\\') {
                    i += 2;
                    continue;
                }
                if (kotlin && c == '"' && s[i] == '$' && at(i + 1) == '{') {
                    ++template_depth;
                    i += 2;
                    continue;
                }
                if (template_depth > 0) {
                    if (s[i] == '{') ++template_depth;
                    if (s[i] == '}') --template_depth;
                    ++i;
                    continue;
                }
                if (s[i] == c || s[i] == '\n') break;
                ++i;
            }
            ++i;
            out.push_back({K::Str, "\"\"", start, start_line});
            continue;
        }
        if (kotlin && c == '`') {
            ++i;
            while (i < n && s[i] != '`' && s[i] != '\n') ++i;
            out.push_back({K::Ident, std::string(s.substr(start + 1, i - start - 1)), start, start_line});
            ++i;
            continue;
        }
        if (c == '@' && ident_start(static_cast<unsigned char>(at(i + 1)))) {
            ++i;
            while (i < n && (ident_char(static_cast<unsigned char>(s[i])) || s[i] == '.' || s[i] == ':')) ++i;
            std::string name(s.substr(start + 1, i - start - 1));
            out.push_back({K::Annot, name, start, start_line});
            // Arguments de l'annotation : ignores (sauf @interface).
            std::size_t k = i;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) ++k;
            if (name != "interface" && k < n && s[k] == '(') {
                int depth = 0;
                i = k;
                while (i < n) {
                    if (s[i] == '\n') ++line;
                    if (s[i] == '"') {
                        ++i;
                        while (i < n && s[i] != '"') i += s[i] == '\\' ? 2 : 1;
                    } else if (s[i] == '(') {
                        ++depth;
                    } else if (s[i] == ')' && --depth == 0) {
                        ++i;
                        break;
                    }
                    ++i;
                }
            }
            continue;
        }
        if (ident_start(static_cast<unsigned char>(c))) {
            while (i < n && ident_char(static_cast<unsigned char>(s[i]))) ++i;
            out.push_back({K::Ident, std::string(s.substr(start, i - start)), start, start_line});
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c))) {
            while (i < n && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '.' || s[i] == '_')) ++i;
            out.push_back({K::Num, std::string(s.substr(start, i - start)), start, start_line});
            continue;
        }
        // Symboles de deux caracteres utiles.
        if ((c == '-' && at(i + 1) == '>') || (c == ':' && at(i + 1) == ':') || (c == '?' && (at(i + 1) == '.' || at(i + 1) == ':'))) {
            out.push_back({K::Sym, std::string(s.substr(i, 2)), start, start_line});
            i += 2;
            continue;
        }
        out.push_back({K::Sym, std::string(1, c), start, start_line});
        ++i;
    }
    return out;
}

bool is(const std::vector<Tok>& t, std::size_t i, std::string_view text) { return i < t.size() && t[i].text == text && t[i].kind != K::Str; }

// Indice de la fermante qui correspond a l'ouvrante t[i] ({, (, [ ou <).
std::size_t match(const std::vector<Tok>& t, std::size_t i) {
    const std::string open = t[i].text;
    const std::string close = open == "{" ? "}" : open == "(" ? ")" : open == "[" ? "]" : ">";
    int depth = 0;
    for (std::size_t k = i; k < t.size(); ++k) {
        if (t[k].kind != K::Sym) continue;
        if (t[k].text == open) ++depth;
        if (t[k].text == close && --depth == 0) return k;
        // Un < non ferme (comparaison) : abandon sur ; { ou ).
        if (open == "<" && (t[k].text == ";" || t[k].text == "{" || t[k].text == ")" || t[k].text == "=")) return i;
    }
    return t.size() - 1;
}

// Texte d'un type a partir de ses jetons [b, e).
std::string join(const std::vector<Tok>& t, std::size_t b, std::size_t e) {
    std::string out;
    for (std::size_t k = b; k < e && k < t.size(); ++k) {
        if (t[k].kind == K::Annot) continue;
        const std::string& x = t[k].text;
        if (x == "final") continue;
        if (!out.empty() && (t[k].kind == K::Ident) && (std::isalnum(static_cast<unsigned char>(out.back())) || out.back() == '_')) out += ' ';
        out += x;
        if (x == ",") out += ' ';
    }
    return out;
}

// Decoupe [b, e) aux virgules de profondeur 0.
std::vector<std::pair<std::size_t, std::size_t>> split_commas(const std::vector<Tok>& t, std::size_t b, std::size_t e) {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    int depth = 0;
    std::size_t start = b;
    for (std::size_t k = b; k < e; ++k) {
        const auto& x = t[k].text;
        if (t[k].kind == K::Sym) {
            if (x == "(" || x == "<" || x == "[" || x == "{") ++depth;
            if (x == ")" || x == ">" || x == "]" || x == "}") --depth;
            if (x == "," && depth == 0) {
                out.emplace_back(start, k);
                start = k + 1;
            }
        }
    }
    if (start < e) out.emplace_back(start, e);
    return out;
}

// Nom d'un type sans arguments generiques ni package : « java.util.List<X> » -> « List ».
std::string base_name(std::string_view type) {
    auto lt = type.find('<');
    std::string_view s = type.substr(0, lt);
    while (!s.empty() && (s.back() == ' ' || s.back() == '?' || s.back() == ']' || s.back() == '[')) s.remove_suffix(1);
    auto dot = s.rfind('.');
    if (dot != std::string_view::npos) s = s.substr(dot + 1);
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    return std::string(s);
}

std::string package_of(const std::vector<Tok>& t) {
    for (std::size_t k = 0; k < t.size(); ++k) {
        if (is(t, k, "package")) {
            std::string p;
            for (std::size_t j = k + 1; j < t.size() && (t[j].kind == K::Ident || t[j].text == "."); ++j) {
                if (j > k + 1 && t[j].kind == K::Ident && t[j - 1].kind == K::Ident && t[j].line != t[j - 1].line) break;
                p += t[j].text;
            }
            return p;
        }
        if (t[k].kind == K::Ident && (t[k].text == "class" || t[k].text == "import")) break;
    }
    return {};
}

// ── Java ──

const std::set<std::string> kJavaModifiers{"public",   "private",      "protected", "static", "final",     "abstract", "native",
                                           "synchronized", "transient", "volatile", "strictfp", "default", "sealed", "non"};

struct JavaParser {
    const std::vector<Tok>& t;
    std::string pkg;
    std::vector<Class>& out;

    bool type_keyword(std::size_t i) const {
        return i < t.size() && ((t[i].kind == K::Ident && (t[i].text == "class" || t[i].text == "interface" || t[i].text == "enum" ||
                                                           t[i].text == "record")) ||
                                (t[i].kind == K::Annot && t[i].text == "interface"));
    }

    // Declaration de type en t[i] (mot-cle) ; renvoie l'indice apres son corps.
    std::size_t parse_type(std::size_t i, const std::vector<std::string>& mods, const std::string& outer) {
        Class c;
        c.package = pkg;
        c.language = Language::Java;
        const std::string kw = t[i].text;
        c.kind = t[i].kind == K::Annot ? "annotation" : kw;
        if (kw == "class" && std::find(mods.begin(), mods.end(), "abstract") != mods.end()) c.kind = "abstract";
        std::size_t k = i + 1;
        if (k >= t.size() || t[k].kind != K::Ident) return k;
        c.name = outer.empty() ? t[k].text : outer + "." + t[k].text;
        ++k;
        c.decl_offset = t[i].off;
        if (is(t, k, "<")) k = match(t, k) + 1;
        if (kw == "record" && is(t, k, "(")) {
            c.primary_constructor = true;
            const std::size_t close = match(t, k);
            for (auto [b, e] : split_commas(t, k + 1, close)) {
                if (e > b && t[e - 1].kind == K::Ident) c.attributes.push_back({t[e - 1].text, join(t, b, e - 1), '-', false, true, true});
            }
            k = close + 1;
        }
        std::vector<std::string>* target = nullptr;
        std::size_t list_start = k;
        auto flush = [&](std::size_t end) {
            if (!target) return;
            for (auto [b, e] : split_commas(t, list_start, end)) {
                const auto name = join(t, b, e);
                if (!name.empty()) target->push_back(name);
            }
        };
        while (k < t.size() && !is(t, k, "{") && !is(t, k, ";")) {
            if (is(t, k, "extends") || is(t, k, "implements") || is(t, k, "permits")) {
                flush(k);
                target = t[k].text == "extends" ? (kw == "interface" ? &c.extends : &c.extends)
                         : t[k].text == "implements" ? &c.implements
                                                     : nullptr;
                list_start = k + 1;
            }
            if (is(t, k, "<")) {
                k = match(t, k) + 1;
                continue;
            }
            ++k;
        }
        flush(k);
        if (k >= t.size() || !is(t, k, "{")) return k;
        const std::size_t close = match(t, k);
        c.body_open = t[k].off;
        c.body_close = close < t.size() ? t[close].off : std::string::npos;
        parse_members(c, k + 1, close);
        out.push_back(std::move(c));
        return close + 1;
    }

    static char visibility(const std::vector<std::string>& mods, char fallback) {
        for (const auto& m : mods) {
            if (m == "public") return '+';
            if (m == "private") return '-';
            if (m == "protected") return '#';
        }
        return fallback;
    }

    void parse_members(Class& c, std::size_t b, std::size_t e) {
        std::size_t i = b;
        const bool iface = c.kind == "interface" || c.kind == "annotation";
        const char default_vis = iface ? '+' : '~';
        const std::string simple = c.name.substr(c.name.rfind('.') == std::string::npos ? 0 : c.name.rfind('.') + 1);
        if (c.kind == "enum") {
            while (i < e && !is(t, i, ";") && !is(t, i, "}")) {
                if (t[i].kind == K::Ident) {
                    c.literals.push_back(t[i].text);
                    ++i;
                    if (is(t, i, "(")) i = match(t, i) + 1;
                    if (is(t, i, "{")) i = match(t, i) + 1;
                } else if (t[i].kind == K::Annot || is(t, i, ",")) {
                    ++i;
                } else {
                    break;
                }
            }
            if (is(t, i, ";")) ++i;
        }
        while (i < e) {
            std::vector<std::string> mods;
            while (i < e && (t[i].kind == K::Annot ? t[i].text != "interface" : kJavaModifiers.contains(t[i].text) && t[i].kind == K::Ident)) {
                if (t[i].kind == K::Ident) mods.push_back(t[i].text);
                // non-sealed
                if (t[i].text == "non" && is(t, i + 1, "-")) i += 2;
                ++i;
            }
            if (i >= e) break;
            if (type_keyword(i)) {
                i = parse_type(i, mods, c.name);
                continue;
            }
            if (is(t, i, "{")) {  // bloc d'initialisation
                i = match(t, i) + 1;
                continue;
            }
            if (is(t, i, ";")) {
                ++i;
                continue;
            }
            const bool is_static = std::find(mods.begin(), mods.end(), "static") != mods.end();
            // Parametres de type d'une methode generique.
            std::size_t start = i;
            if (is(t, i, "<")) {
                i = match(t, i) + 1;
                start = i;
            }
            // Fin du membre : ( d'une methode, ou = ; , d'un champ.
            std::size_t k = i;
            int angle = 0;
            while (k < e) {
                if (is(t, k, "<")) ++angle;
                if (is(t, k, ">")) --angle;
                if (angle <= 0 && (is(t, k, "(") || is(t, k, "=") || is(t, k, ";") || is(t, k, ",") || is(t, k, "{"))) break;
                ++k;
            }
            if (k >= e) break;
            if (is(t, k, "(") && k > start && t[k - 1].kind == K::Ident) {
                Operation op;
                op.name = t[k - 1].text;
                op.return_type = (op.name == simple && k - 1 == start) ? std::string() : join(t, start, k - 1);
                op.visibility = visibility(mods, default_vis);
                op.is_static = is_static;
                const std::size_t close = match(t, k);
                for (auto [pb, pe] : split_commas(t, k + 1, close)) {
                    if (pe > pb && t[pe - 1].kind == K::Ident) op.parameters.push_back({t[pe - 1].text, join(t, pb, pe - 1)});
                }
                std::size_t j = close + 1;
                while (j < e && !is(t, j, "{") && !is(t, j, ";")) ++j;
                op.is_abstract = std::find(mods.begin(), mods.end(), "abstract") != mods.end() ||
                                 (iface && is(t, j, ";") && !is_static && std::find(mods.begin(), mods.end(), "default") == mods.end());
                if (c.kind != "record" || !op.return_type.empty() || op.name != simple) c.operations.push_back(std::move(op));
                i = is(t, j, "{") ? match(t, j) + 1 : j + 1;
                continue;
            }
            // Champ(s) : Type a = …, b;
            if (k > start && t[k - 1].kind == K::Ident) {
                const std::string type = join(t, start, k - 1);
                auto add = [&](const std::string& name) {
                    if (iface) {
                        c.attributes.push_back({name, type, '+', true, true});
                    } else {
                        c.attributes.push_back({name, type, visibility(mods, default_vis), is_static,
                                                std::find(mods.begin(), mods.end(), "final") != mods.end()});
                    }
                };
                add(t[k - 1].text);
                // Initialiseur et declarateurs suivants.
                std::size_t j = k;
                while (j < e && !is(t, j, ";")) {
                    if (is(t, j, "(") || is(t, j, "{") || is(t, j, "[")) {
                        j = match(t, j) + 1;
                        continue;
                    }
                    if (is(t, j, ",") && j + 1 < e && t[j + 1].kind == K::Ident && (is(t, j + 2, "=") || is(t, j + 2, ";") || is(t, j + 2, ","))) {
                        add(t[j + 1].text);
                    }
                    ++j;
                }
                i = j + 1;
                continue;
            }
            // Inconnu : passe a la suite.
            i = is(t, k, "{") ? match(t, k) + 1 : k + 1;
        }
    }

    void run() {
        std::size_t i = 0;
        std::vector<std::string> mods;
        while (i < t.size()) {
            if (type_keyword(i)) {
                i = parse_type(i, mods, "");
                mods.clear();
                continue;
            }
            if (t[i].kind == K::Ident && kJavaModifiers.contains(t[i].text)) {
                mods.push_back(t[i].text);
            } else if (t[i].kind != K::Annot) {
                mods.clear();
            }
            ++i;
        }
    }
};

// ── Kotlin ──

const std::set<std::string> kKotlinModifiers{"public",   "private",  "protected", "internal",  "open",     "abstract",  "final",
                                             "sealed",   "data",     "enum",      "annotation", "inner",   "value",     "companion",
                                             "override", "suspend",  "lateinit",  "const",     "inline",   "operator",  "infix",
                                             "external", "tailrec",  "expect",    "actual",    "vararg",   "noinline",  "crossinline",
                                             "reified",  "fun"};

struct KotlinParser {
    const std::vector<Tok>& t;
    std::string pkg;
    std::vector<Class>& out;

    static char visibility(const std::vector<std::string>& mods) {
        for (const auto& m : mods) {
            if (m == "private") return '-';
            if (m == "protected") return '#';
            if (m == "internal") return '~';
        }
        return '+';
    }

    static bool has(const std::vector<std::string>& mods, std::string_view m) { return std::find(mods.begin(), mods.end(), m) != mods.end(); }

    // Fin d'une expression ou d'une declaration sur une ligne : jusqu'au
    // premier jeton d'une ligne suivante a profondeur 0 (sauf suite d'appel).
    std::size_t skip_line(std::size_t i, std::size_t e) const {
        if (i >= e) return e;
        int line = t[i].line;
        while (i < e) {
            if (is(t, i, "(") || is(t, i, "[") || is(t, i, "{")) {
                const auto close = match(t, i);
                line = t[close].line;
                i = close + 1;
                continue;
            }
            if (is(t, i, "}")) return i;
            if (t[i].line > line) {
                const auto& x = t[i].text;
                const bool continuation = t[i].kind == K::Sym && (x == "." || x == "?." || x == "?:" || x == "+" || x == "-" ||
                                                                  x == "*" || x == "&" || x == "|" || x == "=" || x == ":");
                const bool previous_open = t[i - 1].kind == K::Sym && (t[i - 1].text == "=" || t[i - 1].text == "," ||
                                                                       t[i - 1].text == "." || t[i - 1].text == "->");
                if (!continuation && !previous_open) return i;
                line = t[i].line;
            }
            if (is(t, i, ";")) return i + 1;
            ++i;
        }
        return e;
    }

    // Type apres « : » : jusqu'a = { ou fin de ligne, a profondeur 0.
    std::size_t type_end(std::size_t i, std::size_t e) const {
        if (i >= e) return e;
        const int line = t[i].line;
        while (i < e && t[i].line == line) {
            if (is(t, i, "<") || is(t, i, "(")) {
                i = match(t, i) + 1;
                continue;
            }
            if (is(t, i, "=") || is(t, i, "{") || is(t, i, "by") || is(t, i, ",") || is(t, i, ")") || is(t, i, ";") ||
                is(t, i, "get") || is(t, i, "set") || is(t, i, "where")) {
                break;
            }
            ++i;
        }
        return i;
    }

    std::size_t parse_type(std::size_t i, const std::vector<std::string>& mods, const std::string& outer, Class* owner) {
        const std::string kw = t[i].text;  // class, interface, object
        Class c;
        c.package = pkg;
        c.language = Language::Kotlin;
        c.kind = kw == "interface" ? "interface" : kw == "object" ? "object" : "class";
        if (has(mods, "enum")) c.kind = "enum";
        if (has(mods, "data")) c.kind = "data";
        if (has(mods, "abstract") || has(mods, "sealed")) c.kind = "abstract";
        if (has(mods, "annotation")) c.kind = "annotation";
        std::size_t k = i + 1;
        const bool companion = has(mods, "companion");
        std::string name = "Companion";
        if (k < t.size() && t[k].kind == K::Ident && t[k].line == t[i].line && !is(t, k, "constructor")) {
            name = t[k].text;
            ++k;
        } else if (!companion) {
            return k;  // expression object : ignoree
        }
        c.name = outer.empty() ? name : outer + "." + name;
        c.decl_offset = t[i].off;
        if (is(t, k, "<")) k = match(t, k) + 1;
        // Modificateurs du constructeur principal, sur la ligne de la declaration.
        const int decl_line = t[i].line;
        while (k < t.size() && t[k].line == decl_line &&
               ((t[k].kind == K::Ident && (kKotlinModifiers.contains(t[k].text) || t[k].text == "constructor")) || t[k].kind == K::Annot)) {
            ++k;
        }
        if (is(t, k, "constructor")) ++k;
        if (is(t, k, "(") && t[k].line == t[i].line) {
            c.primary_constructor = true;
            const std::size_t close = match(t, k);
            for (auto [pb, pe] : split_commas(t, k + 1, close)) {
                std::vector<std::string> pmods;
                std::size_t j = pb;
                while (j < pe && (t[j].kind == K::Annot || (t[j].kind == K::Ident && kKotlinModifiers.contains(t[j].text)))) {
                    if (t[j].kind == K::Ident) pmods.push_back(t[j].text);
                    ++j;
                }
                if (!is(t, j, "val") && !is(t, j, "var")) continue;
                const bool is_val = t[j].text == "val";
                ++j;
                if (j >= pe || t[j].kind != K::Ident) continue;
                Attribute a{t[j].text, "", visibility(pmods), false, is_val, true};
                if (is(t, j + 1, ":")) a.type = join(t, j + 2, type_end(j + 2, pe));
                c.attributes.push_back(std::move(a));
            }
            k = close + 1;
        }
        if (is(t, k, ":")) {
            const std::size_t start = k + 1;
            std::size_t j = start;
            int line = t[k].line;
            while (j < t.size() && !is(t, j, "{") && !is(t, j, "where")) {
                if (t[j].line > line && !is(t, j - 1, ",") && !is(t, j, ",")) break;
                line = t[j].line;
                if (is(t, j, "(") || is(t, j, "<")) {
                    j = match(t, j) + 1;
                    continue;
                }
                ++j;
            }
            for (auto [b, e] : split_commas(t, start, j)) {
                // Super(args) : classe parente ; sinon interface (ou parent
                // d'une interface).
                bool call = false;
                std::size_t te = e;
                for (std::size_t x = b; x < e; ++x) {
                    if (is(t, x, "(")) {
                        call = true;
                        te = x;
                        break;
                    }
                    if (is(t, x, "by")) {
                        te = x;
                        break;
                    }
                }
                const auto type = join(t, b, te);
                if (type.empty()) continue;
                if (call || c.kind == "interface") {
                    c.extends.push_back(type);
                } else {
                    c.implements.push_back(type);
                }
            }
            k = j;
        }
        while (is(t, k, "where")) k = skip_line(k, t.size());
        std::size_t next = k;
        if (k > 0 && k - 1 < t.size()) c.header_end = t[k - 1].off + t[k - 1].text.size();
        if (is(t, k, "{")) {
            const std::size_t close = match(t, k);
            c.body_open = t[k].off;
            c.body_close = close < t.size() ? t[close].off : std::string::npos;
            if (companion && owner) {
                parse_members(*owner, k + 1, close, true);
                return close + 1;
            }
            parse_members(c, k + 1, close, false);
            next = close + 1;
        }
        if (companion && owner) return next;
        out.push_back(std::move(c));
        return next;
    }

    void parse_members(Class& c, std::size_t b, std::size_t e, bool is_static) {
        std::size_t i = b;
        if (c.kind == "enum") {
            while (i < e && t[i].kind == K::Ident && !kKotlinModifiers.contains(t[i].text) && t[i].text != "val" && t[i].text != "var" &&
                   t[i].text != "init" && t[i].text != "class" && t[i].text != "object") {
                c.literals.push_back(t[i].text);
                ++i;
                if (is(t, i, "(")) i = match(t, i) + 1;
                if (is(t, i, "{")) i = match(t, i) + 1;
                if (is(t, i, ",")) ++i;
                while (i < e && t[i].kind == K::Annot) ++i;
            }
            if (is(t, i, ";")) ++i;
        }
        while (i < e) {
            std::vector<std::string> mods;
            while (i < e && (t[i].kind == K::Annot || (t[i].kind == K::Ident && kKotlinModifiers.contains(t[i].text) &&
                                                       !(t[i].text == "fun" && !is(t, i + 1, "interface"))))) {
                if (t[i].kind == K::Ident) mods.push_back(t[i].text);
                ++i;
            }
            if (i >= e) break;
            const std::string& x = t[i].text;
            if (t[i].kind == K::Ident && (x == "class" || x == "interface" || x == "object")) {
                i = parse_type(i, mods, c.name, &c);
                continue;
            }
            if (t[i].kind == K::Ident && (x == "val" || x == "var")) {
                std::size_t k = i + 1;
                if (is(t, k, "<")) k = match(t, k) + 1;
                // Propriete d'extension « Type.nom » : ignoree.
                if (k < e && t[k].kind == K::Ident && !is(t, k + 1, ".")) {
                    Attribute a{t[k].text, "", visibility(mods), is_static, x == "val"};
                    if (has(mods, "const")) a.is_static = true;
                    if (is(t, k + 1, ":")) a.type = join(t, k + 2, type_end(k + 2, e));
                    c.attributes.push_back(std::move(a));
                }
                i = skip_line(k, e);
                // Accesseurs get()/set() sur les lignes suivantes.
                while (i < e && (is(t, i, "get") || is(t, i, "set") || is(t, i, "private") || is(t, i, "protected"))) i = skip_line(i + 1, e);
                continue;
            }
            if (t[i].kind == K::Ident && x == "fun") {
                std::size_t k = i + 1;
                if (is(t, k, "<")) k = match(t, k) + 1;
                std::size_t p = k;
                while (p < e && !is(t, p, "(")) ++p;
                if (p >= e) break;
                const bool extension = p > k + 1;  // Receveur.nom
                Operation op;
                op.name = p > k ? t[p - 1].text : std::string();
                op.visibility = visibility(mods);
                op.is_static = is_static;
                op.is_abstract = has(mods, "abstract");
                const std::size_t close = match(t, p);
                for (auto [pb, pe] : split_commas(t, p + 1, close)) {
                    std::size_t j = pb;
                    while (j < pe && (t[j].kind == K::Annot || (t[j].kind == K::Ident && kKotlinModifiers.contains(t[j].text)))) ++j;
                    if (j < pe && t[j].kind == K::Ident) {
                        std::size_t te = pe;
                        for (std::size_t z = j; z < pe; ++z) {
                            if (is(t, z, "=")) {
                                te = z;
                                break;
                            }
                        }
                        op.parameters.push_back({t[j].text, is(t, j + 1, ":") ? join(t, j + 2, te) : std::string()});
                    }
                }
                std::size_t j = close + 1;
                if (is(t, j, ":")) {
                    const std::size_t te = type_end(j + 1, e);
                    op.return_type = join(t, j + 1, te);
                    j = te;
                }
                if (c.kind == "interface" && !is(t, j, "{") && !is(t, j, "=")) op.is_abstract = true;
                if (!extension && !op.name.empty()) c.operations.push_back(std::move(op));
                if (is(t, j, "{")) {
                    i = match(t, j) + 1;
                } else if (is(t, j, "=")) {
                    i = skip_line(j + 1, e);
                } else {
                    i = j;
                }
                continue;
            }
            if (t[i].kind == K::Ident && (x == "init" || x == "constructor")) {
                std::size_t k = i + 1;
                if (is(t, k, "(")) k = match(t, k) + 1;
                while (k < e && !is(t, k, "{") && t[k].line == t[i].line) ++k;
                i = is(t, k, "{") ? match(t, k) + 1 : k;
                continue;
            }
            if (is(t, i, "{") || is(t, i, "(")) {
                i = match(t, i) + 1;
                continue;
            }
            ++i;
        }
    }

    void run() {
        std::size_t i = 0;
        std::vector<std::string> mods;
        while (i < t.size()) {
            const auto& x = t[i].text;
            if (t[i].kind == K::Ident && (x == "class" || x == "interface" || x == "object")) {
                i = parse_type(i, mods, "", nullptr);
                mods.clear();
                continue;
            }
            if (t[i].kind == K::Ident && kKotlinModifiers.contains(x) && !(x == "fun" && !is(t, i + 1, "interface"))) {
                mods.push_back(x);
                ++i;
                continue;
            }
            if (t[i].kind == K::Ident && x == "fun") {
                // Fonction de premier niveau : corps ignore.
                std::size_t k = i + 1;
                while (k < t.size() && !is(t, k, "(")) ++k;
                if (k < t.size()) k = match(t, k) + 1;
                while (k < t.size() && !is(t, k, "{") && !is(t, k, "=") && t[k].line == t[k - 1].line) ++k;
                i = is(t, k, "{") ? match(t, k) + 1 : k + 1;
                mods.clear();
                continue;
            }
            if (t[i].kind != K::Annot) mods.clear();
            ++i;
        }
    }
};

}  // namespace

std::vector<Class> parse_java(std::string_view source) {
    const auto toks = lex(source, false);
    std::vector<Class> out;
    if (toks.empty()) return out;
    JavaParser p{toks, package_of(toks), out};
    p.run();
    return out;
}

std::vector<Class> parse_kotlin(std::string_view source) {
    const auto toks = lex(source, true);
    std::vector<Class> out;
    if (toks.empty()) return out;
    KotlinParser p{toks, package_of(toks), out};
    p.run();
    return out;
}

// ── Relations et disposition ────────────────────────────────────────────

namespace {

const std::set<std::string> kCollections{"List",     "Set",       "Collection", "Iterable",  "ArrayList", "LinkedList", "HashSet",
                                         "TreeSet",  "SortedSet", "Queue",      "Deque",     "ArrayDeque", "MutableList", "MutableSet",
                                         "MutableCollection", "Array", "Sequence", "Stream",  "Optional", "Map", "HashMap", "TreeMap",
                                         "MutableMap", "LinkedHashMap", "LinkedHashSet", "CopyOnWriteArrayList"};

std::vector<std::string> identifiers(std::string_view type) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : type) {
        if (ident_char(static_cast<unsigned char>(ch)) || ch == '.') {
            cur += ch;
        } else {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(cur);
    for (auto& s : out) s = base_name(s);
    return out;
}

bool is_many(std::string_view type) {
    if (type.find("[]") != std::string_view::npos) return true;
    const auto ids = identifiers(type);
    return !ids.empty() && kCollections.contains(ids.front()) && ids.front() != "Optional";
}

}  // namespace

void infer_relations(Model& m) {
    // Retire ce qui se deduit du code : heritages et associations nommees
    // d'apres un attribut de la classe source.
    std::vector<Relation> kept;
    for (auto& r : m.relations) {
        if (r.kind == "extends" || r.kind == "implements") continue;
        const Class* from = m.find(r.from);
        const bool from_attribute = from && !r.label.empty() &&
                                    std::any_of(from->attributes.begin(), from->attributes.end(), [&](const Attribute& a) { return a.name == r.label; });
        if (r.kind == "association" && from_attribute) continue;
        kept.push_back(r);
    }
    m.relations = std::move(kept);
    for (const auto& c : m.classes) {
        for (const auto& [list, kind] : {std::pair{&c.extends, "extends"}, std::pair{&c.implements, "implements"}}) {
            for (const auto& s : *list) {
                const Class* target = m.find(base_name(s));
                if (!target) continue;
                // Une classe qui « implemente » une classe (Kotlin, heuristique) l'etend.
                std::string k = kind;
                if (k == "implements" && target->kind != "interface") k = "extends";
                if (k == "extends" && target->kind == "interface" && c.kind != "interface") k = "implements";
                m.relations.push_back({c.qualified(), target->qualified(), k, "", ""});
            }
        }
        for (const auto& a : c.attributes) {
            const auto ids = identifiers(a.type);
            const bool many = is_many(a.type);
            for (const auto& id : ids) {
                if (kCollections.contains(id)) continue;
                const Class* target = m.find(id);
                if (!target) continue;
                const bool optional = !a.type.empty() && a.type.back() == '?';
                m.relations.push_back({c.qualified(), target->qualified(), "association", a.name, many ? "0..*" : optional ? "0..1" : "1"});
                break;
            }
        }
    }
}

void layout(Model& m) {
    const std::size_t n = m.classes.size();
    if (n == 0) return;
    // Parents d'abord (profondeur d'heritage croissante), puis par package.
    std::map<std::string, int> depth;
    std::function<int(const Class&, int)> depth_of = [&](const Class& c, int guard) -> int {
        if (guard > 16) return 0;
        if (auto it = depth.find(c.qualified()); it != depth.end()) return it->second;
        int d = 0;
        for (const auto& r : m.relations) {
            if (r.from == c.qualified() && (r.kind == "extends" || r.kind == "implements")) {
                if (const Class* p = m.find(r.to)) d = std::max(d, depth_of(*p, guard + 1) + 1);
            }
        }
        depth[c.qualified()] = d;
        return d;
    };
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < n; ++i) {
        if (m.classes[i].x == 0 && m.classes[i].y == 0) order.push_back(i);
    }
    if (order.empty()) return;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto da = depth_of(m.classes[a], 0), db = depth_of(m.classes[b], 0);
        if (da != db) return da < db;
        return m.classes[a].qualified() < m.classes[b].qualified();
    });
    double y0 = 40;
    for (const auto& c : m.classes) {
        if (c.x != 0 || c.y != 0) y0 = std::max(y0, c.y + 60 + 18.0 * static_cast<double>(c.attributes.size() + c.operations.size()) + 60);
    }
    const std::size_t cols = std::clamp<std::size_t>(static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(order.size())))), 1, 5);
    double y = y0;
    for (std::size_t row = 0; row * cols < order.size(); ++row) {
        double row_height = 0;
        for (std::size_t col = 0; col < cols && row * cols + col < order.size(); ++col) {
            auto& c = m.classes[order[row * cols + col]];
            c.x = 40 + static_cast<double>(col) * 280;
            c.y = y;
            const double h = 56 + 18.0 * static_cast<double>(c.attributes.size() + c.operations.size() + c.literals.size());
            row_height = std::max(row_height, h);
        }
        y += row_height + 70;
    }
}

Model extract(const fs::path& dir, const fs::path& workspace, std::size_t max_files) {
    Model m;
    static const std::set<std::string> skip{"build", "target", "out", "bin", ".git", ".gradle", ".idea", "node_modules", ".europaide"};
    std::error_code ec;
    std::size_t files = 0;
    std::vector<fs::path> paths;
    auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto name = path_to_utf8(it->path().filename());
        if (it->is_directory(ec)) {
            if (skip.contains(name)) it.disable_recursion_pending();
            continue;
        }
        const auto ext = path_to_utf8(it->path().extension());
        if (ext != ".java" && ext != ".kt") continue;
        if (name == "module-info.java" || name == "package-info.java") continue;
        paths.push_back(it->path());
        if (++files >= max_files) break;
    }
    std::sort(paths.begin(), paths.end());
    for (const auto& p : paths) {
        std::ifstream in(p, std::ios::binary);
        std::ostringstream s;
        s << in.rdbuf();
        const bool kotlin = path_to_utf8(p.extension()) == ".kt";
        auto classes = kotlin ? parse_kotlin(s.str()) : parse_java(s.str());
        std::error_code rec;
        auto rel = fs::relative(p, workspace, rec);
        for (auto& c : classes) {
            c.file = generic_utf8((rec ? p : rel));
            m.classes.push_back(std::move(c));
        }
    }
    infer_relations(m);
    layout(m);
    return m;
}

// ── Generation ─────────────────────────────────────────────────────────

namespace {

std::string java_vis(char v) {
    switch (v) {
        case '+': return "public ";
        case '-': return "private ";
        case '#': return "protected ";
        default: return "";
    }
}

std::string kotlin_vis(char v) {
    switch (v) {
        case '-': return "private ";
        case '#': return "protected ";
        case '~': return "internal ";
        default: return "";
    }
}

std::string java_default(std::string_view type) {
    if (type == "boolean") return "false";
    if (type == "char") return "'\\0'";
    if (type == "int" || type == "long" || type == "short" || type == "byte" || type == "float" || type == "double") return "0";
    return "null";
}

std::string simple(std::string_view q) {
    auto d = q.rfind('.');
    return std::string(d == std::string_view::npos ? q : q.substr(d + 1));
}

// Type d'un attribut deduit d'une association dessinee (role sans attribut).
std::string association_type(const Relation& r, const Class& target, Language lang) {
    const bool many = r.multiplicity.find('*') != std::string::npos || (r.multiplicity.find("..") != std::string::npos &&
                                                                         r.multiplicity.back() != '1');
    if (many) return lang == Language::Kotlin ? "MutableList<" + target.name + ">" : "List<" + target.name + ">";
    if (r.multiplicity == "0..1" && lang == Language::Kotlin) return target.name + "?";
    return target.name;
}

std::string role_name(const Relation& r, const Class& target) {
    if (!r.label.empty()) return r.label;
    std::string n = target.name;
    if (!n.empty()) n[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(n[0])));
    if (r.multiplicity.find('*') != std::string::npos) n += "s";
    return n;
}

// Attributs du modele, plus ceux des associations dessinees sans attribut.
std::vector<Attribute> effective_attributes(const Class& c, const Model& m) {
    std::vector<Attribute> out = c.attributes;
    for (const auto& r : m.relations) {
        if (r.from != c.qualified() || (r.kind != "association" && r.kind != "aggregation" && r.kind != "composition")) continue;
        const Class* target = m.find(r.to);
        if (!target) continue;
        const auto name = role_name(r, *target);
        if (std::any_of(out.begin(), out.end(), [&](const Attribute& a) { return a.name == name; })) continue;
        out.push_back({name, association_type(r, *target, c.language), '-', false, false});
    }
    return out;
}

// Supertypes : ceux de la classe, plus les heritages dessines.
std::pair<std::vector<std::string>, std::vector<std::string>> supertypes(const Class& c, const Model& m) {
    auto ext = c.extends;
    auto impl = c.implements;
    auto has = [](const std::vector<std::string>& v, const std::string& n) {
        return std::any_of(v.begin(), v.end(), [&](const std::string& s) { return base_name(s) == n; });
    };
    for (const auto& r : m.relations) {
        if (r.from != c.qualified()) continue;
        const Class* t = m.find(r.to);
        const std::string n = t ? t->name : simple(r.to);
        if (r.kind == "extends" && !has(ext, n) && !has(impl, n)) ext.push_back(n);
        if (r.kind == "implements" && !has(impl, n) && !has(ext, n)) impl.push_back(n);
    }
    return {ext, impl};
}

// Imports des classes du modele d'un autre package et des collections.
std::vector<std::string> imports_for(const Class& c, const Model& m, const std::vector<Attribute>& attrs,
                                     const std::vector<std::string>& supers) {
    std::set<std::string> out;
    auto consider = [&](std::string_view type) {
        for (const auto& id : identifiers(type)) {
            if (const Class* t = m.find(id); t && !t->package.empty() && t->package != c.package && t->name.find('.') == std::string::npos) {
                out.insert(t->qualified());
            }
            if (c.language == Language::Java) {
                static const std::set<std::string> util{"List", "ArrayList", "Set", "HashSet", "Map", "HashMap", "Collection", "Optional",
                                                        "LinkedList", "Queue", "Deque", "TreeMap", "TreeSet"};
                if (util.contains(id)) out.insert("java.util." + id);
            }
        }
    };
    for (const auto& a : attrs) consider(a.type);
    for (const auto& o : c.operations) {
        consider(o.return_type);
        for (const auto& p : o.parameters) consider(p.type);
    }
    for (const auto& s : supers) consider(s);
    return {out.begin(), out.end()};
}

std::string java_member_text(const Class& c, const Attribute& a, const std::string& indent) {
    if (c.kind == "interface") return indent + a.type + " " + a.name + " = " + java_default(a.type) + ";\n";
    std::string mods = java_vis(a.visibility) + (a.is_static ? "static " : "") + (a.is_final ? "final " : "");
    std::string init;
    if (a.is_final) init = " = " + java_default(a.type);
    return indent + mods + (a.type.empty() ? "Object" : a.type) + " " + a.name + init + ";\n";
}

std::string java_operation_text(const Class& c, const Operation& o, const std::string& indent) {
    std::string params;
    for (const auto& p : o.parameters) {
        if (!params.empty()) params += ", ";
        params += (p.type.empty() ? "Object" : p.type) + " " + p.name;
    }
    const bool ctor = o.return_type.empty() && o.name == simple(c.name);
    const std::string ret = ctor ? "" : (o.return_type.empty() ? "void " : o.return_type + " ");
    if (c.kind == "interface") {
        if (o.is_static) {
            return indent + "static " + ret + o.name + "(" + params + ") {\n" + indent + "    throw new UnsupportedOperationException(\"À implémenter\");\n" +
                   indent + "}\n";
        }
        return indent + ret + o.name + "(" + params + ");\n";
    }
    std::string mods = java_vis(o.visibility) + (o.is_static ? "static " : "") + (o.is_abstract ? "abstract " : "");
    if (o.is_abstract) return indent + mods + ret + o.name + "(" + params + ");\n";
    std::string body = indent + "    // TODO à implémenter\n";
    if (!ctor && !o.return_type.empty() && o.return_type != "void") body += indent + "    return " + java_default(o.return_type) + ";\n";
    return indent + mods + ret + o.name + "(" + params + ") {\n" + body + indent + "}\n";
}

std::string kotlin_default(std::string_view type, bool mutable_) {
    if (!type.empty() && type.back() == '?') return "null";
    if (type == "Int" || type == "Long" || type == "Short" || type == "Byte") return "0";
    if (type == "Double") return "0.0";
    if (type == "Float") return "0f";
    if (type == "Boolean") return "false";
    if (type == "String") return "\"\"";
    const auto ids = identifiers(type);
    if (!ids.empty()) {
        if (ids.front() == "List" || ids.front() == "MutableList") return mutable_ || ids.front() == "MutableList" ? "mutableListOf()" : "emptyList()";
        if (ids.front() == "Set" || ids.front() == "MutableSet") return ids.front() == "MutableSet" ? "mutableSetOf()" : "emptySet()";
        if (ids.front() == "Map" || ids.front() == "MutableMap") return ids.front() == "MutableMap" ? "mutableMapOf()" : "emptyMap()";
    }
    return {};
}

std::string kotlin_member_text(const Class& c, const Attribute& a, const std::string& indent) {
    const std::string type = a.type.empty() ? "Any?" : a.type;
    const std::string kw = a.is_final ? "val " : "var ";
    if (c.kind == "interface") return indent + kw + a.name + ": " + type + "\n";
    const std::string def = kotlin_default(type, !a.is_final);
    if (def.empty()) {
        if (a.is_final) return indent + kotlin_vis(a.visibility) + "val " + a.name + ": " + type + " get() = TODO(\"À implémenter\")\n";
        return indent + kotlin_vis(a.visibility) + "lateinit var " + a.name + ": " + type + "\n";
    }
    return indent + kotlin_vis(a.visibility) + kw + a.name + ": " + type + " = " + def + "\n";
}

std::string kotlin_operation_text(const Class& c, const Operation& o, const std::string& indent) {
    std::string params;
    for (const auto& p : o.parameters) {
        if (!params.empty()) params += ", ";
        params += p.name + ": " + (p.type.empty() ? "Any?" : p.type);
    }
    const std::string ret = (o.return_type.empty() || o.return_type == "Unit" || o.return_type == "void") ? "" : ": " + o.return_type;
    if (c.kind == "interface" || o.is_abstract) {
        return indent + kotlin_vis(o.visibility) + (o.is_abstract && c.kind != "interface" ? "abstract " : "") + "fun " + o.name + "(" + params + ")" +
               ret + "\n";
    }
    return indent + kotlin_vis(o.visibility) + "fun " + o.name + "(" + params + ")" + ret + " {\n" + indent + "    TODO(\"À implémenter\")\n" +
           indent + "}\n";
}

}  // namespace

std::string class_source(const Class& c, const Model& m) {
    const auto attrs = effective_attributes(c, m);
    const auto [ext, impl] = supertypes(c, m);
    std::vector<std::string> supers = ext;
    supers.insert(supers.end(), impl.begin(), impl.end());
    const auto imports = imports_for(c, m, attrs, supers);
    const std::string name = simple(c.name);
    std::string out;
    const std::string ind = "    ";
    if (c.language == Language::Java) {
        if (!c.package.empty()) out += "package " + c.package + ";\n\n";
        for (const auto& i : imports) out += "import " + i + ";\n";
        if (!imports.empty()) out += "\n";
        std::string kw = c.kind == "interface" ? "interface" : c.kind == "enum" ? "enum" : c.kind == "record" ? "record"
                       : c.kind == "annotation" ? "@interface" : c.kind == "abstract" ? "abstract class" : "class";
        out += "public " + kw + " " + name;
        if (c.kind == "record") {
            std::string comps;
            for (const auto& a : attrs) {
                if (a.is_static) continue;
                if (!comps.empty()) comps += ", ";
                comps += (a.type.empty() ? "Object" : a.type) + " " + a.name;
            }
            out += "(" + comps + ")";
        }
        if (!ext.empty() && c.kind != "record" && c.kind != "enum") {
            out += " extends ";
            for (std::size_t i = 0; i < ext.size(); ++i) out += (i ? ", " : "") + ext[i];
        }
        if (!impl.empty()) {
            out += c.kind == "interface" ? (ext.empty() ? " extends " : ", ") : " implements ";
            for (std::size_t i = 0; i < impl.size(); ++i) out += (i ? ", " : "") + impl[i];
        }
        out += " {\n";
        if (c.kind == "enum") {
            out += ind;
            for (std::size_t i = 0; i < c.literals.size(); ++i) out += (i ? ", " : "") + c.literals[i];
            out += ";\n";
        }
        bool any = false;
        for (const auto& a : attrs) {
            if (c.kind == "record" && !a.is_static) continue;
            if (!any && c.kind == "enum") out += "\n";
            out += java_member_text(c, a, ind);
            any = true;
        }
        for (const auto& o : c.operations) {
            out += "\n" + java_operation_text(c, o, ind);
        }
        out += "}\n";
        return out;
    }
    // Kotlin
    if (!c.package.empty()) out += "package " + c.package + "\n\n";
    for (const auto& i : imports) out += "import " + i + "\n";
    if (!imports.empty()) out += "\n";
    std::string kw = c.kind == "interface" ? "interface" : c.kind == "enum" ? "enum class" : c.kind == "data" || c.kind == "record" ? "data class"
                   : c.kind == "object" ? "object" : c.kind == "annotation" ? "annotation class" : c.kind == "abstract" ? "abstract class" : "class";
    out += kw + " " + name;
    const bool data = c.kind == "data" || c.kind == "record";
    if (data) {
        out += "(\n";
        for (const auto& a : attrs) {
            if (a.is_static) continue;
            out += ind + kotlin_vis(a.visibility) + (a.is_final ? "val " : "var ") + a.name + ": " + (a.type.empty() ? "Any?" : a.type) + ",\n";
        }
        out += ")";
    }
    std::vector<std::string> st;
    for (const auto& e : ext) st.push_back(c.kind == "interface" ? e : e + "()");
    for (const auto& i : impl) st.push_back(i);
    if (!st.empty()) {
        out += " : ";
        for (std::size_t i = 0; i < st.size(); ++i) out += (i ? ", " : "") + st[i];
    }
    std::string body;
    if (c.kind == "enum" && !c.literals.empty()) {
        body += ind;
        for (std::size_t i = 0; i < c.literals.size(); ++i) body += (i ? ", " : "") + c.literals[i];
        body += attrs.empty() && c.operations.empty() ? "\n" : ";\n";
    }
    std::string statics;
    for (const auto& a : attrs) {
        if (data && !a.is_static) continue;
        if (a.is_static && c.kind != "object") {
            statics += kotlin_member_text(c, a, ind + ind);
        } else {
            body += kotlin_member_text(c, a, ind);
        }
    }
    for (const auto& o : c.operations) {
        if (o.is_static && c.kind != "object") {
            statics += "\n" + kotlin_operation_text(c, o, ind + ind);
        } else {
            body += "\n" + kotlin_operation_text(c, o, ind);
        }
    }
    if (!statics.empty()) body += "\n" + ind + "companion object {\n" + statics + ind + "}\n";
    if (body.empty()) return out + (data ? "\n" : " {\n}\n");
    return out + " {\n" + body + "}\n";
}

std::optional<std::string> merge_into(std::string_view source, const Class& c, const Model& m) {
    const bool kotlin = c.language == Language::Kotlin;
    const auto existing = kotlin ? parse_kotlin(source) : parse_java(source);
    const Class* cur = nullptr;
    for (const auto& e : existing) {
        if (e.name == c.name) cur = &e;
    }
    if (!cur) return std::nullopt;
    std::vector<Attribute> missing_attrs;
    for (const auto& a : effective_attributes(c, m)) {
        if (std::none_of(cur->attributes.begin(), cur->attributes.end(), [&](const Attribute& x) { return x.name == a.name; })) {
            missing_attrs.push_back(a);
        }
    }
    std::vector<Operation> missing_ops;
    for (const auto& o : c.operations) {
        if (std::none_of(cur->operations.begin(), cur->operations.end(),
                         [&](const Operation& x) { return x.name == o.name && x.parameters.size() == o.parameters.size(); })) {
            missing_ops.push_back(o);
        }
    }
    if (missing_attrs.empty() && missing_ops.empty()) return std::string(source);
    // Classe de travail avec le genre du fichier (interface…).
    Class shape = c;
    shape.kind = cur->kind;
    std::string text;
    const std::string ind = "    ";
    for (const auto& a : missing_attrs) {
        if (kotlin && a.is_static && shape.kind != "object") continue;  // companion : non gere en fusion
        text += kotlin ? kotlin_member_text(shape, a, ind) : java_member_text(shape, a, ind);
    }
    for (const auto& o : missing_ops) {
        if (kotlin && o.is_static && shape.kind != "object") continue;
        text += "\n" + (kotlin ? kotlin_operation_text(shape, o, ind) : java_operation_text(shape, o, ind));
    }
    // Corps de la classe : premiere declaration « class|interface|… Nom ».
    const auto toks = lex(source, kotlin);
    const std::string name = simple(c.name);
    for (std::size_t i = 0; i + 1 < toks.size(); ++i) {
        const auto& k = toks[i];
        const bool kw = (k.kind == K::Ident && (k.text == "class" || k.text == "interface" || k.text == "enum" || k.text == "record" || k.text == "object")) ||
                        (k.kind == K::Annot && k.text == "interface");
        if (!kw || toks[i + 1].text != name) continue;
        std::size_t j = i + 2;
        int depth = 0;
        const int line = toks[i].line;
        int last_line = line;
        while (j < toks.size()) {
            const auto& x = toks[j];
            if (x.kind == K::Sym && (x.text == "(" || x.text == "<")) ++depth;
            if (x.kind == K::Sym && (x.text == ")" || x.text == ">")) --depth;
            if (depth <= 0 && x.kind == K::Sym && x.text == "{") break;
            if (kotlin && depth <= 0 && x.line > last_line && !(toks[j - 1].kind == K::Sym && (toks[j - 1].text == "," || toks[j - 1].text == ":")) &&
                !(x.kind == K::Sym && (x.text == ":" || x.text == ","))) {
                break;  // classe Kotlin sans corps
            }
            if (!kotlin && x.kind == K::Sym && x.text == ";") break;
            last_line = x.line;
            ++j;
        }
        std::string out(source);
        if (j < toks.size() && toks[j].text == "{") {
            const std::size_t close = match(toks, j);
            std::size_t at = toks[close].off;
            // Avant les blancs qui precedent l'accolade fermante.
            while (at > 0 && (out[at - 1] == ' ' || out[at - 1] == '\t')) --at;
            if (at > 0 && out[at - 1] != '\n') text = "\n" + text;
            if (!text.empty() && text.front() == '\n' && at > 1 && out[at - 1] == '\n' && out[at - 2] == '{') text.erase(0, 1);
            out.insert(at, text);
            return out;
        }
        if (!kotlin) return std::nullopt;
        // Kotlin sans corps : ajoute « { … } » en fin de declaration.
        std::size_t at = j < toks.size() ? toks[j].off : out.size();
        while (at > 0 && std::isspace(static_cast<unsigned char>(out[at - 1]))) --at;
        out.insert(at, " {\n" + (text.starts_with("\n") ? text.substr(1) : text) + "}");
        return out;
    }
    return std::nullopt;
}

GenerationReport generate(const Model& m, const fs::path& workspace, const fs::path& module_dir) {
    GenerationReport report;
    auto rel = [&](const fs::path& p) {
        std::error_code ec;
        auto r = fs::relative(p, workspace, ec);
        return generic_utf8((ec ? p : r));
    };
    for (const auto& c : m.classes) {
        if (c.name.find('.') != std::string::npos) {
            report.skipped.push_back(c.name + " : classe imbriquée, à créer dans sa classe englobante");
            continue;
        }
        if (!valid_identifier(c.name) || !valid_package(c.package)) {
            report.skipped.push_back(c.qualified() + " : nom invalide");
            continue;
        }
        const char* ext = c.language == Language::Kotlin ? ".kt" : ".java";
        std::string pkg_dir = c.package;
        std::replace(pkg_dir.begin(), pkg_dir.end(), '.', '/');
        fs::path file;
        std::error_code ec;
        if (!c.file.empty() && fs::exists(workspace / path_from_utf8(c.file), ec)) file = workspace / path_from_utf8(c.file);
        if (file.empty()) {
            for (auto lang : {Language::Java, Language::Kotlin}) {
                const auto candidate = module_source_root(module_dir, lang) / path_from_utf8(pkg_dir) / (c.name + (lang == Language::Kotlin ? ".kt" : ".java"));
                if (fs::exists(candidate, ec)) file = candidate;
            }
        }
        if (!file.empty()) {
            std::ifstream in(file, std::ios::binary);
            std::ostringstream s;
            s << in.rdbuf();
            const std::string text = s.str();
            Class shaped = c;
            shaped.language = path_to_utf8(file.extension()) == ".kt" ? Language::Kotlin : Language::Java;
            auto merged = merge_into(text, shaped, m);
            if (!merged) {
                report.skipped.push_back(rel(file) + " : " + c.name + " introuvable dans le fichier");
                continue;
            }
            if (*merged != text) {
                std::ofstream out(file, std::ios::binary | std::ios::trunc);
                out << *merged;
                report.updated.push_back(rel(file));
            }
            continue;
        }
        file = module_source_root(module_dir, c.language) / path_from_utf8(pkg_dir) / (c.name + ext);
        fs::create_directories(file.parent_path(), ec);
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        if (!out) {
            report.skipped.push_back(rel(file) + " : écriture impossible");
            continue;
        }
        out << class_source(c, m);
        report.created.push_back(rel(file));
    }
    return report;
}

std::string to_plantuml(const Model& m) {
    std::string out = "@startuml\n";
    for (const auto& c : m.classes) {
        std::string kw = c.kind == "interface" ? "interface" : c.kind == "enum" ? "enum" : c.kind == "abstract" ? "abstract class"
                       : c.kind == "annotation" ? "annotation" : "class";
        out += kw + " " + c.qualified();
        if (c.kind == "record" || c.kind == "data") out += " <<" + c.kind + ">>";
        if (c.kind == "object") out += " <<object>>";
        out += " {\n";
        for (const auto& l : c.literals) out += "  " + l + "\n";
        for (const auto& a : c.attributes) {
            out += "  " + std::string(a.is_static ? "{static} " : "") + std::string(1, a.visibility) + a.name + (a.type.empty() ? "" : " : " + a.type) + "\n";
        }
        for (const auto& o : c.operations) {
            std::string params;
            for (const auto& p : o.parameters) params += (params.empty() ? "" : ", ") + p.name + (p.type.empty() ? "" : " : " + p.type);
            out += "  " + std::string(o.is_static ? "{static} " : "") + std::string(o.is_abstract ? "{abstract} " : "") + std::string(1, o.visibility) +
                   o.name + "(" + params + ")" + (o.return_type.empty() ? "" : " : " + o.return_type) + "\n";
        }
        out += "}\n";
    }
    for (const auto& r : m.relations) {
        std::string arrow = r.kind == "extends" ? " <|-- " : r.kind == "implements" ? " <|.. " : r.kind == "composition" ? " *-- "
                          : r.kind == "aggregation" ? " o-- " : r.kind == "dependency" ? " <.. " : " --> ";
        if (r.kind == "extends" || r.kind == "implements" || r.kind == "dependency") {
            out += r.to + arrow + r.from + "\n";
        } else {
            out += r.from + arrow + (r.multiplicity.empty() ? "" : "\"" + r.multiplicity + "\" ") + r.to + (r.label.empty() ? "" : " : " + r.label) + "\n";
        }
    }
    return out + "@enduml\n";
}

}  // namespace eu::javamod::uml
