//! Dossier ouvert : arborescence de l'explorateur, recherche dans les
//! fichiers, branche Git, langage d'un fichier.
//!
//! PROVISOIRE : ces lectures de disque appartiennent au Workspace du Core
//! (ADR 0001 : le shell ne porte pas de logique métier). Elles vivent ici le
//! temps que `core/workspace` et son API C existent ; l'interface n'appelle
//! que les fonctions publiques de ce module, qui deviendront des appels au
//! Core sans toucher aux vues.

use std::collections::BTreeSet;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};

/// Dossiers jamais affichés ni parcourus.
/// (`.settings`, `.classpath`, `.project` : fichiers Eclipse écrits par le
/// serveur Java ; `.gradle`, `.kotlin` : caches de Gradle et Kotlin.)
const IGNORED: &[&str] = &[
    ".git", "target", "build", "node_modules", ".cache", ".idea", ".vs", "out", ".DS_Store", ".gradle", ".kotlin", ".settings", ".classpath",
    ".project", ".factorypath",
];

/// Taille maximale d'un fichier ouvert ou fouillé (les gros fichiers
/// attendront le moteur d'édition du Core).
pub const MAX_FILE_SIZE: u64 = 2 * 1024 * 1024;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Row {
    pub path: PathBuf,
    pub name: String,
    pub depth: u32,
    pub is_dir: bool,
    pub expanded: bool,
    /// Rôle du dossier dans un projet Maven ou Gradle (couleur de l'icône).
    pub role: FolderRole,
}

/// Rôle d'un dossier dans un projet Maven ou Gradle, comme la vue Projet
/// d'IntelliJ : modules, racines de sources et de tests, ressources,
/// packages.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum FolderRole {
    #[default]
    Plain,
    /// Dossier avec un pom.xml ou un build.gradle(.kts).
    Module,
    Sources,
    Tests,
    Resources,
    TestResources,
    /// Sous-dossier d'une racine de sources.
    Package,
}

const SOURCE_DIRS: &[&str] = &["java", "kotlin", "groovy", "scala"];

pub fn is_module_dir(dir: &Path) -> bool {
    ["pom.xml", "build.gradle", "build.gradle.kts"].iter().any(|f| dir.join(f).is_file())
}

/// Rôle d'un dossier d'après les conventions Maven et Gradle
/// (`src/main/java`, `src/test/kotlin`, `src/main/resources`…).
pub fn folder_role(dir: &Path) -> FolderRole {
    if is_module_dir(dir) {
        return FolderRole::Module;
    }
    let name = |p: Option<&Path>| p.and_then(Path::file_name).map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let (me, parent) = (name(Some(dir)), dir.parent());
    if name(parent.and_then(Path::parent)) != "src" {
        return FolderRole::Plain;
    }
    let set = name(parent);
    let test = set == "test" || set.ends_with("Test") || set == "androidTest";
    match me.as_str() {
        n if SOURCE_DIRS.contains(&n) => if test { FolderRole::Tests } else { FolderRole::Sources },
        "resources" => if test { FolderRole::TestResources } else { FolderRole::Resources },
        _ => FolderRole::Plain,
    }
}

/// Arborescence du dossier ouvert, avec les dossiers dépliés.
pub struct FileTree {
    root: PathBuf,
    expanded: BTreeSet<PathBuf>,
    /// Vue Projet (édition Café, façon NetBeans) : dans un module Maven ou
    /// Gradle, `src/main/java` devient « Paquets sources » et les packages
    /// s'affichent à plat (`com.acme.banque`) au lieu des dossiers.
    project_view: bool,
}

impl FileTree {
    pub fn new(root: impl Into<PathBuf>) -> Self {
        Self { root: root.into(), expanded: BTreeSet::new(), project_view: false }
    }

    pub fn root(&self) -> &Path {
        &self.root
    }

    pub fn project_view(&self) -> bool {
        self.project_view
    }

    pub fn set_project_view(&mut self, on: bool) {
        self.project_view = on;
    }

    pub fn root_name(&self) -> String {
        self.root
            .file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_else(|| self.root.display().to_string())
    }

