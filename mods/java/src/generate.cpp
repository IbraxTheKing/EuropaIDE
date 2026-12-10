#include "generate.hpp"

#include <algorithm>
#include <cctype>
#include <set>

#include "uml.hpp"

namespace eu::javamod::gen {

namespace {

namespace fs = std::filesystem;
using uml::Attribute;
using uml::Class;

std::vector<Class> parse(std::string_view source, Language lang) {
    return lang == Language::Java ? uml::parse_java(source) : uml::parse_kotlin(source);
}

std::size_t line_of(std::string_view s, std::size_t off) {
    off = std::min(off, s.size());
    return static_cast<std::size_t>(std::count(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(off), '\n'));
}

std::size_t line_start(std::string_view s, std::size_t off) {
    const auto nl = off == 0 ? std::string_view::npos : s.rfind('\n', off - 1);
    return nl == std::string_view::npos ? 0 : nl + 1;
}

Insertion at_offset(std::string_view s, std::size_t off, std::string text) {
    const auto ls = line_start(s, off);
    return {static_cast<int>(line_of(s, off)), static_cast<int>(off - ls), std::move(text)};
}

std::string simple_name(const std::string& n) {
    const auto dot = n.rfind('.');
    return dot == std::string::npos ? n : n.substr(dot + 1);
}

std::string capitalize(std::string s) {
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

std::string indent_unit(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '\t') return "\t";
        if (s[i] == ' ') {
            std::size_t n = 0;
            while (i + n < s.size() && s[i + n] == ' ') ++n;
            if (n == 2) return "  ";
            if (n >= 3) return "    ";
        }
        const auto nl = s.find('\n', i);
        if (nl == std::string_view::npos) break;
        i = nl + 1;
    }
    return "    ";
}

std::string leading_ws(std::string_view s, std::size_t off) {
    std::size_t i = line_start(s, off);
    std::string out;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) out += s[i++];
    return out;
}

const Class* class_at(const std::vector<Class>& classes, std::string_view src, int line) {
    const Class* best = nullptr;
    for (const auto& c : classes) {
        if (c.decl_offset == std::string::npos) continue;
        const auto end = c.body_close != std::string::npos ? c.body_close : c.header_end;
        if (end == std::string::npos) continue;
        const auto first = static_cast<int>(line_of(src, line_start(src, c.decl_offset)));
        const auto last = static_cast<int>(line_of(src, end));
        if (line < first || line > last) continue;
        if (!best || c.decl_offset > best->decl_offset) best = &c;
    }
    return best;
}

bool has_operation(const Class& c, const std::string& name, std::size_t params) {
    return std::any_of(c.operations.begin(), c.operations.end(),
                       [&](const uml::Operation& o) { return o.name == name && o.parameters.size() == params; });
}

std::string getter_name(const Attribute& a) { return (a.type == "boolean" ? "is" : "get") + capitalize(a.name); }
std::string setter_name(const Attribute& a) { return "set" + capitalize(a.name); }

std::string field_label(const Attribute& a) { return a.type.empty() ? a.name : a.name + " : " + a.type; }

std::vector<const Attribute*> instance_fields(const Class& c) {
    std::vector<const Attribute*> out;
    for (const auto& a : c.attributes) {
        if (!a.is_static) out.push_back(&a);
    }
    return out;
}

bool is_type_like(const Class& c) { return c.kind == "interface" || c.kind == "annotation"; }

