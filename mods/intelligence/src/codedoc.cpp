#include "codedoc.hpp"

#include <algorithm>
#include <iterator>

namespace eu::ai::codedoc {
namespace {

constexpr std::string_view kControl[] = {
    "if",     "else",    "for",     "foreach", "while",  "switch", "catch",         "return", "do",     "try",       "new",
    "throw",  "case",    "when",    "match",   "loop",   "using",  "lock",          "synchronized", "class", "struct", "interface",
    "enum",   "impl",    "namespace", "object", "record", "trait", "module",        "await",  "yield",  "assert",    "print",
    "println", "sizeof", "typeof",  "with",    "elif",   "except", "import",        "package", "include", "define", "static_assert",
    "super",  "this",    "delete",  "goto",    "defer",  "go",     "select",
};

bool is_control(std::string_view w) {
    return !w.empty() && std::find(std::begin(kControl), std::end(kControl), w) != std::end(kControl);
}

bool is_python(std::string_view language) { return language == "python"; }

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

// Lettres, chiffres, _ et $ ; tout octet non ASCII compte (identifiants UTF-8).
bool is_ident(char c) {
    const auto u = static_cast<unsigned char>(c);
    return u >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
}

std::string_view trim_start(std::string_view s) {
    while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
    return s;
}

std::string_view trim_end(std::string_view s) {
    while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
    return s;
}

std::string_view trim(std::string_view s) { return trim_end(trim_start(s)); }

std::string_view indent_of(std::string_view line) { return line.substr(0, line.size() - trim_start(line).size()); }

std::vector<std::string_view> split_lines(std::string_view text, bool strip_cr) {
    std::vector<std::string_view> out;
    std::size_t from = 0;
    for (;;) {
        const auto nl = text.find('\n', from);
        std::string_view l = text.substr(from, nl == std::string_view::npos ? std::string_view::npos : nl - from);
        if (strip_cr && !l.empty() && l.back() == '\r') l.remove_suffix(1);
        out.push_back(l);
        if (nl == std::string_view::npos) break;
        from = nl + 1;
    }
    return out;
}

bool contains_any(std::string_view s, std::string_view chars) { return s.find_first_of(chars) != std::string_view::npos; }

// Identifiant en fin de `s`.
std::string_view trailing_ident(std::string_view s) {
    std::size_t i = s.size();
    while (i > 0 && is_ident(s[i - 1])) --i;
    return s.substr(i);
}

// Partie de la ligne hors commentaire `//` (approximatif : hors chaines).
std::string_view code_part(std::string_view line) {
    char in_str = 0;
    char prev = ' ';
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_str) {
            if (c == in_str && prev != '\\') in_str = 0;
        } else if (c == '"' || c == '\'' || c == '`') {
            in_str = c;
        } else if (c == '/' && prev == '/') {
            return line.substr(0, i - 1);
        }
        prev = prev == '\\' && c == '\\' ? ' ' : c;
    }
    return line;
}

