#include "codegen.hpp"

#include <algorithm>
#include <array>
#include <cctype>

#include "europa/base/path.hpp"

namespace fs = std::filesystem;

namespace eu::javamod {

namespace {

bool file_exists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

const std::array<std::string_view, 54> kJavaKeywords{
    "abstract", "assert",    "boolean",   "break",      "byte",   "case",     "catch",    "char",     "class",
    "const",    "continue",  "default",   "do",         "double", "else",     "enum",     "extends",  "final",
    "finally",  "float",     "for",       "goto",       "if",     "implements", "import", "instanceof", "int",
    "interface", "long",     "native",    "new",        "package", "private", "protected", "public",  "return",
    "short",    "static",    "strictfp",  "super",      "switch", "synchronized", "this", "throw",    "throws",
    "transient", "try",      "void",      "volatile",   "while",  "true",     "false",    "null",     "_"};

}  // namespace

std::string generic_utf8(const fs::path& p) {
    std::string s = path_to_utf8(p);
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

fs::path source_root_of(const fs::path& file) {
    // Remonte jusqu'a src/<main|test>/<java|kotlin> ou src/.
    fs::path p = file;
    std::vector<std::string> parts;
    for (const auto& c : file) parts.push_back(path_to_utf8(c));
    for (std::size_t i = parts.size(); i-- > 0;) {
        if (parts[i] != "src") continue;
        fs::path root;
        for (std::size_t k = 0; k <= i; ++k) root /= path_from_utf8(parts[k]);
        if (i + 2 < parts.size() && (parts[i + 1] == "main" || parts[i + 1] == "test") &&
            (parts[i + 2] == "java" || parts[i + 2] == "kotlin")) {
            return root / parts[i + 1] / parts[i + 2];
        }
        // Projet simple : src/ est la racine, sauf si c'est src/main/…
        if (i + 1 < parts.size() && (parts[i + 1] == "main" || parts[i + 1] == "test")) continue;
        return root;
    }
    return {};
}

std::string package_for(const fs::path& path) {
    const fs::path root = source_root_of(path);
    if (root.empty()) return {};
    // Dossier du fichier (ou le chemin lui-meme s'il n'a pas d'extension).
    fs::path dir = path.has_extension() ? path.parent_path() : path;
    const fs::path rel = dir.lexically_relative(root);
    std::string pkg;
    for (const auto& c : rel) {
        const std::string s = path_to_utf8(c);
        if (s == "." || s.empty()) continue;
        if (s == "..") return {};
        if (!pkg.empty()) pkg += '.';
        pkg += s;
    }
    return pkg;
}

fs::path module_source_root(const fs::path& module_dir, Language lang, bool test) {
    const fs::path base = module_dir / "src" / (test ? "test" : "main");
    if (lang == Language::Kotlin) {
        // Kotlin dans src/main/java si le projet n'a que ce dossier.
        if (!file_exists(base / "kotlin") && file_exists(base / "java")) return base / "java";
        return base / "kotlin";
    }
    return base / "java";
}

bool valid_identifier(std::string_view s) {
    if (s.empty()) return false;
    auto ok_start = [](unsigned char c) { return std::isalpha(c) || c == '_' || c == '$' || c >= 0x80; };
    auto ok = [&](unsigned char c) { return ok_start(c) || std::isdigit(c); };
    if (!ok_start(static_cast<unsigned char>(s[0]))) return false;
    if (!std::all_of(s.begin(), s.end(), [&](char c) { return ok(static_cast<unsigned char>(c)); })) return false;
    return std::find(kJavaKeywords.begin(), kJavaKeywords.end(), s) == kJavaKeywords.end();
}

bool valid_package(std::string_view s) {
    if (s.empty()) return true;
    std::size_t start = 0;
    for (;;) {
        auto dot = s.find('.', start);
        if (!valid_identifier(s.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start))) return false;
        if (dot == std::string_view::npos) return true;
        start = dot + 1;
    }
}

std::optional<QualifiedName> parse_qualified_name(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    for (std::string_view ext : {".java", ".kt"}) {
        if (text.ends_with(ext)) text.remove_suffix(ext.size());
    }
    QualifiedName q;
    const auto dot = text.rfind('.');
    if (dot == std::string_view::npos) {
        q.name = std::string(text);
    } else {
        q.package = std::string(text.substr(0, dot));
        q.name = std::string(text.substr(dot + 1));
    }
    if (!valid_identifier(q.name) || !valid_package(q.package)) return std::nullopt;
    return q;
}

std::string type_source(Language lang, std::string_view package, std::string_view name, std::string_view kind) {
    const std::string n(name);
    std::string out;
    if (lang == Language::Java) {
        if (!package.empty()) out += "package " + std::string(package) + ";\n\n";
        if (kind == "interface") return out + "public interface " + n + " {\n}\n";
        if (kind == "enum") return out + "public enum " + n + " {\n}\n";
        if (kind == "record") return out + "public record " + n + "() {\n}\n";
        if (kind == "annotation") return out + "public @interface " + n + " {\n}\n";
        if (kind == "abstract") return out + "public abstract class " + n + " {\n}\n";
        return out + "public class " + n + " {\n}\n";
    }
    if (!package.empty()) out += "package " + std::string(package) + "\n\n";
    if (kind == "interface") return out + "interface " + n + " {\n}\n";
    if (kind == "enum") return out + "enum class " + n + " {\n}\n";
    if (kind == "data" || kind == "record") return out + "data class " + n + "(\n    val id: Long,\n)\n";
    if (kind == "object") return out + "object " + n + " {\n}\n";
    if (kind == "sealed") return out + "sealed class " + n + " {\n}\n";
    if (kind == "abstract") return out + "abstract class " + n + " {\n}\n";
    return out + "class " + n + " {\n}\n";
}

std::string new_file_template(const fs::path& file) {
    const auto ext = path_to_utf8(file.extension());
    if (ext != ".java" && ext != ".kt") return {};
    const auto stem = path_to_utf8(file.stem());
    const auto pkg = package_for(file);
    const Language lang = ext == ".java" ? Language::Java : Language::Kotlin;
    if (lang == Language::Java && (stem == "package-info" || stem == "module-info")) {
        return stem == "package-info" ? "package " + pkg + ";\n" : "module " + (pkg.empty() ? std::string("app") : pkg) + " {\n}\n";
    }
    if (!valid_identifier(stem)) {
        // Fichier Kotlin de fonctions (main.kt…) ou nom inhabituel.
        if (lang == Language::Kotlin) return pkg.empty() ? std::string() : "package " + pkg + "\n\n";
        return pkg.empty() ? std::string() : "package " + pkg + ";\n\n";
    }
    return type_source(lang, pkg, stem, "class");
}

}  // namespace eu::javamod
