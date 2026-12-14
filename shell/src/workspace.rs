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

/// Dossiers jamais affichés ni parcourus, quels que soient les Mods
/// (sorties de construction courantes, dépôts, réglages d'autres IDE). Les
/// Mods en ajoutent par `contributes.projectLayout.exclude`.
const IGNORED: &[&str] = &[".git", "target", "build", "node_modules", ".cache", ".idea", ".vs", "out", ".DS_Store"];

/// Organisation des projets déclarée par les Mods (`contributes.projectLayout`,
/// réunie par le Core) : fichiers qui marquent un module, racines de sources,
/// de tests et de ressources (motifs relatifs au module, segment par segment :
/// `*` et `{a,b}`), dossiers exclus. Vide sans Mod : arborescence simple.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ProjectLayout {
    pub module_markers: Vec<String>,
    pub source_roots: Vec<String>,
    pub test_roots: Vec<String>,
    pub resource_roots: Vec<String>,
    pub test_resource_roots: Vec<String>,
    pub exclude: Vec<String>,
}

static LAYOUT: std::sync::RwLock<ProjectLayout> = std::sync::RwLock::new(ProjectLayout {
    module_markers: Vec::new(),
    source_roots: Vec::new(),
    test_roots: Vec::new(),
    resource_roots: Vec::new(),
    test_resource_roots: Vec::new(),
    exclude: Vec::new(),
});

impl ProjectLayout {
    /// Depuis l'évènement `projectLayout` du Core.
    pub fn from_json(v: &serde_json::Value) -> Self {
        let list = |k: &str| v.get(k).and_then(|a| a.as_array()).map(|a| a.iter().filter_map(|x| x.as_str().map(str::to_string)).collect()).unwrap_or_default();
        Self {
            module_markers: list("moduleMarkers"),
            source_roots: list("sourceRoots"),
            test_roots: list("testRoots"),
            resource_roots: list("resourceRoots"),
            test_resource_roots: list("testResourceRoots"),
            exclude: list("exclude"),
        }
    }
}

/// Remplace l'organisation des projets ; true si elle a changé.
pub fn set_project_layout(layout: ProjectLayout) -> bool {
    let mut l = LAYOUT.write().unwrap_or_else(|e| e.into_inner());
    if *l == layout {
        return false;
    }
    *l = layout;
    true
}

/// Un segment de nom correspond-il au motif (`*`, `?`, `{a,b}`) ?
fn segment_matches(pattern: &str, name: &str) -> bool {
    if let (Some(open), Some(close)) = (pattern.find('{'), pattern.find('}')) {
        if open < close {
            let (head, tail) = (&pattern[..open], &pattern[close + 1..]);
            return pattern[open + 1..close].split(',').any(|alt| segment_matches(&format!("{head}{alt}{tail}"), name));
        }
    }
    fn go(p: &[u8], n: &[u8]) -> bool {
        match (p.first(), n.first()) {
            (None, None) => true,
            (Some(b'*'), _) => go(&p[1..], n) || (!n.is_empty() && go(p, &n[1..])),
            (Some(b'?'), Some(_)) => go(&p[1..], &n[1..]),
            (Some(a), Some(b)) if a == b => go(&p[1..], &n[1..]),
            _ => false,
        }
    }
    go(pattern.as_bytes(), name.as_bytes())
}

/// Les derniers dossiers de `dir` correspondent-ils au motif `a/b/c` ?
fn tail_matches(pattern: &str, dir: &Path) -> bool {
    let segs: Vec<&str> = pattern.split('/').filter(|s| !s.is_empty()).collect();
    let names: Vec<String> = dir.components().map(|c| c.as_os_str().to_string_lossy().into_owned()).collect();
    if segs.is_empty() || names.len() < segs.len() {
        return false;
    }
    segs.iter().zip(&names[names.len() - segs.len()..]).all(|(p, n)| segment_matches(p, n))
}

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
    /// Rôle du dossier dans l'organisation des projets (couleur de l'icône).
    pub role: FolderRole,
}

/// Rôle d'un dossier dans un projet (organisation déclarée par les Mods,
/// Maven ou Gradle pour le Mod Java), comme la vue Projet
/// d'IntelliJ : modules, racines de sources et de tests, ressources,
/// packages.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum FolderRole {
    #[default]
    Plain,
    /// Dossier qui contient un marqueur de module (pom.xml…).
    Module,
    Sources,
    Tests,
    Resources,
    TestResources,
    /// Sous-dossier d'une racine de sources.
    Package,
}

