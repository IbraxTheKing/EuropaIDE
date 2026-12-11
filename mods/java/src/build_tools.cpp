#include "build_tools.hpp"

#include "codegen.hpp"

#include <algorithm>
#include <fstream>
#include <regex>
#include <sstream>

#include "europa/base/path.hpp"

namespace fs = std::filesystem;

namespace eu::javamod {

namespace {

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

bool file_exists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

// Texte du pom sans commentaires XML.
std::string strip_xml_comments(std::string_view text) {
    std::string out;
    std::size_t i = 0;
    while (i < text.size()) {
        auto start = text.find("<!--", i);
        if (start == std::string_view::npos) {
            out.append(text.substr(i));
            break;
        }
        out.append(text.substr(i, start - i));
        auto end = text.find("-->", start + 4);
        if (end == std::string_view::npos) break;
        i = end + 3;
    }
    return out;
}

// Contenu du premier <tag> de `xml` qui n'est pas dans un des blocs `skip`.
std::string direct_child(std::string_view pom, std::string_view tag) {
    std::string text = strip_xml_comments(pom);
    // Retire les blocs ou le meme nom de balise designe autre chose.
    for (std::string_view block : {"parent", "dependencies", "dependencyManagement", "build", "plugins", "profiles", "reporting", "modules"}) {
        const std::string open = "<" + std::string(block) + ">";
        const std::string close = "</" + std::string(block) + ">";
        for (;;) {
            auto a = text.find(open);
            if (a == std::string::npos) break;
            auto b = text.find(close, a);
            if (b == std::string::npos) break;
            text.erase(a, b + close.size() - a);
        }
    }
    const std::string open = "<" + std::string(tag) + ">";
    auto a = text.find(open);
    if (a == std::string::npos) return {};
    auto b = text.find("</" + std::string(tag) + ">", a);
    if (b == std::string::npos) return {};
    std::string v = text.substr(a + open.size(), b - a - open.size());
    v.erase(0, v.find_first_not_of(" \t\r\n"));
    v.erase(v.find_last_not_of(" \t\r\n") + 1);
    return v;
}

std::string parent_child(std::string_view pom, std::string_view tag) {
    std::string text = strip_xml_comments(pom);
    auto a = text.find("<parent>");
    auto b = text.find("</parent>");
    if (a == std::string::npos || b == std::string::npos) return {};
    std::string_view parent(text.data() + a, b - a);
    const std::string open = "<" + std::string(tag) + ">";
    auto x = parent.find(open);
    if (x == std::string_view::npos) return {};
    auto y = parent.find("</" + std::string(tag) + ">", x);
    if (y == std::string_view::npos) return {};
    return std::string(parent.substr(x + open.size(), y - x - open.size()));
}

bool has_kotlin_sources(const fs::path& dir) {
    return file_exists(dir / "src" / "main" / "kotlin") || file_exists(dir / "src" / "test" / "kotlin");
}

void add_maven(std::vector<ProjectNode>& out, const fs::path& dir, const fs::path& root, int depth) {
    const std::string pom = read_file(dir / "pom.xml");
    ProjectNode n;
    n.dir = dir;
    n.tool = BuildTool::Maven;
    n.name = maven_artifact_id(pom);
    if (n.name.empty()) n.name = path_to_utf8(dir.filename());
    n.depth = depth;
    n.root = root;
    n.kotlin = has_kotlin_sources(dir) || pom.find("kotlin-maven-plugin") != std::string::npos;
    out.push_back(n);
    if (depth > 6) return;
    for (const auto& m : maven_modules(pom)) {
        const fs::path sub = (dir / path_from_utf8(m)).lexically_normal();
        if (file_exists(sub / "pom.xml")) add_maven(out, sub, root, depth + 1);
    }
}

void add_gradle(std::vector<ProjectNode>& out, const fs::path& dir) {
    fs::path settings = dir / "settings.gradle.kts";
    bool kts = file_exists(settings);
    if (!kts) settings = dir / "settings.gradle";
    const std::string text = file_exists(settings) ? read_file(settings) : std::string();
    if (!file_exists(settings)) kts = file_exists(dir / "build.gradle.kts");
    ProjectNode root;
    root.dir = dir;
    root.tool = BuildTool::Gradle;
    root.name = gradle_root_name(text);
    if (root.name.empty()) root.name = path_to_utf8(dir.filename());
    root.kotlin_dsl = kts;
    root.root = dir;
    auto build_text = [](const fs::path& d) {
        return read_file(file_exists(d / "build.gradle.kts") ? d / "build.gradle.kts" : d / "build.gradle");
    };
    auto is_kotlin = [&](const fs::path& d) {
        const auto b = build_text(d);
        return has_kotlin_sources(d) || b.find("kotlin(\"jvm\")") != std::string::npos || b.find("org.jetbrains.kotlin") != std::string::npos;
    };
    root.kotlin = is_kotlin(dir);
    out.push_back(root);
    for (const auto& inc : gradle_includes(text)) {
        ProjectNode n;
        std::string rel = inc;
        if (!rel.empty() && rel.front() == ':') rel.erase(0, 1);
        std::string path_rel = rel;
        std::replace(path_rel.begin(), path_rel.end(), ':', '/');
        n.dir = dir / path_from_utf8(path_rel);
        n.tool = BuildTool::Gradle;
        n.name = rel.substr(rel.rfind(':') == std::string::npos ? 0 : rel.rfind(':') + 1);
        n.depth = 1 + static_cast<int>(std::count(rel.begin(), rel.end(), ':'));
        n.kotlin_dsl = file_exists(n.dir / "build.gradle.kts") || (kts && !file_exists(n.dir / "build.gradle"));
        n.gradle_path = ":" + rel;
        n.root = dir;
        n.kotlin = is_kotlin(n.dir);
        out.push_back(n);
    }
}

bool is_gradle_dir(const fs::path& d) {
    return file_exists(d / "settings.gradle") || file_exists(d / "settings.gradle.kts") || file_exists(d / "build.gradle") || file_exists(d / "build.gradle.kts");
}

}  // namespace

std::vector<ProjectNode> scan_projects(const fs::path& workspace) {
    std::vector<ProjectNode> out;
    auto scan_dir = [&](const fs::path& d) {
        if (is_gradle_dir(d)) {
            add_gradle(out, d);
            return true;
        }
        if (file_exists(d / "pom.xml")) {
            add_maven(out, d, d, 0);
            return true;
        }
        return false;
    };
    if (scan_dir(workspace)) return out;
    // Dossier qui contient plusieurs projets.
    std::vector<fs::path> dirs;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(workspace, ec)) {
        const auto name = path_to_utf8(e.path().filename());
        if (e.is_directory(ec) && !name.starts_with(".") && name != "node_modules") dirs.push_back(e.path());
    }
    std::sort(dirs.begin(), dirs.end());
    for (const auto& d : dirs) scan_dir(d);
    return out;
}