// Nom de la fonction declaree sur cette ligne, s'il y en a une.
std::optional<std::string> declared_name(std::string_view line) {
    const std::string_view t = trim(code_part(line));
    if (t.empty() || std::string_view("})].@#*/\"'[<-+=&|?:,").find(t.front()) != std::string_view::npos) return std::nullopt;
    std::size_t k = 0;
    while (k < t.size() && is_ident(t[k])) ++k;
    if (is_control(t.substr(0, k))) return std::nullopt;
    if (t.back() == ';' || t.back() == ',') return std::nullopt;
    const auto paren = t.find('(');
    if (paren == std::string_view::npos) return std::nullopt;
    const std::string_view before = trim_end(t.substr(0, paren));
    // `x = foo(` est un appel ; `const f = (a) =>` ou `= function(` une fonction.
    if (const auto eq = before.find('='); eq != std::string_view::npos) {
        const std::string_view after_eq = trim_start(t.substr(eq + 1));
        const bool arrow = t.find("=>") != std::string_view::npos;
        const bool is_fn = after_eq.starts_with("function") || after_eq.starts_with("async") || (arrow && after_eq.starts_with('('));
        if (!is_fn || contains_any(before.substr(0, eq), "(.[")) return std::nullopt;
        std::string_view lhs = trim_end(before.substr(0, eq));
        while (!lhs.empty() && (lhs.back() == ':' || is_space(lhs.back()))) lhs.remove_suffix(1);
        const std::string_view name = trailing_ident(lhs);
        if (name.empty()) return std::nullopt;
        return std::string(name);
    }
    const std::string_view name = trailing_ident(before);
    if (name.empty() || (name.front() >= '0' && name.front() <= '9') || is_control(name)) return std::nullopt;
    // Il faut quelque chose avant le nom (type, mot-cle, modificateur) :
    // sinon c'est un appel.
    const std::string_view head = trim(before.substr(0, before.size() - name.size()));
    bool keyword = false;
    {
        std::size_t i = 0;
        while (i < head.size()) {
            while (i < head.size() && is_space(head[i])) ++i;
            std::size_t j = i;
            while (j < head.size() && !is_space(head[j])) ++j;
            const std::string_view w = head.substr(i, j - i);
            if (w == "fn" || w == "fun" || w == "func" || w == "function" || w == "def" || w == "sub" || w == "proc") keyword = true;
            i = j;
        }
    }
    if (head.empty() && !keyword) {
        // Constructeur C++/Java sans type de retour : `Foo(int x) {` ;
        // accepte seulement s'il commence par une majuscule.
        if (!(name.front() >= 'A' && name.front() <= 'Z')) return std::nullopt;
    }
    if (!head.empty() && std::string_view(".!->(").find(head.back()) != std::string_view::npos && !head.ends_with("->")) return std::nullopt;
    return std::string(name);
}

// Fin d'un bloc a accolades ouvert a partir de la ligne `from`.
std::optional<std::size_t> block_end(const std::vector<std::string_view>& lines, std::size_t from) {
    int depth = 0;
    bool opened = false;
    bool in_block_comment = false;
    for (std::size_t l = from; l < lines.size(); ++l) {
        const std::string_view text = lines[l];
        char in_str = 0;
        char prev = ' ';
        for (std::size_t i = 0; i < text.size(); ++i) {
            const char c = text[i];
            const char next = i + 1 < text.size() ? text[i + 1] : ' ';
            if (in_block_comment) {
                if (c == '*' && next == '/') {
                    in_block_comment = false;
                    ++i;
                }
            } else if (in_str) {
                if (c == in_str && prev != '\\') in_str = 0;
            } else if (c == '/' && next == '/') {
                break;
            } else if (c == '/' && next == '*') {
                in_block_comment = true;
                ++i;
            } else if (c == '"' || c == '`' || (c == '\'' && i + 2 < text.size() && text[i + 2] == '\'') || (c == '\'' && next == '\\')) {
                in_str = c;
            } else if (c == '{') {
                ++depth;
                opened = true;
            } else if (c == '}') {
                --depth;
                if (opened && depth == 0) return l;
            } else if (c == ';' && !opened) {
                return std::nullopt;
            }
            prev = prev == '\\' && c == '\\' ? ' ' : c;
        }
        if (!opened && l > from + 8) return std::nullopt;
    }
    return std::nullopt;
}

// Ligne qui ouvre le corps : la premiere `{` apres la declaration.
std::optional<std::size_t> brace_line(const std::vector<std::string_view>& lines, std::size_t from) {
    for (std::size_t l = from; l < lines.size() && l < from + 10; ++l) {
        const std::string_view c = code_part(lines[l]);
        if (c.find('{') != std::string_view::npos) return l;
        if (trim_end(c).ends_with(';')) return std::nullopt;
    }
    return std::nullopt;
}

// Remonte au-dessus des annotations (`@Override`) et decorateurs.
std::size_t first_line(const std::vector<std::string_view>& lines, std::size_t decl) {
    std::size_t s = decl;
    while (s > 0) {
        const std::string_view t = trim(lines[s - 1]);
        if (t.starts_with('@') || t.starts_with("#[") || (t.starts_with('[') && t.ends_with(']') && t.find('=') == std::string_view::npos)) --s;
        else break;
    }
    return s;
}

bool doc_above(const std::vector<std::string_view>& lines, std::size_t start) {
    if (start == 0) return false;
    const std::string_view t = trim(lines[start - 1]);
    return t.ends_with("*/") || t.starts_with("//") || (t.starts_with('#') && !t.starts_with("#[")) || t.starts_with("--");
}