pub fn is_module_dir(dir: &Path) -> bool {
    LAYOUT.read().unwrap_or_else(|e| e.into_inner()).module_markers.iter().any(|f| dir.join(f).is_file())
}

/// Rôle d'un dossier d'après l'organisation déclarée par les Mods (les
/// tests sont cherchés avant les sources : `src/*/java` couvre aussi
/// `src/test/java`).
pub fn folder_role(dir: &Path) -> FolderRole {
    if is_module_dir(dir) {
        return FolderRole::Module;
    }
    let l = LAYOUT.read().unwrap_or_else(|e| e.into_inner());
    let any = |list: &[String]| list.iter().any(|p| tail_matches(p, dir));
    if any(&l.test_roots) {
        FolderRole::Tests
    } else if any(&l.source_roots) {
        FolderRole::Sources
    } else if any(&l.test_resource_roots) {
        FolderRole::TestResources
    } else if any(&l.resource_roots) {
        FolderRole::Resources
    } else {
        FolderRole::Plain
    }
}

/// Arborescence de l'espace de travail (un ou plusieurs dossiers), avec les
/// dossiers dépliés. Avec plusieurs dossiers, chacun est une ligne de
/// premier niveau (dépliée par défaut), comme les espaces de travail
/// multi-racines de VS Code.
pub struct FileTree {
    roots: Vec<PathBuf>,
    expanded: BTreeSet<PathBuf>,
    /// Vue Projet (façon NetBeans) : dans un module, les racines de sources
    /// déclarées par les Mods deviennent « Paquets sources » et les packages
    /// s'affichent à plat (`com.acme.banque`) au lieu des dossiers.
    project_view: bool,
    /// Dossiers racines repliés (plusieurs dossiers seulement).
    collapsed_roots: BTreeSet<PathBuf>,
}

impl FileTree {
    pub fn new(root: impl Into<PathBuf>) -> Self {
        Self { roots: vec![root.into()], expanded: BTreeSet::new(), collapsed_roots: BTreeSet::new(), project_view: false }
    }

    /// Dossier principal (le premier).
    pub fn root(&self) -> &Path {
        &self.roots[0]
    }

    pub fn roots(&self) -> &[PathBuf] {
        &self.roots
    }

    /// Remplace les dossiers de l'espace de travail (le premier reste le
    /// principal) ; les dossiers dépliés sont gardés.
    pub fn set_roots(&mut self, roots: Vec<PathBuf>) {
        if !roots.is_empty() {
            self.roots = roots;
        }
    }

    /// Dossier de l'espace de travail qui contient `path`.
    pub fn root_of(&self, path: &Path) -> Option<&Path> {
        self.roots.iter().filter(|r| path.starts_with(r)).max_by_key(|r| r.components().count()).map(PathBuf::as_path)
    }

    pub fn is_root(&self, path: &Path) -> bool {
        self.roots.iter().any(|r| r == path)
    }

    pub fn project_view(&self) -> bool {
        self.project_view
    }

    pub fn set_project_view(&mut self, on: bool) {
        self.project_view = on;
    }

    pub fn root_name(&self) -> String {
        folder_name(self.root())
    }