    /// Déplie les dossiers qui mènent à `path` (fichier ouvert).
    pub fn reveal(&mut self, path: &Path) {
        let mut p = path.parent();
        while let Some(dir) = p {
            if !dir.starts_with(&self.root) || dir == self.root {
                break;
            }
            self.expanded.insert(dir.to_path_buf());
            p = dir.parent();
        }
    }

    /// Déplie `dir` (et ses parents).
    pub fn expand(&mut self, dir: &Path) {
        self.reveal(&dir.join("_"));
    }

    pub fn collapse_all(&mut self) {
        self.expanded.clear();
    }

    /// Suit un renommage : les dossiers dépliés sous `from` passent sous `to`.
    pub fn renamed(&mut self, from: &Path, to: &Path) {
        let moved: Vec<PathBuf> = self.expanded.iter().filter(|p| p.starts_with(from)).cloned().collect();
        for p in moved {
            self.expanded.remove(&p);
            if let Ok(rest) = p.strip_prefix(from) {
                self.expanded.insert(to.join(rest));
            }
        }
    }

    /// Oublie les dossiers supprimés.
    pub fn removed(&mut self, path: &Path) {
        self.expanded.retain(|p| !p.starts_with(path));
    }

    pub fn toggle(&mut self, dir: &Path) {
        if !self.expanded.remove(dir) {
            self.expanded.insert(dir.to_path_buf());
        }
    }

    /// Lignes visibles : dossiers d'abord, puis fichiers, par ordre
    /// alphabétique sans tenir compte de la casse.
    pub fn rows(&self) -> Vec<Row> {
        let mut out = Vec::new();
        self.walk(&self.root, 0, false, &mut out);
        out
    }

    fn walk(&self, dir: &Path, depth: u32, in_sources: bool, out: &mut Vec<Row>) {
        // Vue Projet : racines de sources du module en tête, `src` caché
        // quand il ne contient rien d'autre.
        let mut hide_src = false;
        if self.project_view && !in_sources && is_module_dir(dir) {
            let roots = source_roots(dir);
            hide_src = !roots.is_empty() && src_is_standard(dir);
            for r in roots {
                let expanded = self.expanded.contains(&r.path);
                out.push(Row { name: r.label, path: r.path.clone(), depth, is_dir: true, expanded, role: r.role });
                if expanded {
                    match r.role {
                        FolderRole::Sources | FolderRole::Tests => self.walk_packages(&r.path, depth + 1, out),
                        _ => self.walk(&r.path, depth + 1, false, out),
                    }
                }
            }
        }
        for (mut path, is_dir) in list_dir(dir) {
            if hide_src && is_dir && path.file_name().is_some_and(|n| n == "src") {
                continue;
            }
            let mut name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            let mut role = if is_dir { folder_role(&path) } else { FolderRole::Plain };
            if is_dir && in_sources && role == FolderRole::Plain {
                role = FolderRole::Package;
                // Packages intermédiaires vides fusionnés : « com.acme.banque ».
                loop {
                    let entries = list_dir(&path);
                    match entries.as_slice() {
                        [(only, true)] => {
                            name.push('.');
                            name.push_str(&only.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default());
                            path = only.clone();
                        }
                        _ => break,
                    }
                }
            }
            let expanded = is_dir && self.expanded.contains(&path);
            out.push(Row { name, path: path.clone(), depth, is_dir, expanded, role });
            if expanded {
                let sources = matches!(role, FolderRole::Sources | FolderRole::Tests | FolderRole::Package);
                self.walk(&path, depth + 1, sources, out);
            }
        }
    }
}

impl FileTree {
    /// Contenu d'une racine de sources en vue Projet : un package par
    /// dossier qui contient des fichiers (ou vide, tout juste créé), nommé
    /// `com.acme.banque` ; ses fichiers dessous quand il est déplié ; puis
    /// les fichiers du package par défaut.
    fn walk_packages(&self, root: &Path, depth: u32, out: &mut Vec<Row>) {
        let mut packages = Vec::new();
        collect_packages(root, root, 0, &mut packages);
        packages.sort_by_key(|(name, _)| name.to_lowercase());
        for (name, path) in packages {
            let expanded = self.expanded.contains(&path);
            out.push(Row { name, path: path.clone(), depth, is_dir: true, expanded, role: FolderRole::Package });
            if expanded {
                push_files(&path, depth + 1, out);
            }
        }
        push_files(root, depth, out);
    }
}