ClassInfo info_of(const Class& c) {
    ClassInfo info;
    info.name = simple_name(c.name);
    info.qualified = c.qualified();
    info.language = c.language;
    const auto fields = instance_fields(c);
    const bool java = c.language == Language::Java;
    auto add = [&](std::string id, std::string label, std::vector<FieldChoice> f, bool need_fields) {
        if (need_fields && f.empty()) return;
        info.kinds.push_back({std::move(id), std::move(label), std::move(f)});
    };
    if (!is_type_like(c) && c.kind != "enum" && c.kind != "object") {
        std::vector<FieldChoice> ctor;
        if (java ? c.kind != "record" : !c.primary_constructor) {
            for (const auto* a : fields) {
                if (a->in_constructor || (!java && a->type.empty())) continue;
                ctor.push_back({a->name, field_label(*a), true});
            }
            add("constructor", "Constructeur…", ctor, !java);
        }
    }
    if (java && !is_type_like(c) && c.kind != "record") {
        std::vector<FieldChoice> getters, setters, both;
        for (const auto* a : fields) {
            const bool g = !has_operation(c, getter_name(*a), 0);
            const bool s = !a->is_final && !has_operation(c, setter_name(*a), 1);
            if (g) getters.push_back({a->name, field_label(*a), true});
            if (s) setters.push_back({a->name, field_label(*a), true});
            if (g || s) both.push_back({a->name, field_label(*a), true});
        }
        add("getters", "Getters…", getters, true);
        add("setters", "Setters…", setters, true);
        add("accessors", "Getters et setters…", both, true);
    }
    if (!is_type_like(c) && !(java && c.kind == "record")) {
        std::vector<FieldChoice> all;
        for (const auto* a : fields) all.push_back({a->name, field_label(*a), true});
        if (c.kind != "enum") add("toString", "toString()…", all, false);
        if (c.kind != "enum" && c.kind != "object") add("equalsHashCode", "equals() et hashCode()…", all, false);
    }
    add("test", "Test unitaire", {}, false);
    return info;
}

// ── Corps des membres (sans indentation de classe) ──

std::vector<std::string> lines_of(const std::string& block) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i <= block.size()) {
        const auto nl = block.find('\n', i);
        out.push_back(block.substr(i, nl == std::string::npos ? std::string::npos : nl - i));
        if (nl == std::string::npos) break;
        i = nl + 1;
    }
    return out;
}

bool java_primitive(const std::string& t) {
    static const std::set<std::string> p{"int", "long", "short", "byte", "char", "boolean"};
    return p.contains(t);
}

struct Members {
    std::vector<std::string> blocks;  // un membre par bloc, lignes separees par \n, indentation « \t » relative
    bool needs_objects = false;
    bool needs_arrays = false;
};

void java_members(const Class& c, std::string_view kind, const std::vector<const Attribute*>& f, Members& m) {
    const auto name = simple_name(c.name);
    if (kind == "constructor") {
        std::string b = "public " + name + "(";
        for (std::size_t i = 0; i < f.size(); ++i) b += (i ? ", " : "") + f[i]->type + " " + f[i]->name;
        b += ") {";
        for (const auto* a : f) b += "\n\tthis." + a->name + " = " + a->name + ";";
        b += "\n}";
        m.blocks.push_back(b);
        return;
    }
    if (kind == "getters" || kind == "setters" || kind == "accessors") {
        for (const auto* a : f) {
            if (kind != "setters" && !has_operation(c, getter_name(*a), 0)) {
                m.blocks.push_back("public " + a->type + " " + getter_name(*a) + "() {\n\treturn " + a->name + ";\n}");
            }
            if (kind != "getters" && !a->is_final && !has_operation(c, setter_name(*a), 1)) {
                m.blocks.push_back("public void " + setter_name(*a) + "(" + a->type + " " + a->name + ") {\n\tthis." + a->name + " = " +
                                   a->name + ";\n}");
            }
        }
        return;
    }
    if (kind == "toString") {
        std::string b = "@Override\npublic String toString() {\n\treturn \"" + name + "{\" +";
        for (std::size_t i = 0; i < f.size(); ++i) {
            const auto* a = f[i];
            const std::string sep = i ? ", " : "";
            if (a->type == "String") {
                b += "\n\t\t\t\"" + sep + a->name + "='\" + " + a->name + " + '\\'' +";
            } else {
                b += "\n\t\t\t\"" + sep + a->name + "=\" + " + a->name + " +";
            }
        }
        b += "\n\t\t\t'}';\n}";
        m.blocks.push_back(b);
        return;
    }
    if (kind == "equalsHashCode") {
        std::string eq = "@Override\npublic boolean equals(Object o) {\n\tif (this == o) return true;\n"
                         "\tif (o == null || getClass() != o.getClass()) return false;\n";
        if (f.empty()) {
            eq += "\treturn true;\n}";
        } else {
            eq += "\t" + name + " that = (" + name + ") o;\n\treturn ";
            for (std::size_t i = 0; i < f.size(); ++i) {
                const auto& a = *f[i];
                if (i) eq += "\n\t\t\t&& ";
                if (java_primitive(a.type)) {
                    eq += a.name + " == that." + a.name;
                } else if (a.type == "float" || a.type == "double") {
                    eq += (a.type == "float" ? "Float" : "Double") + std::string(".compare(") + a.name + ", that." + a.name + ") == 0";
                } else if (a.type.ends_with("[]")) {
                    eq += "Arrays.equals(" + a.name + ", that." + a.name + ")";
                    m.needs_arrays = true;
                } else {
                    eq += "Objects.equals(" + a.name + ", that." + a.name + ")";
                    m.needs_objects = true;
                }
            }
            eq += ";\n}";
        }
        m.blocks.push_back(eq);
        std::string hc = "@Override\npublic int hashCode() {\n\treturn Objects.hash(";
        for (std::size_t i = 0; i < f.size(); ++i) hc += (i ? ", " : "") + f[i]->name;
        hc += ");\n}";
        m.needs_objects = true;
        m.blocks.push_back(hc);
    }
}