std::string maven_artifact_id(std::string_view pom) { return direct_child(pom, "artifactId"); }

std::string maven_group_id(std::string_view pom) {
    auto g = direct_child(pom, "groupId");
    return g.empty() ? parent_child(pom, "groupId") : g;
}

std::string maven_version(std::string_view pom) {
    auto v = direct_child(pom, "version");
    return v.empty() ? parent_child(pom, "version") : v;
}

std::vector<std::string> maven_modules(std::string_view pom) {
    std::vector<std::string> out;
    const std::string text = strip_xml_comments(pom);
    auto a = text.find("<modules>");
    auto b = text.find("</modules>");
    if (a == std::string::npos || b == std::string::npos) return out;
    static const std::regex re(R"(<module>\s*([^<]+?)\s*</module>)");
    const std::string block = text.substr(a, b - a);
    for (std::sregex_iterator it(block.begin(), block.end(), re), end; it != end; ++it) out.push_back((*it)[1].str());
    return out;
}

namespace {

// Premiere occurrence de `needle` hors des commentaires XML.
std::size_t find_outside_comments(const std::string& text, std::string_view needle) {
    std::size_t i = 0;
    for (;;) {
        const auto at = text.find(needle, i);
        if (at == std::string::npos) return at;
        const auto open = text.rfind("<!--", at);
        const auto close = open == std::string::npos ? std::string::npos : text.find("-->", open);
        if (open == std::string::npos || (close != std::string::npos && close < at)) return at;
        i = close == std::string::npos ? text.size() : close + 3;
    }
}

}  // namespace

