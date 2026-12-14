//! Barre latérale : sélecteur de vue (icônes, comme le navigateur de Xcode
//! ou la barre d'activité de VS Code) et ses vues — Explorateur, Recherche,
//! Contrôle de code source, Exécution, Mods.

use std::cell::{Cell, RefCell};
use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::Value;

use super::mod_views::{self, ModView, ViewAction};
use crate::workspace::{self, FileTree, FolderRole, Row, SearchHit};

/// Commande de l'explorateur, exécutée par le workbench (dialogues,
/// éditeurs ouverts) : voir `ui/files.rs`.
#[derive(Clone, Debug, PartialEq)]
pub enum ExplorerCommand {
    /// Nouveau fichier dans ce dossier.
    NewFile(PathBuf),
    NewFolder(PathBuf),
    Open(PathBuf),
    Rename(PathBuf),
    /// Déplacer vers un autre dossier (avec refactorisation).
    Move(PathBuf),
    Delete(PathBuf),
    /// Montrer dans l'Explorateur, le Finder ou Fichiers.
    Reveal(PathBuf),
    /// Ajouter un dossier à l'espace de travail.
    AddFolder,
    /// Retirer un dossier de l'espace de travail (rien n'est supprimé).
    RemoveFolder(PathBuf),
    /// Fichier lancé ou débogué par F5 (configuration d'exécution).
    SetRunTarget(PathBuf),
    /// Commande d'un Mod (menu « explorer/context ») sur ce chemin.
    ModCommand(String, PathBuf),
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum View {
    Explorer,
    Search,
    SourceControl,
    Run,
    Mods,
}

/// Conteneur de vues fourni par les Mods : la page Contrôle de code source
/// (« scm ») ou une page ajoutée à la barre (« docker », « intelligence »…).
struct Container {
    id: String,
    title: String,
    page_index: usize,
    page: VBoxLayout,
    placeholder: Option<VBoxLayout>,
    views: Vec<(String, Rc<ModView>)>,
}

/// État d'un Mod, pour la page Mods.
#[derive(Clone, Debug, PartialEq)]
pub struct ModInfo {
    pub id: String,
    pub name: String,
    pub version: String,
    pub description: String,
    pub state: String,
    pub error: String,
    /// Raison de l'activation (« pom.xml », « java »…).
    pub activated_by: String,
    /// Évènements d'activation du manifeste.
    pub activation: Vec<String>,
    /// Description complète donnée par le Core (permissions, services,
    /// dépendances, processus, trace…).
    pub raw: Value,
}

const VIEWS: [(View, StandardIcon, &str); 5] = [
    (View::Explorer, StandardIcon::Document, "Explorateur"),
    (View::Search, StandardIcon::Search, "Recherche"),
    (View::SourceControl, StandardIcon::Branch, "Contrôle de code source"),
    (View::Run, StandardIcon::Bug, "Exécution et débogage"),
    (View::Mods, StandardIcon::Extensions, "Mods"),
];

pub struct Sidebar {
    pub root: VBoxLayout,
    /// Sélecteur de vue (une icône par vue), en haut du volet de gauche.
    pub bar: HBoxLayout,
    current: Cell<usize>,
    /// Clic sur la vue déjà affichée, ou sur une vue quand la barre est
    /// masquée : afficher ou masquer la barre latérale.
    pub toggle_requested: Signal<()>,
    buttons: RefCell<Vec<PushButton>>,
    titles: RefCell<Vec<String>>,
    pages: StackedWidget,
    title: Label,
    /// Boutons de l'explorateur (nouveau fichier, dossier…), à droite du titre.
    explorer_tools: HBoxLayout,
    visible: Cell<bool>,
    // Explorateur
    tree: RefCell<FileTree>,
    rows: RefCell<Vec<Row>>,
    filter: RefCell<String>,
    explorer: ListWidget,
    /// Dernier élément choisi dans l'explorateur (cible de « Nouveau
    /// fichier », de F2…).
    focus: RefCell<Option<PathBuf>>,
    /// Nom de l'espace de travail (titre de l'explorateur).
    workspace_name: RefCell<String>,
    /// Relecture périodique du disque (fichiers créés hors de l'IDE).
    watch: Timer,
    // Recherche
    query: LineEdit,
    search_results: ListWidget,
    hits: RefCell<Vec<SearchHit>>,
    search_summary: Label,
    // Contrôle de code source et conteneurs des Mods
    branch_label: Label,
    containers: RefCell<Vec<Container>>,
    // Mods
    mods_list: ListWidget,
    mods: RefCell<Vec<ModInfo>>,
    mod_detail: Label,
    mod_toggle: PushButton,
    mod_trace: PushButton,
    /// Fichier choisi dans l'explorateur ou les résultats de recherche.
    pub file_activated: Signal<PathBuf>,
    /// Commande de l'explorateur (barre d'outils, menu contextuel).
    pub explorer_command: Signal<ExplorerCommand>,
    /// Fichier créé depuis l'explorateur (après écriture de son contenu
    /// initial).
    pub file_created: Signal<PathBuf>,
    /// Organisation des projets déclarée par un Mod (modules, racines de
    /// sources) : vue Projet proposée.
    layout: Cell<bool>,
    /// Reconnaît les fichiers lançables (« Choisir comme fichier à exécuter »).
    /// (langages qui ont un débogueur).
    pub runnable_languages: RefCell<Vec<String>>,
    /// Vue Projet (packages) ou vue fichiers, pour les projets Java et
    /// Kotlin.
    project_view: Cell<bool>,
    view_button: RefCell<Option<PushButton>>,
    /// Action dans une vue d'un Mod.
    pub view_action: Signal<ViewAction>,
    /// Bouton du titre d'une vue de Mod : (vue, commande).
    pub view_command: Signal<(String, String)>,
    /// Entrées des Mods pour le menu contextuel de l'explorateur :
    /// (chemin, dossier ?) -> [(commande, titre)].
    pub extra_context: RefCell<Option<Rc<dyn Fn(&Path, bool) -> Vec<(String, String)>>>>,
    /// Vue d'un Mod affichée (active le Mod au besoin).
    pub view_opened: Signal<String>,
    /// Activer (true) ou désactiver un Mod.
    pub mod_enabled: Signal<(String, bool)>,
    /// Trace du protocole d'un Mod demandée (id, activée).
    pub mod_trace_toggled: Signal<(String, bool)>,
    /// Page « Exécution et débogage », remplie par le workbench.
    pub run_page: VBoxLayout,
    /// Page affichée (indice).
    pub page_shown: Signal<usize>,
    /// Élément de l'arborescence glissé sur un dossier : (élément, dossier).
    pub row_dropped: Signal<(PathBuf, PathBuf)>,
    /// Fichiers du système déposés sur l'arborescence : (dossier, fichiers).
    pub files_dropped: Signal<(PathBuf, Vec<PathBuf>)>,
}

impl Sidebar {
    /// Barre latérale décrite dans ui/sidebar.nuiv ; la barre d'activité
    /// (un bouton par vue, classe `.activity`) est construite ici.
    pub fn new(tree: FileTree) -> Self {
        let view = nativeui::View::from_source(nativeui::include_ui!("ui/sidebar.nuiv")).expect("ui/sidebar.nuiv");
        let root: VBoxLayout = view.get("sidebar");

        // Sélecteur de vue.
        let bar = HBoxLayout::new();
        bar.set_object_name("activity-bar");
        let buttons: Vec<PushButton> = VIEWS
            .iter()
            .map(|(_, icon, tip)| {
                let b = PushButton::new("");
                b.set_icon(*icon);
                b.add_class("activity");
                b.set_tool_tip(tip);
                bar.add_widget(&b);
                b
            })
            .collect();
        let titles = VIEWS.iter().map(|(_, _, t)| t.to_string()).collect();

        let title: Label = view.get("sidebar-title");
        let explorer_tools: HBoxLayout = view.get("explorer-tools");
        let pages: StackedWidget = view.get("sidebar-pages");
        let explorer: ListWidget = view.get("explorer");
        explorer.set_drag_and_drop(true);
        let query: LineEdit = view.get("search-query");
        let search_summary: Label = view.get("search-summary");
        let search_results: ListWidget = view.get("search-results");
        let scm: VBoxLayout = view.get("scm");
        let scm_placeholder: VBoxLayout = view.get("scm-placeholder");
        let branch_label: Label = view.get("scm-branch");
        let run: VBoxLayout = view.get("run-page");
        let mods_list: ListWidget = view.get("mods-list");
        let mod_detail: Label = view.get("mod-detail");
        let mod_toggle: PushButton = view.get("mod-toggle");
        let mod_trace: PushButton = view.get("mod-trace");

        let s = Self {
            root,
            bar,
            current: Cell::new(0),
            toggle_requested: Signal::new(),
            buttons: RefCell::new(buttons),
            titles: RefCell::new(titles),
            pages,
            title,
            explorer_tools,
            visible: Cell::new(true),
            tree: RefCell::new(tree),
            rows: RefCell::new(Vec::new()),
            filter: RefCell::new(String::new()),
            explorer,
            focus: RefCell::new(None),
            workspace_name: RefCell::new(String::new()),
            watch: Timer::with_interval(2000),
            query,
            search_results,
            hits: RefCell::new(Vec::new()),
            search_summary,
            branch_label,
            containers: RefCell::new(vec![Container {
                id: "scm".into(),
                title: "Contrôle de code source".into(),
                page_index: 2,
                page: scm,
                placeholder: Some(scm_placeholder),
                views: Vec::new(),
            }]),
            mods_list,
            mods: RefCell::new(Vec::new()),
            mod_detail,
            mod_toggle,
            mod_trace,
            file_activated: Signal::new(),
            explorer_command: Signal::new(),
            file_created: Signal::new(),
            view_action: Signal::new(),
            view_command: Signal::new(),
            extra_context: RefCell::new(None),
            view_opened: Signal::new(),
            mod_enabled: Signal::new(),
            mod_trace_toggled: Signal::new(),
            run_page: run,
            page_shown: Signal::new(),
            row_dropped: Signal::new(),
            files_dropped: Signal::new(),
            layout: Cell::new(false),
            project_view: Cell::new(true),
            view_button: RefCell::new(None),
            runnable_languages: RefCell::new(Vec::new()),
        };
        s.show(View::Explorer);
        s
    }