void kotlin_members(const Class& c, std::string_view kind, const std::vector<const Attribute*>& f, Members& m) {
    const auto name = simple_name(c.name);
    if (kind == "constructor") {
        std::string b = "constructor(";
        for (std::size_t i = 0; i < f.size(); ++i) b += (i ? ", " : "") + f[i]->name + ": " + f[i]->type;
        b += ") {";
        for (const auto* a : f) b += "\n\tthis." + a->name + " = " + a->name;
        b += "\n}";
        m.blocks.push_back(b);
        return;
    }
    if (kind == "toString") {
        std::string b = "override fun toString(): String {\n\treturn \"" + name + "(";
        for (std::size_t i = 0; i < f.size(); ++i) b += (i ? ", " : "") + f[i]->name + "=${" + f[i]->name + "}";
        b += ")\"\n}";
        m.blocks.push_back(b);
        return;
    }
    if (kind == "equalsHashCode") {
        std::string eq = "override fun equals(other: Any?): Boolean {\n\tif (this === other) return true\n\tif (other !is " + name +
                         ") return false\n\treturn ";
        if (f.empty()) eq += "true";
        for (std::size_t i = 0; i < f.size(); ++i) {
            if (i) eq += "\n\t\t&& ";
            eq += f[i]->name + " == other." + f[i]->name;
        }
        eq += "\n}";
        m.blocks.push_back(eq);
        std::string hc = "override fun hashCode(): Int {\n\treturn Objects.hash(";
        for (std::size_t i = 0; i < f.size(); ++i) hc += (i ? ", " : "") + f[i]->name;
        hc += ")\n}";
        m.needs_objects = true;
        m.blocks.push_back(hc);
    }
}

bool imports(std::string_view src, std::string_view qualified) {
    const auto dot = qualified.rfind('.');
    const std::string star = std::string(qualified.substr(0, dot)) + ".*";
    for (const auto& line : lines_of(std::string(src))) {
        std::string_view l = line;
        while (!l.empty() && (l.front() == ' ' || l.front() == '\t')) l.remove_prefix(1);
        if (!l.starts_with("import ")) continue;
        l.remove_prefix(7);
        while (!l.empty() && (l.back() == ';' || l.back() == ' ' || l.back() == '\r')) l.remove_suffix(1);
        if (l == qualified || l == star) return true;
    }
    return false;
}

// Insertion d'un import apres le dernier import, sinon apres le package.
std::optional<Insertion> import_insertion(std::string_view src, std::string_view qualified, bool java) {
    if (imports(src, qualified)) return std::nullopt;
    const std::string stmt = "import " + std::string(qualified) + (java ? ";" : "") + "\n";
    const auto lines = lines_of(std::string(src));
    int last_import = -1, package_line = -1;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
        const auto& l = lines[static_cast<std::size_t>(i)];
        if (l.starts_with("import ")) last_import = i;
        if (l.starts_with("package ") && package_line < 0) package_line = i;
    }
    if (last_import >= 0) return Insertion{last_import + 1, 0, stmt};
    if (package_line >= 0) return Insertion{package_line + 1, 0, "\n" + stmt};
    return Insertion{0, 0, stmt + "\n"};
}

}  // namespace

std::optional<ClassInfo> class_info(std::string_view source, Language lang, int line) {
    const auto classes = parse(source, lang);
    const auto* c = class_at(classes, source, line);
    if (!c) return std::nullopt;
    return info_of(*c);
}