    /// Déplie les dossiers qui mènent à `path` (fichier ouvert).
    pub fn reveal(&mut self, path: &Path) {
        let Some(root) = self.root_of(path).map(Path::to_path_buf) else { return };
        self.collapsed_roots.remove(&root);
        let mut p = path.parent();
        while let Some(dir) = p {
            if !dir.starts_with(&root) || dir == root {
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

    pub fn is_multi_root(&self) -> bool {
        self.roots.len() > 1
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
        if self.is_multi_root() && self.is_root(dir) {
            if !self.collapsed_roots.remove(dir) {
                self.collapsed_roots.insert(dir.to_path_buf());
            }
            return;
        }
        if !self.expanded.remove(dir) {
            self.expanded.insert(dir.to_path_buf());
        }
    }

    /// Lignes visibles : dossiers d'abord, puis fichiers, par ordre
    /// alphabétique sans tenir compte de la casse.
    pub fn rows(&self) -> Vec<Row> {
        let mut out = Vec::new();
        if !self.is_multi_root() {
            self.walk(&self.roots[0], 0, false, &mut out);
            return out;
        }
        for root in &self.roots {
            let expanded = !self.collapsed_roots.contains(root);
            let role = if is_module_dir(root) { FolderRole::Module } else { FolderRole::Plain };
            out.push(Row { path: root.clone(), name: folder_name(root), depth: 0, is_dir: true, expanded, role });
            if expanded {
                self.walk(root, 1, false, &mut out);
            }
        }
        out
    }

    fn walk(&self, dir: &Path, depth: u32, in_sources: bool, out: &mut Vec<Row>) {
        // Vue Projet : racines de sources du module en tête, dossier qui les
        // contient (`src`) caché quand il ne contient rien d'autre.
        let mut hidden: Vec<PathBuf> = Vec::new();
        if self.project_view && !in_sources && is_module_dir(dir) {
            let roots = source_roots(dir);
            for (child, is_dir) in list_dir(dir) {
                if is_dir && roots.iter().any(|r| r.path.starts_with(&child)) && only_roots(&child, 1) {
                    hidden.push(child);
                }
            }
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
            if is_dir && hidden.contains(&path) {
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

/// Racines de sources, de tests et de ressources d'un module (jusqu'à
/// trois niveaux sous lui), dans l'ordre de NetBeans : sources, tests,
/// ressources, ressources de test. Plusieurs racines du même rôle sont
/// distinguées par le nom de leur dossier, puis par leur chemin.
fn source_roots(module: &Path) -> Vec<SourceRoot> {
    fn collect(dir: &Path, level: u32, out: &mut Vec<(PathBuf, FolderRole)>) {
        if level > 3 {
            return;
        }
        for (d, is_dir) in list_dir(dir) {
            if !is_dir {
                continue;
            }
            match folder_role(&d) {
                FolderRole::Module => {}
                FolderRole::Plain => collect(&d, level + 1, out),
                role => out.push((d, role)),
            }
        }
    }
    let mut found = Vec::new();
    collect(module, 1, &mut found);
    let base = |r: FolderRole| match r {
        FolderRole::Sources => "Paquets sources",
        FolderRole::Tests => "Paquets de test",
        FolderRole::Resources => "Ressources",
        _ => "Ressources de test",
    };
    let capitalized = |p: &Path| {
        let n = p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        let mut c = n.chars();
        c.next().map(|f| f.to_uppercase().chain(c).collect::<String>()).unwrap_or_default()
    };
    let mut roots: Vec<SourceRoot> = found
        .iter()
        .map(|(path, role)| {
            let same: Vec<&PathBuf> = found.iter().filter(|(_, r)| r == role).map(|(p, _)| p).collect();
            let mut label = base(*role).to_string();
            if same.len() > 1 {
                let name = capitalized(path);
                label = format!("{label} {name}");
                if same.iter().filter(|p| capitalized(p) == name).count() > 1 {
                    let rel = path.strip_prefix(module).unwrap_or(path).to_string_lossy().replace('\\', "/");
                    label = format!("{label} ({rel})");
                }
            }
            SourceRoot { path: path.clone(), label, role: *role }
        })
        .collect();
    let rank = |r: FolderRole| match r {
        FolderRole::Sources => 0,
        FolderRole::Tests => 1,
        FolderRole::Resources => 2,
        _ => 3,
    };
    roots.sort_by(|a, b| rank(a.role).cmp(&rank(b.role)).then_with(|| a.label.to_lowercase().cmp(&b.label.to_lowercase())));
    roots
}

/// Le dossier ne contient que des racines reconnues (comme `src` d'un
/// module Maven) : il peut disparaître de la vue Projet sans rien cacher.
fn only_roots(dir: &Path, level: u32) -> bool {
    list_dir(dir).iter().all(|(d, is_dir)| {
        *is_dir
            && match folder_role(d) {
                FolderRole::Module => false,
                FolderRole::Plain => level < 3 && only_roots(d, level + 1),
                _ => true,
            }
    })
}

fn folder_name(p: &Path) -> String {
    p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| p.display().to_string())
}

/// Les fichiers cachés (`.gitignore`, `.github`…) restent visibles : on les
/// crée et on les modifie dans l'IDE.
fn is_ignored(name: &str) -> bool {
    IGNORED.contains(&name) || LAYOUT.read().unwrap_or_else(|e| e.into_inner()).exclude.iter().any(|p| segment_matches(p, name))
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

// ── Espaces de travail ───────────────────────────────────────────────────

/// Extension des fichiers d'espace de travail.
pub const WORKSPACE_EXT: &str = "europa-workspace";

/// Espace de travail : un dossier seul, ou un fichier
/// `nom.europa-workspace` qui liste plusieurs dossiers (chemins relatifs au
/// fichier) :
///
/// ```json
/// { "folders": [{ "path": "api" }, { "path": "../site-web" }] }
/// ```
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WorkspaceSpec {
    /// Fichier de l'espace de travail ; `None` : un dossier ouvert seul.
    pub file: Option<PathBuf>,
    /// Dossiers, le principal en premier (jamais vide).
    pub folders: Vec<PathBuf>,
}

impl WorkspaceSpec {
    pub fn folder(dir: &Path) -> Self {
        Self { file: None, folders: vec![dir.to_path_buf()] }
    }

    pub fn is_workspace_file(p: &Path) -> bool {
        p.extension().is_some_and(|e| e.eq_ignore_ascii_case(WORKSPACE_EXT))
    }

    /// Lit un fichier d'espace de travail ; les dossiers absents sont
    /// ignorés. Sans dossier valide, le dossier du fichier sert de racine.
    pub fn load(file: &Path) -> Result<Self, String> {
        let text = fs::read_to_string(file).map_err(|e| format!("lecture de {} impossible : {e}", file.display()))?;
        let v: serde_json::Value = serde_json::from_str(&text).map_err(|e| format!("{} n'est pas un espace de travail valide (JSON : {e})", file.display()))?;
        let base = file.parent().unwrap_or(Path::new("."));
        let mut folders: Vec<PathBuf> = Vec::new();
        for f in v.get("folders").and_then(|f| f.as_array()).into_iter().flatten() {
            let Some(p) = f.get("path").and_then(|p| p.as_str()).or_else(|| f.as_str()) else { continue };
            let p = PathBuf::from(p);
            let p = canonical(&if p.is_absolute() { p } else { base.join(p) });
            if p.is_dir() && !folders.contains(&p) {
                folders.push(p);
            }
        }
        if folders.is_empty() {
            folders.push(canonical(base));
        }
        Ok(Self { file: Some(canonical(file)), folders })
    }

    /// Enregistre les dossiers dans `self.file` (chemins relatifs quand le
    /// dossier est sous celui du fichier, ou à côté) ; les autres clés du
    /// fichier sont gardées.
    pub fn save(&self) -> Result<(), String> {
        let Some(file) = &self.file else { return Err("aucun fichier d'espace de travail".into()) };
        let base = file.parent().map(canonical).unwrap_or_default();
        let mut v: serde_json::Value = fs::read_to_string(file).ok().and_then(|t| serde_json::from_str(&t).ok()).unwrap_or_else(|| serde_json::json!({}));
        let folders: Vec<serde_json::Value> = self.folders.iter().map(|f| serde_json::json!({ "path": relative_to(&base, f) })).collect();
        if !v.is_object() {
            v = serde_json::json!({});
        }
        v["folders"] = serde_json::Value::Array(folders);
        let text = serde_json::to_string_pretty(&v).unwrap_or_default() + "\n";
        if let Some(dir) = file.parent() {
            fs::create_dir_all(dir).map_err(|e| e.to_string())?;
        }
        fs::write(file, text).map_err(|e| format!("écriture de {} impossible : {e}", file.display()))
    }

    /// Nom affiché : celui du fichier (sans extension) ou du dossier.
    pub fn name(&self) -> String {
        match &self.file {
            Some(f) => f.file_stem().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default(),
            None => folder_name(&self.folders[0]),
        }
    }
}

/// `target` relatif à `base` (« api », « ../site »), absolu sinon.
fn relative_to(base: &Path, target: &Path) -> String {
    if let Ok(rest) = target.strip_prefix(base) {
        let r = rest.to_string_lossy().replace('\\', "/");
        return if r.is_empty() { ".".into() } else { r };
    }
    if let Some(parent) = base.parent() {
        if let Ok(rest) = target.strip_prefix(parent) {
            return format!("../{}", rest.to_string_lossy().replace('\\', "/"));
        }
    }
    target.display().to_string()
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
/// Copie `src` (fichier ou dossier, récursivement) dans `dir`, sans jamais
/// écraser : erreur « existe déjà » si le nom est pris. Renvoie la copie.
pub fn copy_into(src: &Path, dir: &Path) -> io::Result<PathBuf> {
    let name = src.file_name().ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "chemin sans nom"))?;
    let dest = dir.join(name);
    if dest.exists() {
        return Err(io::Error::new(io::ErrorKind::AlreadyExists, format!("« {} » existe déjà dans ce dossier", name.to_string_lossy())));
    }
    if src.is_dir() && dir.starts_with(src) {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "impossible de copier un dossier dans lui-même"));
    }
    copy_rec(src, &dest)?;
    Ok(dest)
}

fn copy_rec(src: &Path, dest: &Path) -> io::Result<()> {
    if src.is_dir() {
        fs::create_dir(dest)?;
        for e in fs::read_dir(src)? {
            let e = e?;
            copy_rec(&e.path(), &dest.join(e.file_name()))?;
        }
        Ok(())
    } else {
        fs::copy(src, dest).map(|_| ())
    }
}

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
    #[test]
    fn copy_into_copies_recursively_without_overwriting() {
        let base = std::env::temp_dir().join(format!("europa-copy-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let (src, dst) = (base.join("src"), base.join("dst"));
        std::fs::create_dir_all(src.join("a/b")).unwrap();
        std::fs::create_dir_all(&dst).unwrap();
        std::fs::write(src.join("a/b/f.txt"), "x").unwrap();
        let out = super::copy_into(&src.join("a"), &dst).unwrap();
        assert_eq!(std::fs::read_to_string(out.join("b/f.txt")).unwrap(), "x");
        assert_eq!(super::copy_into(&src.join("a"), &dst).unwrap_err().kind(), std::io::ErrorKind::AlreadyExists);
        assert!(super::copy_into(&src, &src.join("a")).is_err());
        let _ = std::fs::remove_dir_all(&base);
    }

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

    /// Organisation du Mod Java (manifeste) le temps d'un test ; les tests
    /// qui en dépendent passent l'un après l'autre.
    pub(crate) fn java_layout() -> impl Drop {
        static LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
        struct Guard(#[allow(dead_code)] std::sync::MutexGuard<'static, ()>);
        impl Drop for Guard {
            fn drop(&mut self) {
                set_project_layout(ProjectLayout::default());
            }
        }
        let g = Guard(LOCK.lock().unwrap_or_else(|e| e.into_inner()));
        let langs = "{java,kotlin,groovy,scala}";
        set_project_layout(ProjectLayout {
            module_markers: vec!["pom.xml".into(), "build.gradle".into(), "build.gradle.kts".into()],
            source_roots: vec![format!("src/*/{langs}")],
            test_roots: vec![format!("src/{{test,*Test,androidTest}}/{langs}")],
            resource_roots: vec!["src/*/resources".into()],
            test_resource_roots: vec!["src/{test,*Test,androidTest}/resources".into()],
            exclude: vec![".gradle".into(), ".kotlin".into()],
        });
        g
    }

    #[test]
    fn layout_patterns_match_folder_tails() {
        assert!(segment_matches("{java,kotlin}", "kotlin"));
        assert!(segment_matches("*Test", "integrationTest"));
        assert!(!segment_matches("{java,kotlin}", "scala"));
        assert!(tail_matches("src/*/java", Path::new("/p/app/src/main/java")));
        assert!(!tail_matches("src/*/java", Path::new("/p/app/lib/main/java")));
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
        let _layout = java_layout();
        let mut t = FileTree::new(m);
        t.set_project_view(true);
        let names = |t: &FileTree| t.rows().into_iter().map(|r| format!("{}{}", "  ".repeat(r.depth as usize), r.name)).collect::<Vec<_>>();
        assert_eq!(names(&t), ["Paquets sources Java", "Paquets sources Kotlin", "Paquets de test", "Ressources", "pom.xml"]);
        t.toggle(&m.join("src/main/java"));
        t.reveal(&m.join("src/main/java/com/example/Common.java"));
        assert_eq!(
            names(&t),
            [
                "Paquets sources Java",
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
    fn multi_root_tree_and_workspace_file() {
        let a = sample();
        let b = TempDir::new();
        fs::write(b.0.join("pom.xml"), "<project/>").unwrap();
        let _layout = java_layout();
        let ws_file = a.0.join("equipe.europa-workspace");
        let spec = WorkspaceSpec { file: Some(ws_file.clone()), folders: vec![canonical(&a.0), canonical(&b.0)] };
        spec.save().unwrap();
        let loaded = WorkspaceSpec::load(&ws_file).unwrap();
        assert_eq!(loaded.folders, spec.folders);
        assert_eq!(loaded.name(), "equipe");
        let text = fs::read_to_string(&ws_file).unwrap();
        assert!(text.contains("\"path\": \".\""), "{text}");

        let mut t = FileTree::new(loaded.folders[0].clone());
        t.set_roots(loaded.folders.clone());
        let rows = t.rows();
        // Chaque dossier est une ligne de premier niveau, dépliée.
        assert_eq!(rows.iter().filter(|r| r.depth == 0).count(), 2);
        assert!(rows[0].expanded && rows[0].is_dir);
        let second = rows.iter().position(|r| r.depth == 0 && r.path == loaded.folders[1]).unwrap();
        assert_eq!(rows[second].role, FolderRole::Module);
        t.toggle(&loaded.folders[1]);
        assert!(!t.rows().iter().any(|r| r.name == "pom.xml"));
        assert_eq!(t.root_of(&loaded.folders[1].join("x/y")), Some(loaded.folders[1].as_path()));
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