    pub fn root(&self) -> PathBuf {
        self.tree.borrow().root().to_path_buf()
    }

    /// Tous les dossiers de l'espace de travail, le principal en premier.
    pub fn roots(&self) -> Vec<PathBuf> {
        self.tree.borrow().roots().to_vec()
    }

    /// Nom lisible d'un Mod (« Java et Kotlin ») d'après son identifiant.
    pub fn mod_name(&self, id: &str) -> Option<String> {
        self.mods.borrow().iter().find(|m| m.id == id).map(|m| m.name.clone()).filter(|n| !n.is_empty())
    }

    pub fn is_root(&self, p: &Path) -> bool {
        self.tree.borrow().is_root(p)
    }

    /// Change les dossiers de l'espace de travail.
    pub fn set_roots(&self, roots: Vec<PathBuf>) {
        self.tree.borrow_mut().set_roots(roots);
        self.refresh_tree();
        if self.current.get() == 0 {
            self.show_page(0);
        }
    }

    /// Nom affiché en tête de l'explorateur (espace de travail).
    pub fn set_workspace_name(&self, name: &str) {
        *self.workspace_name.borrow_mut() = name.to_string();
        if self.current.get() == 0 {
            self.show_page(0);
        }
    }

    /// Chemin affiché de `p` : relatif à son dossier, précédé du nom du
    /// dossier quand l'espace de travail en a plusieurs.
    pub fn display_path(&self, p: &Path) -> String {
        let t = self.tree.borrow();
        let Some(root) = t.root_of(p) else { return p.display().to_string() };
        let r = rel(root, p);
        if t.is_multi_root() {
            let name = root.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            if r.is_empty() { name } else { format!("{name}/{r}") }
        } else {
            r
        }
    }