std::string maven_add_module(std::string pom, std::string_view name) {
    for (const auto& m : maven_modules(pom)) {
        if (m == name) return pom;
    }
    const std::string line = "<module>" + std::string(name) + "</module>";
    if (auto b = find_outside_comments(pom, "</modules>"); b != std::string::npos) {
        // Indentation de la ligne de </modules>.
        auto bol = pom.rfind('\n', b);
        std::string indent = bol == std::string::npos ? "" : pom.substr(bol + 1, b - bol - 1);
        pom.insert(b, "    " + line + "\n" + indent);
    } else {
        auto end = pom.rfind("</project>");  // derniere : hors commentaire
        if (end == std::string::npos) return pom;
        pom.insert(end, "    <modules>\n        " + line + "\n    </modules>\n");
    }
    // Un projet parent est de type pom.
    const std::string packaging = direct_child(pom, "packaging");
    if (packaging.empty()) {
        auto v = pom.find("</version>", pom.find("</artifactId>") == std::string::npos ? 0 : pom.find("</artifactId>"));
        auto parent_end = pom.find("</parent>");
        if (parent_end != std::string::npos && v != std::string::npos && v < parent_end) v = pom.find("</version>", parent_end);
        auto at = v != std::string::npos ? v + std::string("</version>").size() : pom.find("</artifactId>") + std::string("</artifactId>").size();
        pom.insert(at, "\n    <packaging>pom</packaging>");
    } else if (packaging != "pom") {
        auto p = pom.find("<packaging>" + packaging + "</packaging>");
        if (p != std::string::npos) pom.replace(p, packaging.size() + 23, "<packaging>pom</packaging>");
    }
    return pom;
}

std::vector<std::string> gradle_includes(std::string_view settings) {
    std::vector<std::string> out;
    std::string text(settings);
    // Commentaires de ligne.
    text = std::regex_replace(text, std::regex(R"(//[^\n]*)"), "");
    static const std::regex include_re(R"(\binclude\s*\(?([^\n)]*)\)?)");
    static const std::regex str_re(R"re(["']([^"']+)["'])re");
    for (std::sregex_iterator it(text.begin(), text.end(), include_re), end; it != end; ++it) {
        const std::string args = (*it)[1].str();
        for (std::sregex_iterator s(args.begin(), args.end(), str_re); s != end; ++s) {
            std::string name = (*s)[1].str();
            if (!name.empty() && name.front() != ':') name = ":" + name;
            if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
        }
    }
    return out;
}

std::string gradle_root_name(std::string_view settings) {
    static const std::regex re(R"re(rootProject\.name\s*=\s*["']([^"']+)["'])re");
    std::cmatch m;
    if (std::regex_search(settings.data(), settings.data() + settings.size(), m, re)) return m[1].str();
    return {};
}

std::string gradle_add_include(std::string settings, std::string_view name, bool kts) {
    const std::string full = ":" + std::string(name);
    for (const auto& i : gradle_includes(settings)) {
        if (i == full) return settings;
    }
    if (!settings.empty() && settings.back() != '\n') settings += '\n';
    settings += kts ? "include(\"" + std::string(name) + "\")\n" : "include '" + std::string(name) + "'\n";
    return settings;
}

std::vector<TaskInfo> common_tasks(BuildTool tool) {
    if (tool == BuildTool::Maven) {
        return {{"clean", "clean", "delete"},     {"compile", "compile", "build"}, {"test", "test", "check"},
                {"package", "package", "storage"}, {"install", "install", "down"},  {"verify", "verify", "success"}};
    }
    return {{"clean", "clean", "delete"}, {"classes", "classes", "build"}, {"test", "test", "check"},
            {"build", "build", "storage"}, {"run", "run", "play"},          {"dependencies", "dependencies", "extensions"}};
}

TaskCommand task_command(const ProjectNode& node, std::string_view task, bool windows) {
    TaskCommand c;
    c.cwd = node.root.empty() ? node.dir : node.root;
    if (node.tool == BuildTool::Maven) {
        const fs::path wrapper = c.cwd / (windows ? "mvnw.cmd" : "mvnw");
        c.program = file_exists(wrapper) ? wrapper : fs::path(windows ? "mvn.cmd" : "mvn");
        c.args = {"-B"};
        if (node.dir.lexically_normal() != c.cwd.lexically_normal()) {
            c.args.push_back("-pl");
            c.args.push_back(generic_utf8(node.dir.lexically_relative(c.cwd)));
            c.args.push_back("-am");
        }
        c.args.emplace_back(task);
    } else {
        const fs::path wrapper = c.cwd / (windows ? "gradlew.bat" : "gradlew");
        c.program = file_exists(wrapper) ? wrapper : fs::path(windows ? "gradle.bat" : "gradle");
        c.args = {"--console=plain", node.gradle_path.empty() ? std::string(task) : node.gradle_path + ":" + std::string(task)};
    }
    return c;
}

bool valid_module_name(std::string_view name) {
    if (name.empty() || name.front() == '.' || name.front() == '-') return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    });
}