std::vector<FnSpan> python_functions(const std::vector<std::string_view>& lines) {
    std::vector<FnSpan> out;
    for (std::size_t l = 0; l < lines.size(); ++l) {
        std::string_view rest = trim_start(lines[l]);
        if (rest.starts_with("async ")) rest.remove_prefix(6);
        if (!rest.starts_with("def ")) continue;
        rest.remove_prefix(4);
        std::size_t k = 0;
        while (k < rest.size() && is_ident(rest[k])) ++k;
        if (k == 0) continue;
        const std::string indent(indent_of(lines[l]));
        // Fonction imbriquee dans une autre : ignoree.
        if (std::any_of(out.begin(), out.end(), [&](const FnSpan& f) { return f.decl < l && l <= f.end && f.indent.size() < indent.size(); })) continue;
        std::size_t header_end = l;
        while (header_end < lines.size() && !trim_end(code_part(lines[header_end])).ends_with(':') && header_end < l + 10) ++header_end;
        if (header_end >= lines.size()) continue;
        std::size_t end = header_end;
        for (std::size_t j = header_end + 1; j < lines.size(); ++j) {
            if (trim(lines[j]).empty()) continue;
            if (indent_of(lines[j]).size() <= indent.size()) break;
            end = j;
        }
        bool documented = false;
        for (std::size_t j = header_end + 1; j < lines.size(); ++j) {
            if (trim(lines[j]).empty()) continue;
            const std::string_view s = trim_start(lines[j]);
            documented = s.starts_with("\"\"\"") || s.starts_with("'''");
            break;
        }
        out.push_back(FnSpan{std::string(rest.substr(0, k)), first_line(lines, l), l, header_end, end, indent, documented});
    }
    return out;
}

// Etiquette « @param x desc », « @return desc », « @throws desc ».
struct Tag {
    std::string_view kind, name, desc;
};

std::string_view strip_leading(std::string_view s, std::initializer_list<std::string_view> marks) {
    for (bool again = true; again && !s.empty();) {
        again = false;
        for (auto m : marks) {
            if (s.starts_with(m)) {
                s.remove_prefix(m.size());
                again = true;
            }
        }
    }
    return s;
}

std::optional<Tag> split_tag(std::string_view line) {
    const std::string_view t = trim(line);
    if (t.starts_with("@param")) {
        const std::string_view rest = trim_start(t.substr(6));
        std::size_t k = 0;
        while (k < rest.size() && is_ident(rest[k])) ++k;
        return Tag{"param", rest.substr(0, k), trim(strip_leading(rest.substr(k), {" ", ":", "-", "—", "–"}))};
    }
    for (std::string_view tag : {"@returns", "@return"}) {
        if (t.starts_with(tag)) return Tag{"return", "", trim(strip_leading(t.substr(tag.size()), {" ", ":", "-", "—", "–", "s"}))};
    }
    for (std::string_view tag : {"@throws", "@exception"}) {
        if (t.starts_with(tag)) return Tag{"throws", "", trim(t.substr(tag.size()))};
    }
    return std::nullopt;
}

std::string cat(std::initializer_list<std::string_view> parts) {
    std::string s;
    for (auto p : parts) s += p;
    return s;
}

}  // namespace

std::vector<FnSpan> functions(std::string_view text, std::string_view language) {
    const auto lines = split_lines(text, true);
    if (is_python(language)) return python_functions(lines);
    std::vector<FnSpan> out;
    std::size_t l = 0;
    while (l < lines.size()) {
        auto name = declared_name(lines[l]);
        auto open = name ? brace_line(lines, l) : std::nullopt;
        auto end = open ? block_end(lines, *open) : std::nullopt;
        if (!end) {
            ++l;
            continue;
        }
        const std::size_t start = first_line(lines, l);
        out.push_back(FnSpan{std::move(*name), start, l, *open, *end, std::string(indent_of(lines[l])), doc_above(lines, start)});
        // Fonctions imbriquees (lambdas, fonctions locales) ignorees.
        l = *end + 1;
    }
    return out;
}

std::optional<FnSpan> function_at(std::string_view text, std::string_view language, std::size_t line) {
    std::optional<FnSpan> best;
    for (auto& f : functions(text, language)) {
        if (f.start <= line && line <= f.end && (!best || f.end - f.start < best->end - best->start)) best = std::move(f);
    }
    return best;
}