    pub fn branch(&self) -> Option<String> {
        workspace::git_branch(self.tree.borrow().root())
    }

    pub fn show(&self, v: View) {
        let i = VIEWS.iter().position(|(x, _, _)| *x == v).unwrap_or(0);
        self.show_page(i);
    }

    /// Affiche la page d'un conteneur de Mod (« intelligence »…) ;
    /// `false` s'il n'existe pas (Mod désactivé).
    pub fn show_container(&self, id: &str) -> bool {
        let i = self.containers.borrow().iter().find(|c| c.id == id).map(|c| c.page_index);
        if let Some(i) = i {
            self.show_page(i);
        }
        i.is_some()
    }

    /// Affiche la page `i` (vues intégrées, puis conteneurs des Mods).
    pub fn show_page(&self, i: usize) {
        self.current.set(i);
        for (n, b) in self.buttons.borrow().iter().enumerate() {
            b.set_checked(n == i);
        }
        self.pages.set_current_index(i);
        let title = if i == 0 {
            let name = self.workspace_name.borrow().clone();
            if name.is_empty() { self.tree.borrow().root_name() } else { name }
        } else {
            self.titles.borrow().get(i).cloned().unwrap_or_default()
        };
        self.title.set_text(title.to_uppercase());
        self.explorer_tools.set_visible(i == 0);
        if i == 2 {
            self.branch_label.set_text(self.branch().map(|b| format!("Branche {b}")).unwrap_or_else(|| "Aucun dépôt Git dans ce dossier".into()));
        }
        let opened: Vec<String> = self
            .containers
            .borrow()
            .iter()
            .filter(|c| c.page_index == i)
            .flat_map(|c| c.views.iter().map(|(id, _)| id.clone()))
            .collect();
        for v in opened {
            self.view_opened.emit(&v);
        }
        self.page_shown.emit(&i);
    }

    // ── Mods ──

    /// Met à jour la page Mods et crée les conteneurs et vues contribués.
    pub fn set_mods(self: &Rc<Self>, mods: &[Value]) {
        let infos: Vec<ModInfo> = mods
            .iter()
            .map(|m| ModInfo {
                id: str_of(m, "id"),
                name: str_of(m, "name"),
                version: str_of(m, "version"),
                description: str_of(m, "description"),
                state: str_of(m, "state"),
                error: str_of(m, "error"),
                activated_by: str_of(m, "activatedBy"),
                activation: m.get("activation").and_then(Value::as_array).into_iter().flatten().filter_map(Value::as_str).map(str::to_string).collect(),
                raw: m.clone(),
            })
            .collect();
        if *self.mods.borrow() != infos {
            self.mods_list.set_items(
                infos
                    .iter()
                    .map(|m| ListItem {
                        title: format!("{} {}", m.name, m.version),
                        subtitle: Some(format!("{} — {}", state_label(&m.state), m.id)),
                        icon: Some(match m.state.as_str() {
                            "failed" => StandardIcon::Error,
                            "running" => StandardIcon::Success,
                            _ => StandardIcon::Extensions,
                        }),
                        indent: 0,
                        tint: None,
                    })
                    .collect(),
            );
            let selected = self.mods_list.current_row();
            *self.mods.borrow_mut() = infos;
            if selected.is_some() {
                self.mods_list.set_current_row(selected);
            }
            self.show_mod_detail(selected);
        }
        for m in mods {
            let contributes = m.get("contributes").cloned().unwrap_or(Value::Null);
            for c in contributes.get("viewContainers").and_then(Value::as_array).into_iter().flatten() {
                self.ensure_container(&str_of(c, "id"), &str_of(c, "title"), c.get("icon").and_then(Value::as_str).unwrap_or(""));
            }
        }
    }

    /// Vues des Mods vérifiées par le Core (évènement `views`) ; une vue
    /// `.nuiv` remplace le contenu décrit en JSON. Renvoie les erreurs.
    pub fn set_views(self: &Rc<Self>, views: &[Value]) -> Vec<String> {
        let mut errors = Vec::new();
        for v in views {
            if v.get("location").and_then(Value::as_str).unwrap_or("sidebar") != "sidebar" {
                continue;
            }
            let id = str_of(v, "id");
            let container = v.get("container").and_then(Value::as_str).unwrap_or("scm");
            let created = self.ensure_view(container, &id, &str_of(v, "title"));
            let markup = str_of(v, "markupPath");
            if !created || markup.is_empty() {
                continue;
            }
            let Some(view) = self.mod_view(&id) else { continue };
            let style = str_of(v, "stylePath");
            let style = (!style.is_empty()).then(|| PathBuf::from(style));
            if let Err(e) = view.load_markup(Path::new(&markup), style.as_deref(), &str_of(v, "mod")) {
                errors.push(format!("vue {id} : {e}"));
            }
        }
        errors
    }

    fn mod_view(&self, id: &str) -> Option<Rc<ModView>> {
        self.containers.borrow().iter().flat_map(|c| c.views.iter()).find(|(v, _)| v == id).map(|(_, v)| v.clone())
    }

    /// Identifiants des vues des Mods affichées.
    pub fn mod_view_ids(&self) -> Vec<String> {
        self.containers.borrow().iter().flat_map(|c| c.views.iter()).map(|(v, _)| v.clone()).collect()
    }

    /// `view/set` d'un Mod.
    pub fn set_view_values(&self, id: &str, values: &Value) -> bool {
        match self.mod_view(id) {
            Some(v) => {
                v.set_values(values);
                true
            }
            None => false,
        }
    }

    /// Boutons du titre d'une vue (menus « view/title »).
    pub fn set_view_title_actions(&self, id: &str, items: &[(String, String, Option<String>)]) {
        if let Some(v) = self.mod_view(id) {
            v.set_title_actions(items);
        }
    }