Result generate(std::string_view src, Language lang, int line, std::string_view kind, const std::vector<std::string>& names) {
    Result r;
    const auto classes = parse(src, lang);
    const auto* c = class_at(classes, src, line);
    if (!c) {
        r.error = "Aucune classe sous le curseur.";
        return r;
    }
    std::vector<const Attribute*> fields;
    for (const auto& n : names) {
        for (const auto& a : c->attributes) {
            if (a.name == n && !a.is_static) {
                fields.push_back(&a);
                break;
            }
        }
    }
    Members m;
    if (lang == Language::Java) {
        java_members(*c, kind, fields, m);
    } else {
        kotlin_members(*c, kind, fields, m);
    }
    if (m.blocks.empty()) {
        r.error = "Rien a generer.";
        return r;
    }
    const auto unit = indent_unit(src);
    const auto class_indent = leading_ws(src, c->decl_offset);
    const auto member_indent = class_indent + unit;
    std::string body;
    for (std::size_t i = 0; i < m.blocks.size(); ++i) {
        if (i) body += "\n";
        for (const auto& l : lines_of(m.blocks[i])) {
            std::size_t tabs = 0;
            while (tabs < l.size() && l[tabs] == '\t') ++tabs;
            std::string ind = member_indent;
            for (std::size_t k = 0; k < tabs; ++k) ind += unit;
            body += ind + l.substr(tabs) + "\n";
        }
    }
    Insertion ins;
    if (c->body_close != std::string::npos) {
        const auto ls = line_start(src, c->body_close);
        const bool alone = std::all_of(src.begin() + static_cast<std::ptrdiff_t>(ls), src.begin() + static_cast<std::ptrdiff_t>(c->body_close),
                                       [](char ch) { return ch == ' ' || ch == '\t'; });
        // Ligne vide avant si le membre precedent n'est pas l'accolade ouvrante.
        std::size_t p = alone ? ls : c->body_close;
        while (p > 0 && std::isspace(static_cast<unsigned char>(src[p - 1]))) --p;
        const bool after_open = p > 0 && src[p - 1] == '{';
        if (alone) {
            ins = at_offset(src, ls, (after_open ? "" : "\n") + body);
            r.cursor_line = ins.line + (after_open ? 0 : 1);
        } else {
            ins = at_offset(src, p, "\n" + std::string(after_open ? "" : "\n") + body + class_indent);
            ins.remove = static_cast<int>(c->body_close - p);
            r.cursor_line = ins.line + (after_open ? 1 : 2);
        }
    } else if (c->header_end != std::string::npos) {
        ins = at_offset(src, c->header_end, " {\n" + body + class_indent + "}");
        r.cursor_line = ins.line + 1;
    } else {
        r.error = "Corps de la classe introuvable.";
        return r;
    }
    const bool java = lang == Language::Java;
    if (m.needs_arrays) {
        if (auto i = import_insertion(src, "java.util.Arrays", java)) r.insertions.push_back(*i);
    }
    if (m.needs_objects) {
        if (auto i = import_insertion(src, "java.util.Objects", java)) r.insertions.push_back(*i);
    }
    // Un import ajoute decale la ligne a montrer.
    for (const auto& i : r.insertions) r.cursor_line += static_cast<int>(std::count(i.text.begin(), i.text.end(), '\n'));
    r.insertions.push_back(std::move(ins));
    return r;
}

// ── Tests ──

fs::path test_path_for(const fs::path& source_file) {
    const auto root = source_root_of(source_file);
    if (root.empty()) return {};
    const auto rel = source_file.lexically_relative(root);
    fs::path test_root;
    if (root.parent_path().filename() == "main") {
        test_root = root.parent_path().parent_path() / "test" / root.filename();
    } else {
        test_root = root.parent_path() / "test";
    }
    auto stem = source_file.stem().string();
    return test_root / rel.parent_path() / (stem + "Test" + source_file.extension().string());
}

bool is_test_file(const fs::path& file) {
    const auto stem = file.stem().string();
    if (stem.ends_with("Test") || stem.ends_with("Tests")) return true;
    for (const auto& part : file) {
        if (part == "test") return true;
    }
    return false;
}