namespace {

std::string package_name(const NewModule& m) {
    if (!m.base_package.empty()) return m.base_package;
    std::string n;
    for (char c : m.name) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) n += c;
        else if (c >= 'A' && c <= 'Z') n += static_cast<char>(c - 'A' + 'a');
    }
    if (n.empty() || (n[0] >= '0' && n[0] <= '9')) n = "app" + n;
    return m.group + "." + n;
}

fs::path package_dir(const std::string& pkg) {
    std::string p = pkg;
    std::replace(p.begin(), p.end(), '.', '/');
    return path_from_utf8(p);
}

const char* kKotlinVersion = "2.2.21";

std::string main_source(const NewModule& m, const std::string& pkg) {
    if (m.kotlin) {
        return "package " + pkg + "\n\nfun main() {\n    println(\"Bonjour depuis " + m.name + " !\")\n}\n";
    }
    return "package " + pkg + ";\n\npublic class Main {\n    public static void main(String[] args) {\n        System.out.println(\"Bonjour depuis " +
           m.name + " !\");\n    }\n}\n";
}

fs::path src_dir(const NewModule& m, bool test = false) {
    return fs::path("src") / (test ? "test" : "main") / (m.kotlin ? "kotlin" : "java");
}

std::string maven_pom(const NewModule& m, std::string_view parent_pom) {
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<project xmlns=\"http://maven.apache.org/POM/4.0.0\"\n"
                      "         xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"\n"
                      "         xsi:schemaLocation=\"http://maven.apache.org/POM/4.0.0 https://maven.apache.org/xsd/maven-4.0.0.xsd\">\n"
                      "    <modelVersion>4.0.0</modelVersion>\n";
    if (!parent_pom.empty()) {
        out += "    <parent>\n        <groupId>" + maven_group_id(parent_pom) + "</groupId>\n        <artifactId>" +
               maven_artifact_id(parent_pom) + "</artifactId>\n        <version>" + maven_version(parent_pom) + "</version>\n    </parent>\n";
    } else {
        out += "    <groupId>" + m.group + "</groupId>\n";
    }
    out += "    <artifactId>" + m.name + "</artifactId>\n";
    if (parent_pom.empty()) out += "    <version>" + m.version + "</version>\n";
    out += "\n    <properties>\n        <maven.compiler.release>" + std::to_string(m.java_release) +
           "</maven.compiler.release>\n        <project.build.sourceEncoding>UTF-8</project.build.sourceEncoding>\n";
    if (m.kotlin) out += std::string("        <kotlin.version>") + kKotlinVersion + "</kotlin.version>\n";
    out += "    </properties>\n\n    <dependencies>\n";
    if (m.kotlin) {
        out += "        <dependency>\n            <groupId>org.jetbrains.kotlin</groupId>\n            <artifactId>kotlin-stdlib</artifactId>\n"
               "            <version>${kotlin.version}</version>\n        </dependency>\n";
    }
    out += "        <dependency>\n            <groupId>org.junit.jupiter</groupId>\n            <artifactId>junit-jupiter</artifactId>\n"
           "            <version>5.13.4</version>\n            <scope>test</scope>\n        </dependency>\n    </dependencies>\n";
    if (m.kotlin) {
        out += "\n    <build>\n        <sourceDirectory>src/main/kotlin</sourceDirectory>\n        <testSourceDirectory>src/test/kotlin</testSourceDirectory>\n"
               "        <plugins>\n            <plugin>\n                <groupId>org.jetbrains.kotlin</groupId>\n"
               "                <artifactId>kotlin-maven-plugin</artifactId>\n                <version>${kotlin.version}</version>\n"
               "                <executions>\n                    <execution><id>compile</id><goals><goal>compile</goal></goals></execution>\n"
               "                    <execution><id>test-compile</id><goals><goal>test-compile</goal></goals></execution>\n"
               "                </executions>\n                <configuration><jvmTarget>" +
               std::to_string(m.java_release) + "</jvmTarget></configuration>\n            </plugin>\n        </plugins>\n    </build>\n";
    }
    out += "</project>\n";
    return out;
}