    fn show_mod_detail(&self, row: Option<usize>) {
        let mods = self.mods.borrow();
        match row.and_then(|r| mods.get(r)) {
            Some(m) => {
                let mut text = m.description.clone();
                text.push_str("\n\n");
                text.push_str(&activation_text(m));
                if !m.error.is_empty() {
                    text = format!("{text}\n\nErreur : {}", m.error);
                }
                for line in mod_details(&m.raw) {
                    text.push('\n');
                    text.push_str(&line);
                }
                self.mod_detail.set_text(text);
                let disabled = m.state == "disabled" || m.state == "failed";
                self.mod_toggle.set_text(if disabled { "Activer" } else { "Désactiver" });
                self.mod_toggle.set_visible(true);
                let tracing = m.raw.get("trace").and_then(Value::as_bool).unwrap_or(false);
                self.mod_trace.set_text(if tracing { "Arrêter la trace" } else { "Tracer le protocole" });
                self.mod_trace.set_visible(true);
            }
            None => {
                self.mod_detail.set_text(if mods.is_empty() {
                    "Aucun Mod trouvé. Ils sont cherchés dans le dossier mods/ à côté d'EuropaIDE (ou EUROPA_MODS_DIR)."
                } else {
                    "Choisissez un Mod pour voir son état."
                });
                self.mod_toggle.set_visible(false);
                self.mod_trace.set_visible(false);
            }
        }
    }

    fn toggle_selected_trace(&self) {
        let Some(m) = self.mods_list.current_row().and_then(|r| self.mods.borrow().get(r).cloned()) else { return };
        let on = !m.raw.get("trace").and_then(Value::as_bool).unwrap_or(false);
        self.mod_trace_toggled.emit(&(m.id, on));
    }

    fn toggle_selected_mod(&self) {
        let Some(m) = self.mods_list.current_row().and_then(|r| self.mods.borrow().get(r).cloned()) else { return };
        let enable = m.state == "disabled" || m.state == "failed";
        self.mod_enabled.emit(&(m.id, enable));
    }