std::string test_source(Language lang, std::string_view package, std::string_view class_name, const std::vector<std::string>& methods) {
    const bool java = lang == Language::Java;
    const std::string semi = java ? ";" : "";
    std::string out;
    if (!package.empty()) out += "package " + std::string(package) + semi + "\n\n";
    out += "import org.junit.jupiter.api.Test" + semi + "\n\n";
    out += java ? "import static org.junit.jupiter.api.Assertions.*;\n\n" : "import org.junit.jupiter.api.Assertions.*\n\n";
    out += "class " + std::string(class_name) + "Test {\n";
    std::vector<std::string> names = methods;
    if (names.empty()) names.push_back("creation");
    std::set<std::string> seen;
    for (const auto& n : names) {
        if (!seen.insert(n).second) continue;
        out += "\n    @Test\n";
        out += java ? "    void " + n + "() {\n    }\n" : "    fun " + n + "() {\n    }\n";
    }
    out += "}\n";
    return out;
}

std::vector<std::string> testable_methods(std::string_view source, Language lang) {
    std::vector<std::string> out;
    for (const auto& c : parse(source, lang)) {
        if (c.name.find('.') != std::string::npos) continue;  // classes internes
        for (const auto& o : c.operations) {
            if (o.visibility == '-' || o.name == simple_name(c.name) || o.name == "constructor") continue;
            if (lang == Language::Java && o.return_type.empty()) continue;
            if (std::find(out.begin(), out.end(), o.name) == out.end()) out.push_back(o.name);
        }
        break;
    }
    return out;
}

std::optional<std::string> add_junit_to_pom(std::string pom) {
    if (pom.find("junit-jupiter") != std::string::npos) return std::nullopt;
    const std::string dep =
        "        <dependency>\n            <groupId>org.junit.jupiter</groupId>\n            <artifactId>junit-jupiter</artifactId>\n"
        "            <version>5.13.4</version>\n            <scope>test</scope>\n        </dependency>\n";
    // <dependencies> directement sous <project> (pas dans <dependencyManagement>).
    std::size_t search = 0;
    while (true) {
        const auto pos = pom.find("<dependencies>", search);
        if (pos == std::string::npos) break;
        const auto mgmt = pom.rfind("<dependencyManagement>", pos);
        const auto mgmt_end = pom.rfind("</dependencyManagement>", pos);
        if (mgmt == std::string::npos || (mgmt_end != std::string::npos && mgmt_end > mgmt)) {
            const auto close = pom.find("</dependencies>", pos);
            if (close == std::string::npos) return std::nullopt;
            const auto ls = pom.rfind('\n', close);
            pom.insert(ls == std::string::npos ? close : ls + 1, dep);
            return pom;
        }
        search = pos + 1;
    }
    const auto end = pom.rfind("</project>");
    if (end == std::string::npos) return std::nullopt;
    pom.insert(end, "    <dependencies>\n" + dep + "    </dependencies>\n");
    return pom;
}

std::optional<std::string> add_junit_to_gradle(std::string build, bool kts) {
    if (build.find("junit-jupiter") != std::string::npos) return std::nullopt;
    const std::string deps = kts ? "    testImplementation(platform(\"org.junit:junit-bom:5.13.4\"))\n"
                                   "    testImplementation(\"org.junit.jupiter:junit-jupiter\")\n"
                                   "    testRuntimeOnly(\"org.junit.platform:junit-platform-launcher\")\n"
                                 : "    testImplementation platform('org.junit:junit-bom:5.13.4')\n"
                                   "    testImplementation 'org.junit.jupiter:junit-jupiter'\n"
                                   "    testRuntimeOnly 'org.junit.platform:junit-platform-launcher'\n";
    const auto pos = build.find("dependencies {");
    if (pos != std::string::npos) {
        const auto nl = build.find('\n', pos);
        build.insert(nl == std::string::npos ? build.size() : nl + 1, deps);
    } else {
        if (!build.empty() && build.back() != '\n') build += '\n';
        build += "\ndependencies {\n" + deps + "}\n";
    }
    if (build.find("useJUnitPlatform") == std::string::npos) {
        build += kts ? "\ntasks.test {\n    useJUnitPlatform()\n}\n" : "\ntest {\n    useJUnitPlatform()\n}\n";
    }
    return build;
}

}  // namespace eu::javamod::gen