fn push_files(dir: &Path, depth: u32, out: &mut Vec<Row>) {
    for (path, is_dir) in list_dir(dir) {
        if !is_dir {
            let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            out.push(Row { name, path, depth, is_dir: false, expanded: false, role: FolderRole::Plain });
        }
    }
}

fn collect_packages(root: &Path, dir: &Path, level: u32, out: &mut Vec<(String, PathBuf)>) {
    if level > 32 {
        return;
    }
    for (path, is_dir) in list_dir(dir) {
        if !is_dir {
            continue;
        }
        let entries = list_dir(&path);
        if entries.is_empty() || entries.iter().any(|(_, d)| !d) {
            let name = path
                .strip_prefix(root)
                .map(|r| r.components().map(|c| c.as_os_str().to_string_lossy().into_owned()).collect::<Vec<_>>().join("."))
                .unwrap_or_default();
            out.push((name, path.clone()));
        }
        collect_packages(root, &path, level + 1, out);
    }
}

/// Racine de sources, de tests ou de ressources d'un module, avec son nom
/// en vue Projet.
struct SourceRoot {
    path: PathBuf,
    label: String,
    role: FolderRole,
}

/// Racines `src/<ensemble>/<langage|resources>` d'un module, dans l'ordre
/// de NetBeans : sources, tests, ressources, ressources de test.
fn source_roots(module: &Path) -> Vec<SourceRoot> {
    let mut roots = Vec::new();
    for (set, set_is_dir) in list_dir(&module.join("src")) {
        if !set_is_dir {
            continue;
        }
        let set_name = set.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        for (dir, is_dir) in list_dir(&set) {
            let role = if is_dir { folder_role(&dir) } else { FolderRole::Plain };
            let base = match role {
                FolderRole::Sources => "Paquets sources",
                FolderRole::Tests => "Paquets de test",
                FolderRole::Resources => "Ressources",
                FolderRole::TestResources => "Ressources de test",
                _ => continue,
            };
            let mut label = base.to_string();
            let lang = dir.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            if matches!(role, FolderRole::Sources | FolderRole::Tests) && lang != "java" {
                let mut c = lang.chars();
                if let Some(first) = c.next() {
                    label.push(' ');
                    label.extend(first.to_uppercase());
                    label.push_str(c.as_str());
                }
            }
            if set_name != "main" && set_name != "test" {
                label.push_str(&format!(" ({set_name})"));
            }
            roots.push(SourceRoot { path: dir, label, role });
        }
    }
    let rank = |r: FolderRole| match r {
        FolderRole::Sources => 0,
        FolderRole::Tests => 1,
        FolderRole::Resources => 2,
        _ => 3,
    };
    roots.sort_by(|a, b| rank(a.role).cmp(&rank(b.role)).then_with(|| a.label.to_lowercase().cmp(&b.label.to_lowercase())));
    roots
}

/// `src` ne contient que des racines reconnues : il peut disparaître de la
/// vue Projet sans rien cacher.
fn src_is_standard(module: &Path) -> bool {
    list_dir(&module.join("src")).iter().all(|(set, is_dir)| {
        *is_dir && list_dir(set).iter().all(|(dir, d)| *d && folder_role(dir) != FolderRole::Plain && folder_role(dir) != FolderRole::Module)
    })
}

/// Les fichiers cachés (`.gitignore`, `.github`…) restent visibles : on les
/// crée et on les modifie dans l'IDE.
fn is_ignored(name: &str) -> bool {
    IGNORED.contains(&name)
}