    /// Crée (une fois) une page de la barre pour le conteneur `id`.
    fn ensure_container(self: &Rc<Self>, id: &str, title: &str, icon: &str) {
        if id.is_empty() || self.containers.borrow().iter().any(|c| c.id == id) {
            return;
        }
        let b = PushButton::new("");
        b.set_icon(mod_views::icon(icon).unwrap_or(StandardIcon::Extensions));
        b.add_class("activity");
        b.set_tool_tip(title);
        // Avant le bouton Mods, qui reste le dernier.
        let index = self.buttons.borrow().len();
        self.bar.insert_widget(index - 1, &b);
        let page = VBoxLayout::with_spacing(4);
        let scroll = ScrollArea::new();
        scroll.set_widget(&page);
        scroll.set_vexpand(true);
        self.pages.add_widget(&scroll);
        let w = Rc::downgrade(self);
        b.clicked().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.on_activity(index);
            }
        });
        // L'ordre des boutons et celui des pages diffèrent (Mods reste le
        // dernier bouton) : on range les boutons par indice de page.
        self.buttons.borrow_mut().push(b);
        self.titles.borrow_mut().push(title.to_string());
        self.containers.borrow_mut().push(Container {
            id: id.into(),
            title: title.into(),
            page_index: index,
            page,
            placeholder: None,
            views: Vec::new(),
        });
    }

    /// Crée la vue `id` ; false si elle existait déjà.
    fn ensure_view(self: &Rc<Self>, container: &str, id: &str, title: &str) -> bool {
        if id.is_empty() || self.containers.borrow().iter().any(|c| c.views.iter().any(|(v, _)| v == id)) {
            return false;
        }
        if !self.containers.borrow().iter().any(|c| c.id == container) {
            self.ensure_container(container, title, "");
        }
        let view = ModView::new(id);
        let w = Rc::downgrade(self);
        view.action.connect(move |a| {
            if let Some(me) = w.upgrade() {
                me.view_action.emit(a);
            }
        });
        let w = Rc::downgrade(self);
        let vid = id.to_string();
        view.command.connect(move |cmd| {
            if let Some(me) = w.upgrade() {
                me.view_command.emit(&(vid.clone(), cmd.clone()));
            }
        });
        let mut containers = self.containers.borrow_mut();
        let Some(c) = containers.iter_mut().find(|c| c.id == container) else { return false };
        if let Some(p) = c.placeholder.take() {
            p.set_visible(false);
        }
        // Plusieurs vues dans un conteneur : chacune sous son titre.
        if !c.views.is_empty() || title != c.title {
            let h = Label::new(&title.to_uppercase());
            h.add_class("view-heading");
            c.page.add_widget(&h);
        }
        c.page.add_widget(&view.root);
        c.views.push((id.to_string(), view));
        true
    }

    /// Contenu d'une vue envoyé par son Mod.
    pub fn update_view(&self, id: &str, content: &Value) -> bool {
        let view = self.containers.borrow().iter().flat_map(|c| c.views.iter()).find(|(v, _)| v == id).map(|(_, v)| v.clone());
        match view {
            Some(v) => {
                v.update(content);
                true
            }
            None => false,
        }
    }

    /// Clic dans le sélecteur de vue : afficher cette vue (et le volet de
    /// gauche s'il était masqué).
    fn on_activity(&self, i: usize) {
        if !self.visible.get() {
            self.toggle_requested.emit(&());
        }
        self.show_page(i);
    }

    pub fn is_visible(&self) -> bool {
        self.visible.get()
    }

    pub fn set_visible(&self, v: bool) {
        self.visible.set(v);
        self.root.set_visible(v);
    }

    // ── Explorateur ──

    pub fn refresh_tree(&self) {
        let filter = self.filter.borrow().to_lowercase();
        let rows: Vec<Row> = if filter.is_empty() {
            self.tree.borrow().rows()
        } else {
            // « Aller au fichier » : liste à plat des fichiers dont le chemin
            // contient le texte.
            self.roots()
                .iter()
                .flat_map(|root| workspace::all_files(root, 20_000))
                .map(|p| (self.display_path(&p), p))
                .filter(|(shown, _)| shown.to_lowercase().contains(&filter))
                .take(500)
                .map(|(name, path)| Row { name, path, depth: 0, is_dir: false, expanded: false, role: FolderRole::Plain })
                .collect()
        };
        self.explorer.set_items(
            rows.iter()
                .map(|r| ListItem {
                    title: r.name.clone(),
                    subtitle: None,
                    icon: Some(match (r.is_dir, r.expanded, r.role) {
                        (true, _, FolderRole::Module) => StandardIcon::Extensions,
                        (true, true, _) => StandardIcon::FolderOpen,
                        (true, false, _) => StandardIcon::Folder,
                        _ => file_icon(&r.path),
                    }),
                    indent: r.depth,
                    tint: role_color(r.role),
                })
                .collect(),
        );
        *self.rows.borrow_mut() = rows;
        // Garde la ligne choisie, même après un renommage ou une relecture.
        let focus = self.focus.borrow().clone();
        let i = focus.and_then(|f| self.rows.borrow().iter().position(|r| r.path == f && !r.is_dir));
        self.explorer.set_current_row(i);
    }

    /// Relit le disque et ne met la liste à jour que si elle a changé.
    pub fn refresh_if_changed(&self) {
        if !self.filter.borrow().is_empty() {
            return;
        }
        let rows = self.tree.borrow().rows();
        if *self.rows.borrow() != rows {
            self.refresh_tree();
        }
    }

    /// Dossier visé par « Nouveau fichier » : celui de l'élément choisi.
    pub fn target_dir(&self) -> PathBuf {
        match self.focus.borrow().as_ref() {
            Some(p) if p.is_dir() => p.clone(),
            Some(p) => p.parent().map(Path::to_path_buf).unwrap_or_else(|| self.root()),
            None => self.root(),
        }
    }

    /// Élément choisi dans l'explorateur.
    pub fn focused(&self) -> Option<PathBuf> {
        self.focus.borrow().clone().filter(|p| p.exists())
    }

    pub fn set_focused(&self, p: Option<PathBuf>) {
        *self.focus.borrow_mut() = p;
    }

    /// Déplie `dir` dans l'arborescence.
    pub fn expand(&self, dir: &Path) {
        if !self.is_root(dir) {
            self.tree.borrow_mut().expand(dir);
        }
    }

    /// Suit un renommage ou un déplacement.
    pub fn renamed(&self, from: &Path, to: &Path) {
        self.tree.borrow_mut().renamed(from, to);
        let f = self.focus.borrow().clone();
        if let Some(rest) = f.as_ref().and_then(|f| f.strip_prefix(from).ok()) {
            *self.focus.borrow_mut() = Some(to.join(rest));
        }
        self.refresh_tree();
    }

    pub fn removed(&self, path: &Path) {
        self.tree.borrow_mut().removed(path);
        if self.focus.borrow().as_ref().is_some_and(|f| f.starts_with(path)) {
            *self.focus.borrow_mut() = None;
        }
        self.refresh_tree();
    }

    pub fn collapse_all(&self) {
        self.tree.borrow_mut().collapse_all();
        self.refresh_tree();
    }

    /// Menu contextuel de l'explorateur sur la ligne `row` (ou le vide).
    fn show_context_menu(self: &Rc<Self>, row: Option<usize>, x: f32, y: f32) {
        let target = row.and_then(|i| self.rows.borrow().get(i).cloned());
        let root = target.as_ref().and_then(|t| self.tree.borrow().root_of(&t.path).map(Path::to_path_buf)).unwrap_or_else(|| self.root());
        let multi = self.tree.borrow().is_multi_root();
        let on_root = target.as_ref().is_some_and(|t| self.is_root(&t.path));
        let (path, is_dir) = match &target {
            Some(r) => (r.path.clone(), r.is_dir),
            None => (root.clone(), true),
        };
        let dir = if is_dir { path.clone() } else { path.parent().map(Path::to_path_buf).unwrap_or(root.clone()) };
        let me = Rc::downgrade(self);
        let act = |id: &str, title: &str, cmd: ExplorerCommand| {
            let a = Action::new(id, title);
            let me = me.clone();
            a.triggered().connect(move |_| {
                if let Some(me) = me.upgrade() {
                    me.explorer_command.emit(&cmd);
                }
            });
            a
        };
        let mut menu = Menu::new("")
            .action(&act("ctx.new_file", "Nouveau fichier…", ExplorerCommand::NewFile(dir.clone())))
            .action(&act("ctx.new_folder", "Nouveau dossier…", ExplorerCommand::NewFolder(dir.clone())))
            .separator();
        if target.as_ref().is_some_and(|r| !r.is_dir) {
            menu = menu.action(&act("ctx.open", "Ouvrir", ExplorerCommand::Open(path.clone())));
            if self.runnable_languages.borrow().iter().any(|l| l == workspace::language_id(&path)) {
                menu = menu.action(&act("ctx.run_target", "Choisir comme fichier à exécuter (F5)", ExplorerCommand::SetRunTarget(path.clone())));
            }
        }
        let extra = self.extra_context.borrow().clone();
        if let Some(extra) = extra.filter(|_| target.is_some()) {
            let items = extra(&path, is_dir);
            for (cmd, title) in &items {
                menu = menu.action(&act(&format!("ctx.mod.{cmd}"), title, ExplorerCommand::ModCommand(cmd.clone(), path.clone())));
            }
            if !items.is_empty() {
                menu = menu.separator();
            }
        }
        menu = menu.action(&act("ctx.reveal", reveal_label(), ExplorerCommand::Reveal(path.clone()))).separator();
        let copy = |id: &str, title: &str, text: String| {
            let a = Action::new(id, title);
            a.triggered().connect(move |_| nativeui::clipboard::set_text(&text));
            a
        };
        menu = menu.action(&copy("ctx.copy_path", "Copier le chemin", path.display().to_string()));
        menu = menu.action(&copy("ctx.copy_rel", "Copier le chemin relatif", rel(&root, &path)));
        if on_root && multi {
            menu = menu.separator().action(&act("ctx.remove_folder", "Retirer de l'espace de travail", ExplorerCommand::RemoveFolder(path.clone())));
        }
        if target.is_some() && !on_root {
            let rename = act("ctx.rename", "Renommer…", ExplorerCommand::Rename(path.clone())).with_shortcut("F2");
            menu = menu
                .separator()
                .action(&rename)
                .action(&act("ctx.move", "Déplacer vers…", ExplorerCommand::Move(path.clone())))
                .action(&act("ctx.delete", "Supprimer", ExplorerCommand::Delete(path.clone())));
        } else {
            let me = me.clone();
            let refresh = Action::new("ctx.refresh", "Actualiser");
            refresh.triggered().connect(move |_| {
                if let Some(me) = me.upgrade() {
                    me.refresh_tree();
                }
            });
            menu = menu.separator().action(&refresh);
        }
        if target.is_none() || on_root {
            menu = menu.action(&act("ctx.add_folder", "Ajouter un dossier à l'espace de travail…", ExplorerCommand::AddFolder));
        }
        if target.is_some() {
            *self.focus.borrow_mut() = Some(path);
        }
        self.explorer.popup_menu(&menu, x, y);
    }

    /// Vue Projet (packages façon NetBeans) seulement avec le Mod Java.
    fn apply_project_view(&self) {
        let on = self.layout.get() && self.project_view.get();
        if let Some(b) = self.view_button.borrow().as_ref() {
            b.set_icon(if self.project_view.get() { StandardIcon::Folder } else { StandardIcon::Code });
            b.set_tool_tip(if self.project_view.get() { "Afficher les dossiers" } else { "Afficher les packages (vue Projet)" });
        }
        if self.tree.borrow().project_view() != on {
            self.tree.borrow_mut().set_project_view(on);
            self.refresh_tree();
        }
    }

    /// Organisation des projets des Mods changée : vue Projet proposée si
    /// un Mod déclare des modules ; l'arborescence est relue.
    pub fn set_layout_available(&self, on: bool) {
        self.layout.set(on);
        if let Some(b) = self.view_button.borrow().as_ref() {
            b.set_visible(on);
        }
        self.apply_project_view();
        self.refresh_tree();
    }

    /// Boutons de l'en-tête de l'explorateur.
    fn add_explorer_tools(self: &Rc<Self>) {
        let tools: [(StandardIcon, &str, u8); 4] = [
            (StandardIcon::Page, "Nouveau fichier…", 0),
            (StandardIcon::NewFolder, "Nouveau dossier…", 1),
            (StandardIcon::Refresh, "Actualiser l'explorateur", 2),
            (StandardIcon::CollapseAll, "Tout replier", 3),
        ];
        let view = PushButton::new("");
        view.set_icon(StandardIcon::Code);
        view.add_class("explorer-tool");
        view.set_visible(self.layout.get());
        let me = Rc::downgrade(self);
        view.clicked().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.project_view.set(!me.project_view.get());
                me.apply_project_view();
            }
        });
        self.explorer_tools.add_widget(&view);
        *self.view_button.borrow_mut() = Some(view);
        self.apply_project_view();
        for (icon, tip, what) in tools {
            let b = PushButton::new("");
            b.set_icon(icon);
            b.add_class("explorer-tool");
            b.set_tool_tip(tip);
            let me = Rc::downgrade(self);
            b.clicked().connect(move |_| {
                let Some(me) = me.upgrade() else { return };
                match what {
                    0 => me.explorer_command.emit(&ExplorerCommand::NewFile(me.target_dir())),
                    1 => me.explorer_command.emit(&ExplorerCommand::NewFolder(me.target_dir())),
                    2 => me.refresh_tree(),
                    _ => me.collapse_all(),
                }
            });
            self.explorer_tools.add_widget(&b);
        }
    }

    /// Déplie l'arborescence jusqu'à `path` et le sélectionne.
    pub fn reveal(&self, path: &Path) {
        self.tree.borrow_mut().reveal(path);
        self.refresh_tree();
        let i = self.rows.borrow().iter().position(|r| r.path == path);
        if i.is_some() {
            self.explorer.set_current_row(i);
        }
    }

    pub fn filter(&self, q: &str) {
        *self.filter.borrow_mut() = q.trim().to_string();
        self.show(View::Explorer);
        self.refresh_tree();
    }

    fn activate_row(&self, i: usize) {
        let Some(row) = self.rows.borrow().get(i).cloned() else { return };
        *self.focus.borrow_mut() = Some(row.path.clone());
        if row.is_dir {
            self.tree.borrow_mut().toggle(&row.path);
            self.refresh_tree();
            // Désélectionne : un nouveau clic sur le dossier le replie.
            self.explorer.set_current_row(None);
        } else {
            self.file_activated.emit(&row.path);
        }
    }

    // ── Recherche ──

    fn run_search(&self, q: &str) {
        let hits: Vec<SearchHit> = if q.trim().chars().count() < 2 {
            Vec::new()
        } else {
            let mut all = Vec::new();
            for root in self.roots() {
                all.extend(workspace::search(&root, q, 300 - all.len()));
                if all.len() >= 300 {
                    break;
                }
            }
            all
        };
        self.search_results.set_items(
            hits.iter()
                .map(|h| ListItem {
                    title: h.text.clone(),
                    subtitle: Some(format!("{}:{}", self.display_path(&h.path), h.line)),
                    icon: None,
                    indent: 0,
                    tint: None,
                })
                .collect(),
        );
        self.search_summary.set_text(match hits.len() {
            0 if q.trim().is_empty() => String::new(),
            0 => "Aucun résultat".into(),
            300 => "300 résultats ou plus".into(),
            n => format!("{n} résultat(s)"),
        });
        *self.hits.borrow_mut() = hits;
    }
}