std::string gradle_build(const NewModule& m, bool kts, bool application) {
    std::string out;
    if (kts) {
        out += "plugins {\n";
        out += m.kotlin ? std::string("    kotlin(\"jvm\") version \"") + kKotlinVersion + "\"\n" : "    java\n";
        if (application) out += "    application\n";
        out += "}\n\ngroup = \"" + m.group + "\"\nversion = \"" + m.version + "\"\n\nrepositories {\n    mavenCentral()\n}\n\n";
        out += "dependencies {\n    testImplementation(platform(\"org.junit:junit-bom:5.13.4\"))\n"
               "    testImplementation(\"org.junit.jupiter:junit-jupiter\")\n"
               "    testRuntimeOnly(\"org.junit.platform:junit-platform-launcher\")\n}\n\n";
        if (m.kotlin) {
            out += "kotlin {\n    jvmToolchain(" + std::to_string(m.java_release) + ")\n}\n\n";
        } else {
            out += "java {\n    toolchain {\n        languageVersion = JavaLanguageVersion.of(" + std::to_string(m.java_release) + ")\n    }\n}\n\n";
        }
        if (application) out += "application {\n    mainClass = \"" + package_name(m) + (m.kotlin ? ".MainKt" : ".Main") + "\"\n}\n\n";
        out += "tasks.test {\n    useJUnitPlatform()\n}\n";
    } else {
        out += "plugins {\n";
        out += m.kotlin ? std::string("    id 'org.jetbrains.kotlin.jvm' version '") + kKotlinVersion + "'\n" : "    id 'java'\n";
        if (application) out += "    id 'application'\n";
        out += "}\n\ngroup = '" + m.group + "'\nversion = '" + m.version + "'\n\nrepositories {\n    mavenCentral()\n}\n\n";
        out += "dependencies {\n    testImplementation platform('org.junit:junit-bom:5.13.4')\n"
               "    testImplementation 'org.junit.jupiter:junit-jupiter'\n"
               "    testRuntimeOnly 'org.junit.platform:junit-platform-launcher'\n}\n\n";
        if (m.kotlin) {
            out += "kotlin {\n    jvmToolchain(" + std::to_string(m.java_release) + ")\n}\n\n";
        } else {
            out += "java {\n    toolchain {\n        languageVersion = JavaLanguageVersion.of(" + std::to_string(m.java_release) + ")\n    }\n}\n\n";
        }
        if (application) out += "application {\n    mainClass = '" + package_name(m) + (m.kotlin ? ".MainKt" : ".Main") + "'\n}\n\n";
        out += "test {\n    useJUnitPlatform()\n}\n";
    }
    return out;
}

}  // namespace

std::vector<GeneratedFile> maven_module_files(const NewModule& m, std::string_view parent_pom) {
    const std::string pkg = package_name(m);
    const fs::path base = path_from_utf8(m.name);
    return {{base / "pom.xml", maven_pom(m, parent_pom)},
            {base / src_dir(m) / package_dir(pkg) / (m.kotlin ? "Main.kt" : "Main.java"), main_source(m, pkg)},
            {base / src_dir(m, true) / package_dir(pkg) / ".gitkeep", ""},
            {base / "src" / "main" / "resources" / ".gitkeep", ""}};
}

std::vector<GeneratedFile> gradle_module_files(const NewModule& m, bool kts) {
    const std::string pkg = package_name(m);
    const fs::path base = path_from_utf8(m.name);
    return {{base / (kts ? "build.gradle.kts" : "build.gradle"), gradle_build(m, kts, true)},
            {base / src_dir(m) / package_dir(pkg) / (m.kotlin ? "Main.kt" : "Main.java"), main_source(m, pkg)},
            {base / src_dir(m, true) / package_dir(pkg) / ".gitkeep", ""},
            {base / "src" / "main" / "resources" / ".gitkeep", ""}};
}

std::vector<GeneratedFile> new_project_files(BuildTool tool, const NewModule& m) {
    const std::string pkg = package_name(m);
    std::vector<GeneratedFile> files;
    if (tool == BuildTool::Maven) {
        files.push_back({"pom.xml", maven_pom(m, {})});
    } else {
        files.push_back({"settings.gradle.kts", "rootProject.name = \"" + m.name + "\"\n"});
        files.push_back({"build.gradle.kts", gradle_build(m, true, true)});
    }
    files.push_back({src_dir(m) / package_dir(pkg) / (m.kotlin ? "Main.kt" : "Main.java"), main_source(m, pkg)});
    files.push_back({src_dir(m, true) / package_dir(pkg) / ".gitkeep", ""});
    files.push_back({fs::path("src") / "main" / "resources" / ".gitkeep", ""});
    files.push_back({".gitignore", tool == BuildTool::Maven ? "target/\n.idea/\n*.iml\n" : ".gradle/\nbuild/\n.idea/\n*.iml\n"});
    return files;
}

}  // namespace eu::javamod