/// Entrées d'un dossier (chemin, est un dossier), triées.
fn list_dir(dir: &Path) -> Vec<(PathBuf, bool)> {
    let Ok(rd) = fs::read_dir(dir) else { return Vec::new() };
    let mut v: Vec<(PathBuf, bool)> = rd
        .flatten()
        .filter(|e| !is_ignored(&e.file_name().to_string_lossy()))
        .map(|e| {
            let is_dir = e.file_type().map(|t| t.is_dir()).unwrap_or(false);
            (e.path(), is_dir)
        })
        .collect();
    v.sort_by(|a, b| {
        b.1.cmp(&a.1).then_with(|| {
            let n = |p: &Path| p.file_name().map(|n| n.to_string_lossy().to_lowercase()).unwrap_or_default();
            n(&a.0).cmp(&n(&b.0))
        })
    });
    v
}

// ── Opérations de fichiers ───────────────────────────────────────────────

/// Caractères refusés dans un nom (Windows est le plus strict ; on applique
/// la même règle partout pour que les projets restent portables).
const FORBIDDEN: &[char] = &['<', '>', ':', '"', '|', '?', '*', '\\'];
const RESERVED: &[&str] = &["CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "LPT1", "LPT2", "LPT3"];

/// Vérifie un nom saisi dans l'explorateur. Les « / » créent des
/// sous-dossiers (`src/main.cpp`) quand `allow_subdirs` est vrai.
pub fn check_name(name: &str, allow_subdirs: bool) -> Result<(), String> {
    let name = name.trim();
    if name.is_empty() {
        return Err("Le nom ne peut pas être vide.".into());
    }
    if !allow_subdirs && name.contains('/') {
        return Err("Le nom ne peut pas contenir « / ».".into());
    }
    for part in name.split('/') {
        if part.is_empty() || part == "." || part == ".." {
            return Err(format!("« {name} » n'est pas un nom valide."));
        }
        if let Some(c) = part.chars().find(|c| FORBIDDEN.contains(c) || c.is_control()) {
            return Err(format!("Le caractère « {c} » n'est pas autorisé dans un nom de fichier."));
        }
        if part.ends_with('.') || part.ends_with(' ') {
            return Err("Un nom ne peut pas finir par un point ou une espace.".into());
        }
        let stem = part.split('.').next().unwrap_or_default().to_ascii_uppercase();
        if RESERVED.contains(&stem.as_str()) {
            return Err(format!("« {part} » est un nom réservé par Windows."));
        }
    }
    Ok(())
}

fn exists_error(path: &Path) -> io::Error {
    let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    io::Error::new(io::ErrorKind::AlreadyExists, format!("« {name} » existe déjà à cet emplacement"))
}

/// Crée un fichier (et ses dossiers parents) ; échoue s'il existe déjà.
pub fn create_file(path: &Path, contents: &str) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let mut f = fs::OpenOptions::new().write(true).create_new(true).open(path).map_err(|e| match e.kind() {
        io::ErrorKind::AlreadyExists => exists_error(path),
        _ => e,
    })?;
    io::Write::write_all(&mut f, contents.as_bytes())
}

/// Crée un dossier (et ses parents) ; échoue s'il existe déjà.
pub fn create_dir(path: &Path) -> io::Result<()> {
    if path.exists() {
        return Err(exists_error(path));
    }
    fs::create_dir_all(path)
}

/// Renomme ou déplace `from` en `to` ; refuse d'écraser un autre élément
/// (un simple changement de casse reste permis sur les disques qui
/// l'ignorent, Windows et macOS).
pub fn rename(from: &Path, to: &Path) -> io::Result<()> {
    if to.starts_with(from) && to != from {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "un dossier ne peut pas être déplacé dans lui-même"));
    }
    let case_only = from.parent() == to.parent()
        && from.file_name().map(|n| n.to_string_lossy().to_lowercase()) == to.file_name().map(|n| n.to_string_lossy().to_lowercase());
    if to.exists() && !case_only {
        return Err(exists_error(to));
    }
    if let Some(parent) = to.parent() {
        fs::create_dir_all(parent)?;
    }
    fs::rename(from, to)
}