impl Sidebar {
    /// Dossier visé par un dépôt sur la ligne `row` : la ligne si c'est un
    /// dossier, sinon son dossier parent ; hors des lignes, la racine de
    /// l'élément glissé (ou la racine principale).
    fn drop_dir(&self, row: Option<usize>, source: Option<&Path>) -> PathBuf {
        if let Some(r) = row.and_then(|i| self.rows.borrow().get(i).cloned()) {
            if r.is_dir {
                return r.path;
            }
            if let Some(p) = r.path.parent() {
                return p.to_path_buf();
            }
        }
        let tree = self.tree.borrow();
        source.and_then(|s| tree.root_of(s)).unwrap_or(tree.root()).to_path_buf()
    }
}

/// Branche les signaux internes de la barre latérale.
pub fn wire(s: &Rc<Sidebar>) {
    s.add_explorer_tools();
    let me = Rc::downgrade(s);
    s.explorer.context_menu_requested().connect(move |&(row, x, y)| {
        if let Some(me) = me.upgrade() {
            me.show_context_menu(row, x, y);
        }
    });
    let me = Rc::downgrade(s);
    s.explorer.rows_dropped().connect(move |&(from, to)| {
        if let Some(me) = me.upgrade() {
            let from = me.rows.borrow().get(from).map(|r| r.path.clone());
            if let Some(from) = from {
                let dir = me.drop_dir(to, Some(&from));
                me.row_dropped.emit(&(from, dir));
            }
        }
    });
    let me = Rc::downgrade(s);
    s.explorer.files_dropped().connect(move |(row, paths)| {
        if let Some(me) = me.upgrade() {
            let dir = me.drop_dir(*row, None);
            me.files_dropped.emit(&(dir, paths.clone()));
        }
    });
    let me = Rc::downgrade(s);
    s.watch.timeout().connect(move |_| {
        if let Some(me) = me.upgrade() {
            me.refresh_if_changed();
        }
    });
    s.watch.start();
    let me = Rc::downgrade(s);
    s.explorer.current_row_changed().connect(move |i| {
        if let (Some(me), Some(i)) = (me.upgrade(), *i) {
            me.activate_row(i);
        }
    });
    let me = Rc::downgrade(s);
    s.search_results.current_row_changed().connect(move |i| {
        if let (Some(me), Some(i)) = (me.upgrade(), *i) {
            let hit = me.hits.borrow().get(i).cloned();
            if let Some(h) = hit {
                me.file_activated.emit(&h.path);
            }
        }
    });
    for (n, b) in s.buttons.borrow().iter().enumerate() {
        let me = Rc::downgrade(s);
        b.clicked().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.on_activity(n);
            }
        });
    }
    let me = Rc::downgrade(s);
    s.mods_list.current_row_changed().connect(move |row| {
        if let Some(me) = me.upgrade() {
            me.show_mod_detail(*row);
        }
    });
    let me = Rc::downgrade(s);
    s.mod_toggle.clicked().connect(move |_| {
        if let Some(me) = me.upgrade() {
            me.toggle_selected_mod();
        }
    });
    let me = Rc::downgrade(s);
    s.mod_trace.clicked().connect(move |_| {
        if let Some(me) = me.upgrade() {
            me.toggle_selected_trace();
        }
    });
    let me = Rc::downgrade(s);
    s.query.text_changed().connect(move |t| {
        if let Some(me) = me.upgrade() {
            me.run_search(t);
        }
    });
}