std::string span_text(std::string_view text, const FnSpan& f) {
    const auto lines = split_lines(text, false);
    std::string out;
    for (std::size_t l = f.start; l <= f.end && l < lines.size(); ++l) {
        if (l > f.start) out += '\n';
        out += lines[l];
    }
    return out;
}

std::pair<std::size_t, std::string> doc_insertion(std::string_view text, std::string_view language, const FnSpan& f) {
    if (is_python(language)) {
        const auto lines = split_lines(text, false);
        std::string body = f.indent + "    ";
        for (std::size_t j = f.header_end + 1; j < lines.size(); ++j) {
            if (trim(lines[j]).empty()) continue;
            if (indent_of(lines[j]).size() > f.indent.size()) body = std::string(indent_of(lines[j]));
            break;
        }
        return {f.header_end + 1, body};
    }
    return {f.start, f.indent};
}

std::string format_doc(std::string_view doc, std::string_view language, std::string_view indent, bool file_header) {
    std::vector<std::string_view> lines;
    for (auto l : split_lines(doc, true)) lines.push_back(trim_end(l));
    if (!lines.empty() && lines.back().empty() && (doc.ends_with('\n') || doc.empty())) lines.pop_back();
    std::string out;
    auto push = [&](std::string_view s) {
        out += indent;
        out += s;
        out += '\n';
    };
    if (language == "python") {
        push("\"\"\"");
        for (auto l : lines) {
            if (auto t = split_tag(l)) {
                if (t->kind == "param") push(cat({":param ", t->name, ": ", t->desc}));
                else if (t->kind == "return") push(cat({":return: ", t->desc}));
                else push(cat({":raises: ", t->desc}));
            } else {
                push(l);
            }
        }
        push("\"\"\"");
    } else if (language == "rust") {
        const std::string_view p = file_header ? "//!" : "///";
        for (auto l : lines) {
            if (auto t = split_tag(l)) {
                if (t->kind == "param") push(cat({p, " * `", t->name, "` : ", t->desc}));
                else if (t->kind == "return") push(cat({p, " Renvoie ", t->desc}));
                else push(cat({p, " Erreur : ", t->desc}));
            } else if (l.empty()) {
                push(p);
            } else {
                push(cat({p, " ", l}));
            }
        }
    } else if (language == "csharp" && !file_header) {
        push("/// <summary>");
        for (auto l : lines) {
            if (!split_tag(l) && !l.empty()) push(cat({"/// ", l}));
        }
        push("/// </summary>");
        for (auto l : lines) {
            if (auto t = split_tag(l)) {
                if (t->kind == "param") push(cat({"/// <param name=\"", t->name, "\">", t->desc, "</param>"}));
                else if (t->kind == "return") push(cat({"/// <returns>", t->desc, "</returns>"}));
                else push(cat({"/// <exception>", t->desc, "</exception>"}));
            }
        }
    } else if (language == "go" || language == "shellscript" || language == "yaml" || language == "toml" || language == "cmake" ||
               language == "dockerfile" || language == "ruby" || language == "perl" || language == "r") {
        const std::string_view p = language == "go" ? "//" : "#";
        for (auto l : lines) push(l.empty() ? std::string(p) : cat({p, " ", l}));
    } else {
        push(file_header ? "/*" : "/**");
        for (auto l : lines) push(l.empty() ? std::string(" *") : cat({" * ", l}));
        push(" */");
    }
    return out;
}

std::optional<std::size_t> header_line(std::string_view text, std::string_view language) {
    const auto lines = split_lines(text, false);
    std::size_t l = 0;
    while (l < lines.size() && (lines[l].starts_with("#!") || (is_python(language) && lines[l].starts_with("# -*-")))) ++l;
    for (std::size_t j = l; j < lines.size(); ++j) {
        if (trim(lines[j]).empty()) continue;
        const std::string_view first = trim_start(lines[j]);
        bool commented = false;
        for (std::string_view m : {"/*", "//", "#", "\"\"\"", "'''", "<!--", "--"}) commented = commented || first.starts_with(m);
        commented = commented && !first.starts_with("#include") && !first.starts_with("#[") && !first.starts_with("#!");
        if (commented) return std::nullopt;
        return l;
    }
    return std::nullopt;
}

}  // namespace eu::ai::codedoc