/// Tous les fichiers du dossier (hors dossiers ignorés), au plus `limit`.
pub fn all_files(root: &Path, limit: usize) -> Vec<PathBuf> {
    let mut out = Vec::new();
    let mut stack = vec![root.to_path_buf()];
    while let Some(dir) = stack.pop() {
        for (p, is_dir) in list_dir(&dir) {
            if is_dir {
                stack.push(p);
            } else {
                out.push(p);
                if out.len() >= limit {
                    return out;
                }
            }
        }
    }
    out.sort();
    out
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SearchHit {
    pub path: PathBuf,
    /// Numéro de ligne, à partir de 1.
    pub line: usize,
    pub text: String,
}

/// Recherche `needle` (sans tenir compte de la casse) dans les fichiers texte
/// du dossier ; au plus `limit` résultats.
pub fn search(root: &Path, needle: &str, limit: usize) -> Vec<SearchHit> {
    let needle = needle.trim().to_lowercase();
    if needle.is_empty() {
        return Vec::new();
    }
    let mut hits = Vec::new();
    for path in all_files(root, 5000) {
        let Ok(text) = read_text(&path) else { continue };
        for (i, line) in text.lines().enumerate() {
            if line.to_lowercase().contains(&needle) {
                hits.push(SearchHit { path: path.clone(), line: i + 1, text: line.trim().chars().take(120).collect() });
                if hits.len() >= limit {
                    return hits;
                }
            }
        }
    }
    hits
}

/// Lit un fichier texte UTF-8 de taille raisonnable.
pub fn read_text(path: &Path) -> io::Result<String> {
    let meta = fs::metadata(path)?;
    if meta.len() > MAX_FILE_SIZE {
        return Err(io::Error::other(format!("fichier trop volumineux ({} Kio)", meta.len() / 1024)));
    }
    let bytes = fs::read(path)?;
    if bytes.iter().take(8000).any(|b| *b == 0) {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "fichier binaire"));
    }
    String::from_utf8(bytes).map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "fichier non UTF-8"))
}

pub fn write_text(path: &Path, text: &str) -> io::Result<()> {
    fs::write(path, text)
}

/// Branche Git courante (lecture de `.git/HEAD`, sans dépendance).
pub fn git_branch(root: &Path) -> Option<String> {
    let head = fs::read_to_string(root.join(".git").join("HEAD")).ok()?;
    let head = head.trim();
    match head.strip_prefix("ref: refs/heads/") {
        Some(b) => Some(b.to_string()),
        None => Some(head.chars().take(7).collect()),
    }
}

/// Nom du langage affiché dans la barre d'état.
/// Identifiant de langage (LSP, activation `onLanguage:` des Mods).
pub fn language_id(path: &Path) -> &'static str {
    let name = path.file_name().map(|n| n.to_string_lossy().to_lowercase()).unwrap_or_default();
    if name == "cmakelists.txt" {
        return "cmake";
    }
    if name == "dockerfile" || name.starts_with("dockerfile.") || name.ends_with(".dockerfile") {
        return "dockerfile";
    }
    match path.extension().map(|e| e.to_string_lossy().to_lowercase()).as_deref() {
        Some("c" | "h") => "c",
        Some("cpp" | "cc" | "cxx" | "hpp" | "hh" | "hxx" | "ipp") => "cpp",
        Some("rs") => "rust",
        Some("cs") => "csharp",
        Some("py") => "python",
        Some("js" | "mjs" | "cjs") => "javascript",
        Some("ts") => "typescript",
        Some("tsx") => "typescriptreact",
        Some("json") => "json",
        Some("jsonc") => "jsonc",
        Some("toml") => "toml",
        Some("yml" | "yaml") => "yaml",
        Some("md") => "markdown",
        Some("cmake") => "cmake",
        Some("sh" | "bash") => "shellscript",
        Some("html" | "htm") => "html",
        Some("css") => "css",
        Some("scss") => "scss",
        Some("less") => "less",
        Some("xml" | "xaml") => "xml",
        Some("java") => "java",
        Some("kt" | "kts") => "kotlin",
        Some("gradle") => "groovy",
        Some("properties") => "properties",
        _ => "plaintext",
    }
}