/// Icône d'un fichier selon son type.
pub fn file_icon(path: &Path) -> StandardIcon {
    let name = path.file_name().map(|n| n.to_string_lossy().to_lowercase()).unwrap_or_default();
    let ext = path.extension().map(|e| e.to_string_lossy().to_lowercase()).unwrap_or_default();
    match name.as_str() {
        "cmakelists.txt" | "dockerfile" | "containerfile" | "makefile" | ".gitignore" | ".gitattributes" | ".gitmodules"
        | ".editorconfig" | ".clang-format" | ".clang-tidy" | ".env" => return StandardIcon::FileConfig,
        "license" | "readme" | "changelog" | "authors" => return StandardIcon::FileText,
        _ => {}
    }
    match ext.as_str() {
        "rs" | "c" | "cc" | "cpp" | "cxx" | "c++" | "h" | "hh" | "hpp" | "hxx" | "ixx" | "cppm" | "java" | "kt" | "kts" | "cs" | "fs"
        | "py" | "js" | "mjs" | "cjs" | "ts" | "jsx" | "tsx" | "go" | "swift" | "m" | "mm" | "rb" | "php" | "lua" | "sh" | "bash"
        | "zsh" | "ps1" | "bat" | "cmd" | "zig" | "dart" | "scala" | "groovy" | "html" | "htm" | "css" | "scss" | "less" | "vue"
        | "svelte" | "sql" | "asm" | "s" => StandardIcon::FileCode,
        "json" | "jsonc" | "toml" | "yaml" | "yml" | "xml" | "ini" | "cfg" | "conf" | "gradle" | "properties" | "lock" | "plist"
        | "cmake" | "csproj" | "sln" | "slnx" | "props" | "targets" | "pom" | "manifest" => StandardIcon::FileConfig,
        "md" | "markdown" | "txt" | "rst" | "adoc" | "log" | "csv" | "tsv" | "pdf" => StandardIcon::FileText,
        "png" | "jpg" | "jpeg" | "gif" | "svg" | "ico" | "bmp" | "webp" | "tif" | "tiff" | "icns" => StandardIcon::FileImage,
        "zip" | "tar" | "gz" | "tgz" | "xz" | "bz2" | "7z" | "rar" | "jar" | "war" | "nupkg" | "vsix" => StandardIcon::FileArchive,
        _ => StandardIcon::Document,
    }
}