pub fn language(path: &Path) -> &'static str {
    let name = path.file_name().map(|n| n.to_string_lossy().to_lowercase()).unwrap_or_default();
    if name == "cmakelists.txt" {
        return "CMake";
    }
    match path.extension().map(|e| e.to_string_lossy().to_lowercase()).as_deref() {
        Some("c" | "h") => "C",
        Some("cpp" | "cc" | "cxx" | "hpp" | "hh" | "hxx" | "ipp") => "C++",
        Some("rs") => "Rust",
        Some("cs") => "C#",
        Some("py") => "Python",
        Some("js" | "mjs" | "cjs") => "JavaScript",
        Some("ts" | "tsx") => "TypeScript",
        Some("json" | "jsonc") => "JSON",
        Some("toml") => "TOML",
        Some("yml" | "yaml") => "YAML",
        Some("md") => "Markdown",
        Some("cmake") => "CMake",
        Some("sh" | "bash") => "Shell",
        Some("html" | "htm") => "HTML",
        Some("css") => "CSS",
        Some("xml" | "xaml") => "XML",
        Some("java") => "Java",
        Some("kt" | "kts") => "Kotlin",
        Some("gradle") => "Groovy",
        Some("properties") => "Properties",
        _ => "Texte brut",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    use crate::testutil::TempDir;

    fn sample() -> TempDir {
        let d = TempDir::new();
        fs::create_dir_all(d.0.join("src/ui")).unwrap();
        fs::create_dir_all(d.0.join("target/debug")).unwrap();
        fs::create_dir_all(d.0.join(".git")).unwrap();
        fs::write(d.0.join(".git/HEAD"), "ref: refs/heads/phase1/shell\n").unwrap();
        fs::write(d.0.join("README.md"), "# Titre\nBonjour Europa\n").unwrap();
        fs::write(d.0.join("src/main.rs"), "fn main() {\n    println!(\"europa\");\n}\n").unwrap();
        fs::write(d.0.join("src/ui/mod.rs"), "// vide\n").unwrap();
        fs::write(d.0.join("target/debug/x"), "europa").unwrap();
        d
    }

    #[test]
    fn tree_lists_dirs_first_and_expands() {
        let d = sample();
        let mut t = FileTree::new(&d.0);
        let names: Vec<_> = t.rows().into_iter().map(|r| r.name).collect();
        assert_eq!(names, ["src", "README.md"]);
        t.toggle(&d.0.join("src"));
        let rows = t.rows();
        let names: Vec<_> = rows.iter().map(|r| (r.name.as_str(), r.depth)).collect();
        assert_eq!(names, [("src", 0), ("ui", 1), ("main.rs", 1), ("README.md", 0)]);
        assert!(rows[0].expanded);
        t.toggle(&d.0.join("src"));
        assert_eq!(t.rows().len(), 2);
    }

    #[test]
    fn project_view_shows_packages_not_folders() {
        let d = TempDir::new();
        let m = &d.0;
        fs::write(m.join("pom.xml"), "<project/>").unwrap();
        fs::create_dir_all(m.join("src/main/java/com/example")).unwrap();
        fs::create_dir_all(m.join("src/main/java/com/acme/banque")).unwrap();
        fs::create_dir_all(m.join("src/main/kotlin/com/example")).unwrap();
        fs::create_dir_all(m.join("src/main/resources")).unwrap();
        fs::create_dir_all(m.join("src/test/java/com/example")).unwrap();
        fs::write(m.join("src/main/java/com/example/Common.java"), "").unwrap();
        fs::write(m.join("src/main/java/com/acme/Compte.java"), "").unwrap();
        fs::write(m.join("src/main/java/com/acme/banque/Banque.java"), "").unwrap();
        fs::write(m.join("src/main/java/Main.java"), "").unwrap();
        fs::write(m.join("src/main/kotlin/com/example/Util.kt"), "").unwrap();
        fs::write(m.join("src/main/resources/app.properties"), "").unwrap();
        fs::write(m.join("src/test/java/com/example/CommonTest.java"), "").unwrap();
        let mut t = FileTree::new(m);
        t.set_project_view(true);
        let names = |t: &FileTree| t.rows().into_iter().map(|r| format!("{}{}", "  ".repeat(r.depth as usize), r.name)).collect::<Vec<_>>();
        assert_eq!(names(&t), ["Paquets sources", "Paquets sources Kotlin", "Paquets de test", "Ressources", "pom.xml"]);
        t.toggle(&m.join("src/main/java"));
        t.reveal(&m.join("src/main/java/com/example/Common.java"));
        assert_eq!(
            names(&t),
            [
                "Paquets sources",
                "  com.acme",
                "  com.acme.banque",
                "  com.example",
                "    Common.java",
                "  Main.java",
                "Paquets sources Kotlin",
                "Paquets de test",
                "Ressources",
                "pom.xml"
            ]
        );
        let row = t.rows().into_iter().find(|r| r.name == "com.acme.banque").unwrap();
        assert_eq!((row.path, row.role), (m.join("src/main/java/com/acme/banque"), FolderRole::Package));
        // Vue fichiers : l'arborescence réelle revient.
        t.set_project_view(false);
        assert_eq!(t.rows()[0].name, "src");
        // Un dossier inconnu sous src le laisse visible.
        t.set_project_view(true);
        fs::create_dir_all(m.join("src/docs")).unwrap();
        fs::write(m.join("src/docs/notes.txt"), "").unwrap();
        assert!(t.rows().iter().any(|r| r.name == "src" && r.depth == 0));
    }

    #[test]
    fn search_is_case_insensitive_and_skips_ignored() {
        let d = sample();
        let hits = search(&d.0, "EUROPA", 10);
        let files: Vec<_> = hits.iter().map(|h| h.path.file_name().unwrap().to_string_lossy().into_owned()).collect();
        assert_eq!(files.len(), 2);
        assert!(files.contains(&"README.md".to_string()) && files.contains(&"main.rs".to_string()));
        assert!(hits.iter().any(|h| h.line == 2));
        assert!(search(&d.0, "  ", 10).is_empty());
    }

    #[test]
    fn git_branch_and_language() {
        let d = sample();
        assert_eq!(git_branch(&d.0).as_deref(), Some("phase1/shell"));
        assert_eq!(language(Path::new("a/CMakeLists.txt")), "CMake");
        assert_eq!(language(Path::new("x.HPP")), "C++");
    }

    #[test]
    fn binary_files_are_refused() {
        let d = sample();
        let p = d.0.join("bin");
        fs::write(&p, [0u8, 1, 2]).unwrap();
        assert!(read_text(&p).is_err());
    }
}

/// Chemin canonique sans le préfixe `\\?\` que Windows ajoute
/// (`C:\x` plutôt que `\\?\C:\x`) : plus lisible, et accepté par tous les
/// programmes. Les chemins réseau `\\?\UNC\…` sont gardés tels quels.
pub fn canonical(p: &Path) -> PathBuf {
    let c = p.canonicalize().unwrap_or_else(|_| p.to_path_buf());
    strip_verbatim(c)
}

fn strip_verbatim(p: PathBuf) -> PathBuf {
    let stripped = match p.to_string_lossy().strip_prefix(r"\\?\") {
        Some(rest) if !rest.starts_with(r"UNC\") && rest.as_bytes().get(1) == Some(&b':') => Some(PathBuf::from(rest)),
        _ => None,
    };
    stripped.unwrap_or(p)
}

#[cfg(test)]
mod canonical_tests {
    use super::*;

    #[test]
    fn verbatim_prefix_is_removed() {
        assert_eq!(strip_verbatim(PathBuf::from(r"\\?\C:\Users\ib\x")), PathBuf::from(r"C:\Users\ib\x"));
        assert_eq!(strip_verbatim(PathBuf::from(r"\\?\UNC\srv\x")), PathBuf::from(r"\\?\UNC\srv\x"));
        assert_eq!(strip_verbatim(PathBuf::from("/home/x")), PathBuf::from("/home/x"));
    }
}