/// Couleur des dossiers d'un projet, lisible en thème clair et sombre :
/// modules violets, sources bleues, tests verts, ressources ambrées.
pub fn role_color(role: FolderRole) -> Option<Color> {
    match role {
        FolderRole::Module => Some(Color::rgb(0x9a, 0x6b, 0xe0)),
        FolderRole::Sources => Some(Color::rgb(0x3d, 0x84, 0xe6)),
        FolderRole::Tests => Some(Color::rgb(0x2e, 0xa8, 0x5c)),
        FolderRole::Resources => Some(Color::rgb(0xd0, 0x94, 0x1c)),
        FolderRole::TestResources => Some(Color::rgb(0x8a, 0xa8, 0x2a)),
        FolderRole::Package => Some(Color::rgb(0x6f, 0x8f, 0xb8)),
        FolderRole::Plain => None,
    }
}

/// « Afficher dans l'Explorateur / le Finder », selon l'OS.
pub fn reveal_label() -> &'static str {
    if cfg!(windows) {
        "Afficher dans l'Explorateur"
    } else if cfg!(target_os = "macos") {
        "Afficher dans le Finder"
    } else {
        "Ouvrir le dossier contenant"
    }
}

pub(crate) fn rel(root: &Path, p: &Path) -> String {
    p.strip_prefix(root).unwrap_or(p).to_string_lossy().replace('\\', "/")
}

/// Pourquoi le Mod tourne, ou ce qui le démarrera.
/// Lignes de détail d'un Mod : processus, services, dépendances,
/// permissions, messages échangés.
fn mod_details(m: &Value) -> Vec<String> {
    let mut out = Vec::new();
    let strings = |v: Option<&Value>| -> Vec<String> {
        match v {
            Some(Value::Object(o)) => o.iter().map(|(k, v)| format!("{k} {}", v.as_str().unwrap_or_default())).collect(),
            Some(Value::Array(a)) => a.iter().filter_map(|x| x.as_str().map(str::to_string)).collect(),
            _ => Vec::new(),
        }
    };
    let pid = m.get("pid").and_then(Value::as_i64).filter(|p| *p > 0);
    let restarts = m.get("restarts").and_then(Value::as_i64).unwrap_or(0);
    if pid.is_some() || restarts > 0 {
        let mut l = String::from("Processus");
        if let Some(p) = pid {
            l.push_str(&format!(" {p}"));
        }
        if restarts > 0 {
            l.push_str(&format!(", relancé {restarts} fois"));
        }
        out.push(format!("{l}."));
    }
    let resident = m.pointer("/memory/residentMB").and_then(Value::as_u64);
    let peak = m.pointer("/memory/peakMB").and_then(Value::as_u64);
    let limit = m.pointer("/limits/maxMemoryMb").and_then(Value::as_u64);
    if resident.is_some() || limit.is_some() {
        let mut l = String::from("Mémoire");
        if let (Some(r), Some(p)) = (resident, peak) {
            l.push_str(&format!(" : {r} Mo (pic {p} Mo)"));
        }
        if let Some(max) = limit {
            l.push_str(&format!(", limite {max} Mo"));
        }
        out.push(format!("{l}."));
    }
    let services = strings(m.get("services"));
    if !services.is_empty() {
        out.push(format!("Services offerts : {}.", services.join(", ")));
    }
    let provides = strings(m.get("provides"));
    if !provides.is_empty() {
        out.push(format!("Capacités : {}.", provides.join(", ")));
    }
    let deps: Vec<String> = m
        .get("dependencies")
        .and_then(Value::as_array)
        .into_iter()
        .flatten()
        .map(|d| {
            let name = d.get("id").or_else(|| d.get("capability")).and_then(Value::as_str).unwrap_or_default();
            format!("{name} {}", d.get("version").and_then(Value::as_str).unwrap_or("*"))
        })
        .collect();
    if !deps.is_empty() {
        out.push(format!("Dépend de : {}.", deps.join(", ")));
    }
    let perms: Vec<String> = m.get("permissions").and_then(Value::as_array).into_iter().flatten().filter_map(|p| p.get("id")?.as_str().map(str::to_string)).collect();
    if !perms.is_empty() {
        out.push(format!("Permissions : {}.", perms.join(", ")));
    }
    if let Some(msgs) = m.get("messages") {
        let n = |k: &str| msgs.get(k).and_then(Value::as_u64).unwrap_or(0);
        if n("sent") + n("received") > 0 {
            out.push(format!("Messages : {} envoyés, {} reçus.", n("sent"), n("received")));
        }
    }
    if m.get("trace").and_then(Value::as_bool) == Some(true) {
        out.push("Trace du protocole active (panneau Sortie).".into());
    }
    if !out.is_empty() {
        out.insert(0, String::new());
    }
    out
}

fn activation_text(m: &ModInfo) -> String {
    if matches!(m.state.as_str(), "running" | "starting") {
        return format!("Actif{}.", super::workspaces::activation_reason(&m.activated_by));
    }
    if m.state == "disabled" {
        return "Désactivé : il ne démarrera pas.".into();
    }
    let files: Vec<&str> = m.activation.iter().filter_map(|a| a.strip_prefix("workspaceContains:")).map(|p| p.trim_start_matches("**/")).collect();
    let langs: Vec<&str> = m.activation.iter().filter_map(|a| a.strip_prefix("onLanguage:")).collect();
    let mut parts = Vec::new();
    if !files.is_empty() {
        parts.push(format!("si l'espace de travail contient {}", files.join(", ")));
    }
    if !langs.is_empty() {
        parts.push(format!("à l'ouverture d'un fichier {}", langs.join(", ")));
    }
    if parts.is_empty() {
        "Inactif : il démarrera à sa première utilisation (vue ou commande).".into()
    } else {
        format!("Inactif : il démarrera {}, ou à sa première utilisation.", parts.join(" ou "))
    }
}

fn str_of(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

fn state_label(state: &str) -> &'static str {
    match state {
        "running" => "actif",
        "starting" => "démarrage…",
        "inactive" => "en attente",
        "stopped" => "arrêté",
        "failed" => "en échec",
        "disabled" => "désactivé",
        _ => "inconnu",
    }
}

