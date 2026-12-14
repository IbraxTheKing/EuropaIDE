//! Fenêtre principale d'EuropaIDE (« workbench »).
//!
//! ```text
//! ┌ barre de titre native : EuropaIDE — dossier · Construire · Exécuter · ☰ ┐
//! ├────────────┬──────────────────────────────────────────────────────────┤
//! │ ▣ ⌕ ⑂ ▷ ⧉  │ main.rs ●  CMakeLists.txt ×                              │
//! │ EXPLORATEUR│                                                          │
//! │ ▸ core     │   éditeur                                                │
//! │ ▾ shell    │                                                          │
//! │   main.rs  ├──────────────────────────────────────────────────────────┤
//! │            │ Problèmes · Sortie · Terminal                            │
//! ├────────────┴──────────────────────────────────────────────────────────┤
//! │ ⑂ main                               Rust · UTF-8 · LF · Core 0.1.0     │
//! └───────────────────────────────────────────────────────────────────────┘
//! ```
//!
//! Chaque élément est un widget natif de l'OS (NativeUI) : volets
//! `GtkPaned`/`NSSplitView`/grille WinUI, onglets `AdwTabBar`/`TabView`,
//! menus selon la convention de la plateforme.

mod aside;
mod code_editor;
mod conversation;
mod contributions;
mod custom_editors;
mod debug;
mod documents;
mod drops;
mod editors;
mod errors;
mod files;
mod find;
mod graph_editor;
mod hover;
mod inline;
mod language;
pub mod look;
mod mod_views;
mod navigation;
mod panel;
mod run_targets;
mod settings_page;
mod sidebar;
mod structure;
mod terminal;
mod prompts;
mod welcome;
mod workspaces;

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::rc::{Rc, Weak};

use nativeui::prelude::*;
use serde_json::{json, Value};

use crate::mods::{self, ModHost};
use crate::recent;
use crate::workspace::{FileTree, WorkspaceSpec};

pub use editors::Editors;
pub use panel::Panel;
pub use code_editor::EditCommand;
pub use sidebar::{Sidebar, View};

/// Charge l'apparence d'EuropaIDE : ui/europaide.nuis (embarqué), le thème
/// choisi (ui/themes/, Ardoise sombre par défaut), puis `theme.nuis` du
/// dossier de configuration de l'utilisateur, s'il existe, rechargé dès
/// qu'il est enregistré. Avec `NATIVEUI_HOT_RELOAD=1`, les
/// fichiers .nuiv et .nuis du dépôt sont relus et surveillés.
pub fn install_styles() {
    if let Err(e) = nativeui::markup::load_style("europaide", nativeui::include_ui!("ui/europaide.nuis")) {
        eprintln!("Style : {e}");
    }
    look::apply(&look::Prefs::load());
    if let Some(theme) = recent::config_dir().map(|d| d.join("theme.nuis")).filter(|p| p.is_file()) {
        match nativeui::markup::load_style_file("user", &theme) {
            Ok(()) => eprintln!("Thème : {}", theme.display()),
            Err(e) => eprintln!("Thème : {e}"),
        }
    }
}

pub struct Workbench {
    pub window: MainWindow,
    pub(crate) sidebar: Rc<Sidebar>,
    pub(crate) editors: Rc<Editors>,
    pub(crate) panel: Rc<Panel>,
    pub(crate) status: StatusBar,
    side_split: Splitter,
    /// Volet de gauche (vues et structure), masqué par Ctrl+B.
    left_split: Splitter,
    panel_split: Splitter,
    /// Volet de droite (vues « aside » des Mods : assistant IA…).
    pub(crate) aside: Rc<aside::Aside>,
    aside_split: Splitter,
    aside_width: Cell<i32>,
    structure: structure::Structure,
    goto_file: LineEdit,
    /// Vue de la fenêtre (ui/workbench.nuiv).
    #[allow(dead_code)]
    view: nativeui::View,
    side_width: Cell<i32>,
    panel_height: Cell<i32>,
    actions: RefCell<Vec<Action>>,
    base_menus: RefCell<Vec<Menu>>,
    pub(crate) core_version: String,
    /// Hôte des Mods du Core (absent si le Core n'a pas pu le créer).
    mod_host: RefCell<Option<ModHost>>,
    mod_timer: Timer,
    /// Terminal intégré, créé au premier affichage de sa page.
    terminal: RefCell<Option<Rc<terminal::Terminal>>>,
    /// Commandes contribuées par les Mods : (id, titre, catégorie).
    /// Commandes des Mods installées : id, titre, catégorie, raccourci, dans le menu.
    mod_commands: RefCell<Vec<(String, String, String, Option<(String, String)>, bool)>>,
    /// Interface déclarative des Mods : menus (évènement `menus`), contexte
    /// du Core, registre des commandes, barre d'outils des Mods.
    ui_menus: RefCell<Value>,
    core_context: RefCell<serde_json::Map<String, Value>>,
    command_meta: RefCell<HashMap<String, Value>>,
    published_ui_context: RefCell<Value>,
    mod_toolbar: HBoxLayout,
    toolbar_entries: RefCell<Vec<contributions::MenuEntry>>,
    /// Actions de l'IDE pour la palette : (id, titre, raccourci).
    palette_titles: RefCell<Vec<(String, String, Option<String>)>>,
    /// Dernière liste des Mods et tâches définies (menu « Outils »).
    last_mods: RefCell<Vec<Value>>,
    /// Page Paramètres (créée à la première ouverture).
    settings_page: RefCell<Option<Rc<settings_page::SettingsPage>>>,
    task_definitions: RefCell<Vec<Value>>,
    /// Éditeurs spécialisés des Mods et sessions ouvertes.
    custom_editors: RefCell<Vec<Value>>,
    sessions: RefCell<Vec<custom_editors::Session>>,
    /// Participants des Mods à l'enregistrement, et documents en attente d'eux.
    save_participants: RefCell<Vec<Value>>,
    saving: RefCell<std::collections::HashSet<PathBuf>>,
    next_request: Cell<u64>,
    pending: RefCell<HashMap<u64, Box<dyn Fn(&Workbench, Result<Value, String>)>>>,
    lang: RefCell<language::LanguageState>,
    /// Envoi différé du texte modifié aux serveurs de langage.
    sync_timer: Timer,
    /// Modèles des Mods (`contributes.fileTemplates`) : {mod, command, filePatterns}.
    mod_templates: RefCell<Vec<Value>>,
    /// Vues des Mods (évènement `views`) et vues ouvertes en onglet.
    ui_views: RefCell<Vec<Value>>,
    view_tabs: RefCell<HashMap<String, Rc<contributions::ViewTab>>>,
    view_tab_paths: RefCell<HashMap<PathBuf, String>>,
    /// Motifs des fichiers dont un Mod suit les déplacements (renameParticipants).
    rename_patterns: RefCell<Vec<String>>,
    nav: RefCell<navigation::NavState>,
    debug: RefCell<debug::DebugState>,
    /// Raccourcis des actions, pour les touches gardées par l'éditeur.
    shortcuts: RefCell<Vec<(Shortcut, String)>>,
    weak_self: RefCell<Weak<Workbench>>,
    /// Dernière action déclenchée (dédoublonnage éditeur / menu).
    last_trigger: RefCell<Option<(String, std::time::Instant)>>,
    key_forwarding: Cell<KeySource>,
    /// Assistant d'IA : complétion en ligne et commentaires en cours.
    inline: RefCell<inline::InlineState>,
    /// Espace de travail ouvert (dossier seul ou fichier .europa-workspace).
    workspace: RefCell<WorkspaceSpec>,
    /// Fichier lancé par F5 (voir ui/run_targets.rs).
    debug_target: RefCell<Option<PathBuf>>,
    run_candidates: RefCell<Vec<PathBuf>>,
    run_view: RefCell<Option<Rc<run_targets::RunView>>>,
    /// Mods déjà signalés comme actifs (pour dire quand un Mod démarre).
    activated: RefCell<Vec<String>>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum KeySource {
    None,
    Editor,
}

impl Workbench {
    #[cfg(test)]
    pub fn new(root: PathBuf, core_version: String) -> Rc<Self> {
        Self::with_workspace(WorkspaceSpec::folder(&root), core_version)
    }

    pub fn with_workspace(spec: WorkspaceSpec, core_version: String) -> Rc<Self> {
        let window = MainWindow::new();
        let mut tree = FileTree::new(spec.folders[0].clone());
        tree.set_roots(spec.folders.clone());
        window.set_window_title(&mods::edition_name(&mods::default_mod_dirs()));
        window.set_subtitle(&tree.root_name());
        window.resize(1280, 820);
        window.set_minimum_window_size(640, 420);
        // Densité compacte, comme les IDE (barres, onglets, listes serrés).
        window.set_compact(true);

        let sidebar = Rc::new(Sidebar::new(tree));
        sidebar::wire(&sidebar);
        let editors = Editors::new();
        let panel = Rc::new(Panel::new());
        panel.wire();

        // Disposition : ui/workbench.nuiv ; apparence : ui/europaide.nuis.
        let view = nativeui::View::from_source(nativeui::include_ui!("ui/workbench.nuiv")).expect("ui/workbench.nuiv");
        view.fill("activity-bar", &sidebar.bar);
        view.fill("sidebar", &sidebar.root);
        view.fill("editors", &editors.tabs);
        view.fill("panel", &panel.root);
        let mod_toolbar = HBoxLayout::with_spacing(2);
        mod_toolbar.set_visible(false);
        view.fill("mod-toolbar", &mod_toolbar);
        let side_split: Splitter = view.get("side-split");
        let left_split: Splitter = view.get("left-split");
        let structure = structure::Structure::new(&view);
        let goto_file: LineEdit = view.get("goto-file");
        let panel_split: Splitter = view.get("panel-split");
        let aside = aside::Aside::new();
        aside.set_visible(false);
        view.fill("aside", &aside.root);
        view.fill("aside-buttons", &aside.buttons);
        let aside_split: Splitter = view.get("aside-split");
        // Tailles par défaut : attribut position de la vue.
        let (side_width, panel_height) = (side_split.position(), panel_split.position());
        let status = StatusBar::new(&view);
        window.set_central_widget(&view);

        let wb = Rc::new(Self {
            window,
            sidebar,
            editors,
            panel,
            status,
            side_split,
            left_split,
            panel_split,
            aside,
            aside_split,
            aside_width: Cell::new(380),
            structure,
            goto_file,
            view,
            side_width: Cell::new(side_width),
            panel_height: Cell::new(panel_height),
            actions: RefCell::new(Vec::new()),
            base_menus: RefCell::new(Vec::new()),
            core_version,
            mod_host: RefCell::new(None),
            mod_timer: Timer::with_interval(40),
            terminal: RefCell::new(None),
            mod_commands: RefCell::new(Vec::new()),
            ui_menus: RefCell::new(Value::Null),
            core_context: RefCell::new(serde_json::Map::new()),
            command_meta: RefCell::new(HashMap::new()),
            published_ui_context: RefCell::new(Value::Null),
            mod_toolbar,
            toolbar_entries: RefCell::new(Vec::new()),
            palette_titles: RefCell::new(Vec::new()),
            last_mods: RefCell::new(Vec::new()),
            settings_page: RefCell::new(None),
            task_definitions: RefCell::new(Vec::new()),
            custom_editors: RefCell::new(Vec::new()),
            sessions: RefCell::new(Vec::new()),
            save_participants: RefCell::new(Vec::new()),
            saving: RefCell::new(std::collections::HashSet::new()),
            next_request: Cell::new(1),
            pending: RefCell::new(HashMap::new()),
            lang: RefCell::new(language::LanguageState::default()),
            sync_timer: Timer::with_interval(language::SYNC_DELAY_MS),
            mod_templates: RefCell::new(Vec::new()),
            ui_views: RefCell::new(Vec::new()),
            view_tabs: RefCell::new(HashMap::new()),
            view_tab_paths: RefCell::new(HashMap::new()),
            rename_patterns: RefCell::new(Vec::new()),
            nav: RefCell::new(navigation::NavState::default()),
            debug: RefCell::new(debug::DebugState::default()),
            shortcuts: RefCell::new(Vec::new()),
            weak_self: RefCell::new(Weak::new()),
            last_trigger: RefCell::new(None),
            key_forwarding: Cell::new(KeySource::None),
            inline: RefCell::new(inline::InlineState::default()),
            workspace: RefCell::new(spec),
            activated: RefCell::new(Vec::new()),
            debug_target: RefCell::new(None),
            run_candidates: RefCell::new(Vec::new()),
            run_view: RefCell::new(None),
        });
        *wb.weak_self.borrow_mut() = Rc::downgrade(&wb);
        if !cfg!(test) {
            let spec = wb.workspace.borrow().clone();
            recent::add_folder(spec.file.as_ref().unwrap_or(&spec.folders[0]));
        }
        wb.refresh_workspace_title();
        wb.editors.set_root(&wb.sidebar.root(), &recent_others(&wb.current_location()));
        wb.connect();
        // Boutons de la vue qui portent action="…" (fichier lancé par F5).
        let me = Rc::downgrade(&wb);
        wb.view.action_triggered().connect(move |action| {
            if let Some(me) = me.upgrade() {
                me.trigger_action(action);
            }
        });
        wb.wire_files();
        wb.install_actions();
        wb.wire_navigation();
        wb.wire_hover();
        wb.wire_inline();
        let me = Rc::downgrade(&wb);
        wb.sidebar.toggle_requested.connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.toggle_sidebar();
            }
        });
        let me = Rc::downgrade(&wb);
        wb.panel.page_changed.connect(move |i| {
            if let (Some(me), true) = (me.upgrade(), *i == panel::TERMINAL) {
                me.open_terminal();
            }
        });
        wb.wire_debug();
        wb.wire_structure();
        wb.status.wire_branch(&wb);
        wb.wire_run_targets();
        wb.wire_drops();
        wb.wire_documents();
        wb.wire_contributions();
        wb.sidebar.refresh_tree();
        wb.refresh_status();
        wb.panel.log(&format!("EuropaIDE {} — Core {}", env!("EUROPA_APP_VERSION"), wb.core_version));
        for f in wb.sidebar.roots() {
            wb.panel.log(&format!("Dossier ouvert : {}", f.display()));
        }
        wb.start_mods();
        wb
    }

    /// Fichier de l'espace de travail, ou dossier ouvert seul.
    fn current_location(&self) -> PathBuf {
        let ws = self.workspace.borrow();
        ws.file.clone().unwrap_or_else(|| ws.folders[0].clone())
    }

    // ── Mods ──

    /// Crée l'hôte des Mods du Core et relève ses évènements à intervalle
    /// régulier sur le thread UI.
    fn start_mods(self: &Rc<Self>) {
        let root = self.sidebar.root();
        let settings = mods::load_settings(&root);
        let settings_files = mods::settings_files(&root);
        let config = mods::Config {
            mod_dirs: mods::default_mod_dirs(),
            disabled: mods::disabled_mods(&settings),
            workspace: root,
            folders: self.extra_folders(),
            settings_files: Some(settings_files),
            settings,
        };
        let dirs: Vec<String> = config.mod_dirs.iter().map(|d| d.display().to_string()).collect();
        let Some(host) = ModHost::new(&config) else {
            self.panel.log("Hôte des Mods indisponible.");
            return;
        };
        self.panel.log(&if dirs.is_empty() { "Aucun dossier de Mods trouvé.".to_string() } else { format!("Mods : {}", dirs.join(", ")) });
        host.start();
        *self.mod_host.borrow_mut() = Some(host);
        let me = Rc::downgrade(self);
        self.mod_timer.timeout().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.pump_mods();
            }
        });
        self.mod_timer.start();
    }

    /// Arrête les Mods (à la fermeture).
    pub fn shutdown_mods(&self) {
        self.mod_timer.stop();
        self.mod_host.borrow_mut().take();
    }

    pub fn post_to_mods(&self, message: Value) {
        if let Some(h) = self.mod_host.borrow().as_ref() {
            h.post(&message);
        }
    }

    /// Exécute une commande d'un Mod ; `done` reçoit son résultat.
    pub fn run_mod_command(&self, command: &str, args: Value, done: impl Fn(&Workbench, Result<Value, String>) + 'static) {
        let id = self.next_request.get();
        self.next_request.set(id + 1);
        self.pending.borrow_mut().insert(id, Box::new(done));
        self.post_to_mods(json!({"type": "command", "command": command, "args": args, "requestId": id}));
    }

    /// Traite les évènements en attente (au plus quelques centaines par tour).
    pub fn pump_mods(self: &Rc<Self>) {
        for _ in 0..256 {
            let e = match self.mod_host.borrow().as_ref() {
                Some(h) => h.poll(),
                None => None,
            };
            let Some(e) = e else { break };
            self.on_mod_event(&e);
        }
    }

    fn on_mod_event(self: &Rc<Self>, e: &Value) {
        let text = |k: &str| e.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let source = text("mod");
        let short = source.rsplit('.').next().unwrap_or_default().to_string();
        match e.get("type").and_then(Value::as_str).unwrap_or_default() {
            "mods" => {
                let list = e.get("mods").and_then(Value::as_array).cloned().unwrap_or_default();
                self.sidebar.set_mods(&list);
                self.report_activations(&list);
                *self.last_mods.borrow_mut() = list.clone();
                self.refresh_settings_page();
                self.install_mod_commands(&list);
                self.on_languages_changed(&list);
                self.on_debuggers_changed(&list);
            }
            "view" => {
                let id = text("view");
                if !self.sidebar.update_view(&id, e) {
                    self.aside.update_view(&id, e);
                }
            }
            "status" => {
                self.status.set_mod_item(self, e);
            }
            "trace" => {
                let arrow = match text("direction").as_str() {
                    "out" => "→",
                    "in" => "←",
                    _ => "·",
                };
                let who = e.get("mod").and_then(Value::as_str).map(|m| m.rsplit('.').next().unwrap_or(m).to_string()).unwrap_or_default();
                self.panel.log(&format!("[trace {who}] {arrow} {}", text("message")));
            }
            "output" | "log" => {
                for line in text("text").lines() {
                    self.panel.log(&format!("[{short}] {line}"));
                }
            }
            "message" => {
                let level = text("level");
                let m = text("text");
                if level == "error" {
                    let name = self.sidebar.mod_name(&source).unwrap_or_else(|| if short.is_empty() { "EuropaIDE".into() } else { short.clone() });
                    self.show_mod_error(&name, &m);
                } else {
                    self.status.set_message(&m);
                    self.panel.log(&format!("[{short}] {}{m}", if level == "warning" { "attention : " } else { "" }));
                }
            }
            "progress" => {
                let done = e.get("done").and_then(Value::as_bool).unwrap_or(true);
                self.status.set_message(&if done { String::new() } else { format!("{}…", text("title")) });
            }
            "workspaceScanned" => self.on_workspace_scanned(e),
            "tasks" => {
                *self.task_definitions.borrow_mut() = e.get("definitions").and_then(Value::as_array).cloned().unwrap_or_default();
                let mods = self.last_mods.borrow().clone();
                self.install_mod_commands(&mods);
            }
            "task" => self.on_task_event(e),
            "diagnostics" => self.on_diagnostics(e),
            "languageServers" => self.on_language_servers(e),
            "open" => {
                let path = PathBuf::from(text("path"));
                if path.is_file() {
                    self.open(&path);
                    let line = e.get("line").and_then(Value::as_u64).unwrap_or(0) as usize;
                    if let (true, Some(ed)) = (line > 0, self.editors.editor_for(&path)) {
                        ed.goto(crate::core_ffi::Pos::new(line - 1, 0));
                    }
                }
            }
            "applyEdit" => self.on_apply_edit(e),
            "documentTypes" => self.on_document_types(e),
            "menus" => self.on_menus(e),
            "customEditors" => self.on_custom_editors(e),
            "fileTemplates" => self.on_file_templates(e),
            "inlineCompletionProviders" => self.on_inline_providers(e),
            "projectLayout" => self.on_project_layout(e),
            "prompt" => {
                if let Some(me) = self.self_weak().upgrade() {
                    me.on_prompt(e);
                }
            }
            "promptClosed" => self.on_prompt_closed(e),
            "viewOpen" => self.on_view_open(e),
            "openFolder" => {
                let path = PathBuf::from(text("path"));
                let file = Some(PathBuf::from(text("file"))).filter(|f| !f.as_os_str().is_empty());
                if let (true, Some(me)) = (path.is_dir(), self.self_weak().upgrade()) {
                    me.open_folder_and_file(&path, file.as_deref());
                }
            }
            "editorUpdate" => self.on_editor_update(e),
            "views" => self.on_views(e),
            "viewSet" => self.on_view_set(e),
            "context" => self.on_context(e),
            "commands" => self.on_commands(e),
            "filesChanged" => self.on_files_changed(e),
            "debug" => self.on_debug_event(e),
            "result" => {
                let id = e.get("requestId").and_then(Value::as_u64).unwrap_or(0);
                let Some(done) = self.pending.borrow_mut().remove(&id) else { return };
                let r = match e.get("error") {
                    Some(err) => Err(err.as_str().unwrap_or("erreur").to_string()),
                    None => Ok(e.get("result").cloned().unwrap_or(Value::Null)),
                };
                done(self, r);
            }
            _ => {}
        }
    }

    /// Évènement du gestionnaire de tâches : sortie dans « Sortie », état
    /// dans la barre d'état (les problèmes arrivent par « diagnostics »).
    fn on_task_event(self: &Rc<Self>, e: &Value) {
        let text = |k: &str| e.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let label = text("label");
        match text("event").as_str() {
            "started" => {
                self.panel.log(&format!("> {label} : {} {}", text("command"), e.get("args").and_then(Value::as_array).map(|a| a.iter().filter_map(Value::as_str).collect::<Vec<_>>().join(" ")).unwrap_or_default()));
                self.status.set_message(&format!("{label}…"));
            }
            "output" => {
                for line in text("text").lines() {
                    self.panel.log(&format!("[{label}] {line}"));
                }
            }
            "progress" => {
                if let Some(p) = e.get("percent").and_then(Value::as_f64) {
                    self.status.set_message(&format!("{label} : {p:.0} %"));
                }
            }
            "ended" => {
                let m = if e.get("cancelled").and_then(Value::as_bool) == Some(true) {
                    format!("{label} : annulée")
                } else if let Some(err) = e.get("error").and_then(Value::as_str) {
                    format!("{label} : {err}")
                } else {
                    let code = e.get("exitCode").and_then(Value::as_i64).unwrap_or(-1);
                    if code == 0 { format!("{label} : terminée") } else { format!("{label} : échec (code {code})") }
                };
                self.panel.log(&m);
                self.status.set_message(&m);
            }
            _ => {}
        }
    }

    /// Menu « Outils » : commandes contribuées par les Mods, par catégorie.
    fn install_mod_commands(self: &Rc<Self>, mods: &[Value]) {
        let mut cmds: Vec<(String, String, String, Option<(String, String)>, bool)> = Vec::new();
        for m in mods {
            if matches!(m.get("state").and_then(Value::as_str), Some("disabled" | "incompatible")) {
                continue;
            }
            for c in m.pointer("/contributes/commands").and_then(Value::as_array).into_iter().flatten() {
                let id = c.get("id").and_then(Value::as_str).unwrap_or_default().to_string();
                let in_menu = c.get("menu").and_then(Value::as_bool) != Some(false);
                // Ctrl+Espace reste à l'éditeur, qui le passe aux Mods (run_editor_key).
                let shortcut = self.mod_shortcut(&id).filter(|(k, _)| !contributions::EDITOR_KEYS.contains(&k.as_str()));
                if id.is_empty() || (!in_menu && shortcut.is_none()) {
                    continue;
                }
                let title = c.get("title").and_then(Value::as_str).unwrap_or(&id).to_string();
                let category = c.get("category").and_then(Value::as_str).unwrap_or("Mods").to_string();
                cmds.push((id, title, category, shortcut, in_menu));
            }
        }
        // Tâches nommées des Mods (gestionnaire de tâches du Core).
        for t in self.task_definitions.borrow().iter() {
            let name = t.get("name").and_then(Value::as_str).unwrap_or_default();
            if name.is_empty() {
                continue;
            }
            let label = t.get("label").and_then(Value::as_str).filter(|l| !l.is_empty()).unwrap_or(name);
            cmds.push((format!("task:{name}"), label.to_string(), "Tâches".to_string(), None, true));
        }
        if *self.mod_commands.borrow() == cmds {
            return;
        }
        // Actions et raccourcis des Mods de l'installation précédente retirés.
        self.actions.borrow_mut().retain(|a| !a.id().starts_with("mod."));
        self.shortcuts.borrow_mut().retain(|(_, id)| !id.starts_with("mod."));
        self.palette_titles.borrow_mut().retain(|(id, _, _)| !id.starts_with("mod."));
        let mut categories: Vec<(String, Menu)> = Vec::new();
        for (id, title, category, shortcut, in_menu) in &cmds {
            let me = Rc::downgrade(self);
            let cmd = id.clone();
            // Un raccourci déjà pris par l'IDE ou un autre Mod reste à son premier détenteur.
            let shortcut = shortcut.clone().filter(|(key, _)| {
                let taken = Shortcut::parse(key).is_some_and(|sc| self.shortcuts.borrow().iter().any(|(s, _)| *s == sc));
                if taken {
                    self.panel.log(&format!("Raccourci {key} de {id} ignoré : déjà utilisé."));
                }
                !taken
            });
            let when = shortcut.as_ref().map(|(_, w)| w.clone()).unwrap_or_default();
            let a = self.action(&format!("mod.{id}"), title, shortcut.as_ref().map(|(k, _)| k.as_str()), move |w| {
                let _ = &me;
                if let Some(task) = cmd.strip_prefix("task:") {
                    w.post_to_mods(json!({"type": "runTask", "task": task}));
                    return;
                }
                if !when.is_empty() && !crate::mods::when(&when, &w.context_for(None, None, None)) {
                    return;
                }
                w.run_mod_command(&cmd, w.editor_args(), |w, r| {
                    if let Err(e) = r {
                        w.status.set_message(&e);
                        w.panel.log(&e);
                    }
                });
            });
            // Une commande hors menu mais avec un raccourci y figure quand
            // même : un raccourci n'est actif que dans un menu.
            let _ = in_menu;
            match categories.iter_mut().find(|(c, _)| c == category) {
                Some((_, m)) => *m = m.clone().action(&a),
                None => categories.push((category.clone(), Menu::new(category).action(&a))),
            }
        }
        let mut tools = Menu::new("Outils");
        for (_, m) in categories {
            tools = tools.submenu(m);
        }
        let mut menus = self.base_menus.borrow().clone();
        if !cmds.is_empty() {
            // Avant le menu Aide.
            let at = menus.len().saturating_sub(1);
            menus.insert(at, tools);
        }
        self.window.set_menu_bar(&menus);
        *self.mod_commands.borrow_mut() = cmds;
    }

    fn connect(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.sidebar.file_activated.connect(move |path| {
            if let Some(me) = me.upgrade() {
                me.open(path);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.changed.connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.refresh_status();
            }
        });
        let me = Rc::downgrade(self);
        self.editors.cursor_moved.connect(move |pos| {
            if let Some(me) = me.upgrade() {
                me.status.set_position(*pos);
                // Plusieurs curseurs : leur nombre dans la barre d'état.
                let n = me.editors.current_editor().map_or(1, |e| e.cursor_count());
                if n > 1 {
                    if let Some((l, c)) = *pos {
                        me.status.position.set_text(format!("Ligne {l}, colonne {c} ({n} curseurs)"));
                    }
                }
                me.show_mark_at_cursor();
            }
        });
        let me = Rc::downgrade(self);
        self.editors.message.connect(move |m| {
            if let Some(me) = me.upgrade() {
                me.status.set_message(m);
                me.panel.log(m);
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.view_action.connect(move |a| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": "viewAction", "view": a.view, "item": a.item, "action": a.action, "value": a.value}));
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.view_opened.connect(move |v| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": "viewOpened", "view": v}));
            }
        });
        // Volet de droite : mêmes évènements que les vues de la barre latérale.
        let me = Rc::downgrade(self);
        self.aside.view_action.connect(move |a| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": "viewAction", "view": a.view, "item": a.item, "action": a.action, "value": a.value}));
            }
        });
        let me = Rc::downgrade(self);
        self.aside.view_opened.connect(move |v| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": "viewOpened", "view": v}));
                me.refresh_view_titles();
            }
        });
        let me = Rc::downgrade(self);
        self.aside.toggle_requested.connect(move |id| {
            if let Some(me) = me.upgrade() {
                me.toggle_aside(Some(id));
            }
        });
        let me = Rc::downgrade(self);
        self.aside.insert_code.connect(move |code| {
            if let Some(me) = me.upgrade() {
                me.insert_at_cursor(code);
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.mod_enabled.connect(move |(id, on)| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": if *on { "enable" } else { "disable" }, "id": id}));
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.mod_trace_toggled.connect(move |(id, on)| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": "setTrace", "mod": id, "on": on}));
                if *on {
                    me.panel.log(&format!("Trace du protocole de {id} : messages dans ce panneau (→ vers le Mod, ← reçus)."));
                }
            }
        });
        self.wire_language();
        let me = Rc::downgrade(self);
        self.editors.editor_key.connect(move |k| {
            if let Some(me) = me.upgrade() {
                me.on_editor_key(k);
            }
        });
        let w = self.clone_weak();
        self.side_split.moved().connect(move |px| {
            if let (Some(me), true) = (w.upgrade(), *px > 0) {
                me.side_width.set(*px);
            }
        });
        let w = self.clone_weak();
        self.panel_split.moved().connect(move |px| {
            if let (Some(me), true) = (w.upgrade(), *px > 0) {
                me.panel_height.set(*px);
            }
        });
    }

    /// Référence faible vers soi, depuis `&self`.
    fn self_weak(&self) -> Weak<Self> {
        self.weak_self.borrow().clone()
    }

    fn clone_weak(self: &Rc<Self>) -> Weak<Self> {
        Rc::downgrade(self)
    }

    pub fn open(&self, path: &Path) {
        let custom = self.custom_editor_for(path);
        if let (Some(ed), Some(me)) = (custom, self.self_weak().upgrade()) {
            if me.open_custom_editor(path, &ed) {
                self.sidebar.reveal(path);
                self.refresh_status();
                return;
            }
        }
        self.editors.open(path);
        self.sidebar.reveal(path);
        self.refresh_status();
    }

    fn refresh_status(&self) {
        self.status.update(self.sidebar.branch().as_deref(), self.editors.current_info().as_ref(), &self.core_version);
    }

    // ── Volets ──

    pub fn toggle_sidebar(&self) {
        let visible = !self.sidebar.is_visible();
        self.sidebar.set_visible(visible);
        self.left_split.set_visible(visible);
        self.side_split.set_position(if visible { self.side_width.get() } else { 0 });
    }

    pub fn toggle_panel(&self) {
        let visible = !self.panel.is_visible();
        self.panel.set_visible(visible);
        self.panel_split.set_position(if visible { self.panel_height.get() } else { 0 });
    }

    /// Montre ou masque le volet de droite avec la vue `id` ; une autre vue
    /// que celle montrée prend sa place sans masquer le volet.
    pub fn toggle_aside(&self, id: Option<&str>) {
        let Some(id) = id.map(str::to_string).or_else(|| self.aside.default_id()) else { return };
        if self.aside.is_visible() && self.aside.current_id().as_deref() == Some(id.as_str()) {
            let width = self.aside_split.position();
            if width > 120 {
                self.aside_width.set(width);
            }
            self.aside.set_visible(false);
            self.aside_split.set_position(0);
            return;
        }
        self.show_aside(&id);
    }

    /// Montre la vue `id` dans le volet de droite.
    pub fn show_aside(&self, id: &str) {
        if !self.aside.has(id) {
            return;
        }
        if !self.aside.is_visible() {
            self.aside.set_visible(true);
            self.aside_split.set_position(self.aside_width.get());
        }
        self.aside.show(id);
    }

    pub fn show_view(&self, v: View) {
        if !self.sidebar.is_visible() {
            self.toggle_sidebar();
        }
        self.sidebar.show(v);
    }

    /// Change le thème ou le schéma, l'applique et l'enregistre.
    fn set_look(&self, change: impl FnOnce(&mut look::Prefs)) {
        let mut prefs = look::Prefs::load();
        change(&mut prefs);
        look::apply(&prefs);
        if let Err(e) = prefs.save() {
            self.status.set_message(&format!("Thème non enregistré : {e}"));
        }
    }

    // ── Actions et menus ──

    fn action(self: &Rc<Self>, id: &str, title: &str, shortcut: Option<&str>, f: impl Fn(&Workbench) + 'static) -> Action {
        let mut a = Action::new(id, title);
        if let Some(s) = shortcut {
            a = a.with_shortcut(s);
        }
        if let Some(sc) = shortcut.and_then(Shortcut::parse) {
            self.shortcuts.borrow_mut().push((sc, id.to_string()));
        }
        let me = Rc::downgrade(self);
        let action_id = id.to_string();
        a.triggered().connect(move |_| {
            if let Some(me) = me.upgrade() {
                // Une touche passée par l'éditeur peut aussi arriver par le
                // raccourci du menu (selon l'OS) : une seule exécution.
                let now = std::time::Instant::now();
                let mut last = me.last_trigger.borrow_mut();
                if let Some((src, t)) = last.as_ref() {
                    if *src == action_id && now.duration_since(*t).as_millis() < 40 && me.key_forwarding.get() != KeySource::None {
                        me.key_forwarding.set(KeySource::None);
                        return;
                    }
                }
                *last = Some((action_id.clone(), now));
                drop(last);
                f(&me);
            }
        });
        self.actions.borrow_mut().push(a.clone());
        self.palette_titles.borrow_mut().push((id.to_string(), title.to_string(), shortcut.map(str::to_string)));
        a
    }

    /// Touche gardée par un éditeur (F2, F5, F9, F12…) : l'action qui a ce
    /// raccourci. F2 dans un éditeur renomme le symbole, pas le fichier.
    fn on_editor_key(self: &Rc<Self>, k: &KeyEvent) {
        let m = k.modifiers;
        if k.key == Key::F(2) && !m.primary && !m.shift && !m.alt {
            return self.rename_symbol();
        }
        let id = self
            .shortcuts
            .borrow()
            .iter()
            .find(|(s, _)| s.key == k.key && s.primary == m.primary && s.shift == m.shift && s.alt == m.alt)
            .map(|(_, id)| id.clone());
        if let Some(id) = id {
            // Déjà déclenchée à l'instant par le raccourci du menu ?
            let recent = self.last_trigger.borrow().as_ref().is_some_and(|(src, t)| *src == id && t.elapsed().as_millis() < 40);
            if recent {
                return;
            }
            self.trigger_action(&id);
            self.key_forwarding.set(KeySource::Editor);
        }
    }

}


impl Workbench {

    /// Affiche le terminal (créé et démarré au premier appel).
    pub fn open_terminal(&self) {
        if !self.panel.is_visible() {
            self.toggle_panel();
        }
        // Assez de lignes pour travailler dans le terminal.
        if self.panel_height.get() < 240 {
            self.panel_height.set(240);
        }
        self.panel_split.set_position(self.panel_height.get());
        let term = self.terminal.borrow().clone();
        let term = match term {
            Some(t) => t,
            None => {
                let t = terminal::Terminal::new(self.sidebar.root());
                self.panel.terminal_page.add_widget(&t.root);
                *self.terminal.borrow_mut() = Some(t.clone());
                self.panel.show_terminal();
                t
            }
        };
        term.activate();
    }

    /// Déclenche l'action d'id `id` (page d'accueil, palette…).
    pub fn trigger_action(&self, id: &str) {
        let a = self.actions.borrow().iter().find(|a| a.id() == id).cloned();
        if let Some(a) = a {
            a.trigger();
        }
    }

    fn edit_command(&self, c: EditCommand) {
        if let Some(e) = self.editors.current_editor() {
            e.run_edit_command(c);
        }
    }

    /// Commande sur l'éditeur courant (rien sans document texte).
    /// Insère `text` à la place de la sélection de l'éditeur courant
    /// (bouton « Insérer » d'un bloc de code de l'assistant).
    fn insert_at_cursor(&self, text: &str) {
        match self.editors.current_editor() {
            Some(e) => {
                let (start, end) = e.selection();
                e.apply_edits(vec![(start, end, text.to_string())]);
                e.focus();
            }
            None => self.status.set_message("Ouvrez un fichier pour y insérer le code."),
        }
    }

    fn with_editor(&self, f: impl FnOnce(&Rc<code_editor::CodeEditor>)) {
        if let Some(e) = self.editors.current_editor() {
            f(&e);
        }
    }

    /// Rouvrir les fichiers au démarrage (`editor.restoreSession`, oui par défaut).
    fn restore_enabled(&self) -> bool {
        mods::load_settings(&self.sidebar.root()).get(settings_page::RESTORE_SESSION).and_then(Value::as_bool).unwrap_or(true)
    }

    /// Enregistre les fichiers ouverts, l'onglet actif et les curseurs du dossier.
    pub fn save_session(&self) {
        if !self.restore_enabled() {
            return;
        }
        let files = self.editors.open_documents().into_iter().map(|(p, e)| {
            let (l, c) = e.cursor();
            (p, l, c)
        });
        let s = crate::session::Session { files: files.collect(), active: self.editors.current_path() };
        if let Err(e) = crate::session::save(&self.current_location(), &s) {
            self.panel.log(&format!("Session non enregistrée : {e}"));
        }
    }

    /// Rouvre les fichiers de la dernière session sur ce dossier.
    pub fn restore_session(&self) {
        if !self.restore_enabled() {
            return;
        }
        let Some(s) = crate::session::load(&self.current_location()) else { return };
        for (p, line, col) in &s.files {
            self.open(p);
            if let Some(e) = self.editors.editor_for(p) {
                e.go_to_line(*line, Some(*col));
            }
        }
        if let Some(a) = &s.active {
            self.open(a);
        }
    }

    /// Ctrl+, : page Paramètres (apparence, éditeur, Mods).
    fn open_settings(self: &Rc<Self>) {
        let existing = self.settings_page.borrow().clone();
        let page = match existing {
            Some(p) => p,
            None => {
                let p = settings_page::SettingsPage::new();
                let w = Rc::downgrade(self);
                p.setting_changed.connect(move |(m, key, value, workspace)| {
                    if let Some(me) = w.upgrade() {
                        let target = if *workspace { "workspace" } else { "user" };
                        me.post_to_mods(json!({"type": "updateSetting", "mod": m, "key": key, "value": value, "target": target}));
                        me.status.set_message(&format!("Paramètre « {key} » enregistré ({}).", if *workspace { "projet" } else { "utilisateur" }));
                    }
                });
                let w = Rc::downgrade(self);
                p.mod_toggled.connect(move |(id, on)| {
                    if let Some(me) = w.upgrade() {
                        me.post_to_mods(json!({"type": if *on { "enable" } else { "disable" }, "id": id}));
                    }
                });
                let w = Rc::downgrade(self);
                p.shell_setting.connect(move |(key, value)| {
                    let Some(me) = w.upgrade() else { return };
                    let (user, _) = mods::settings_files(&me.sidebar.root());
                    match mods::write_top_setting(&user, key, value.clone()) {
                        Ok(()) => me.status.set_message(&format!("Paramètre « {key} » enregistré.")),
                        Err(e) => me.show_error("Paramètre non enregistré", &e),
                    }
                });
                let w = Rc::downgrade(self);
                p.open_file.connect(move |workspace| {
                    let Some(me) = w.upgrade() else { return };
                    let (user, ws) = mods::settings_files(&me.sidebar.root());
                    let file = if *workspace { ws } else { user };
                    if !file.exists() {
                        if let Err(e) = mods::write_top_setting(&file, "$schema", Value::Null) {
                            return me.show_error("Fichier de paramètres impossible à créer", &e);
                        }
                    }
                    me.open(&file);
                });
                let w = Rc::downgrade(self);
                p.action.connect(move |id| {
                    if let Some(me) = w.upgrade() {
                        me.trigger_action(id);
                    }
                });
                *self.settings_page.borrow_mut() = Some(p.clone());
                p
            }
        };
        let shell = mods::load_settings(&self.sidebar.root());
        page.set_data(&self.last_mods.borrow(), &shell);
        self.editors.open_tool("settings", "Paramètres", StandardIcon::Settings, &page.root);
        page.focus_search();
    }

    /// Les Mods ont changé : la page Paramètres ouverte suit.
    fn refresh_settings_page(&self) {
        let page = self.settings_page.borrow().clone();
        if let Some(p) = page.filter(|_| self.editors.tool_open("settings")) {
            p.set_data(&self.last_mods.borrow(), &mods::load_settings(&self.sidebar.root()));
        }
    }

    /// Ctrl+G : demande une ligne (et une colonne : « 12:5 »).
    fn prompt_go_to_line(&self) {
        let Some(e) = self.editors.current_editor() else { return };
        let (line, _) = e.cursor();
        let n = e.line_count();
        let input = nativeui::system::DialogInput { text: line.to_string(), placeholder: format!("1 à {n}"), selection: None };
        let w = Rc::downgrade(&e);
        nativeui::system::ask_text(Some(&self.window), "Aller à la ligne", &format!("Ligne (1 à {n}), ou ligne:colonne."), "Aller", input, move |t| {
            let (Some(e), Some(t)) = (w.upgrade(), t) else { return };
            let mut parts = t.trim().splitn(2, [':', ',']);
            let Some(line) = parts.next().and_then(|l| l.trim().parse::<usize>().ok()) else { return };
            let col = parts.next().and_then(|c| c.trim().parse::<usize>().ok());
            e.go_to_line(line, col);
        });
    }

    fn install_actions(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        let weak = move || me.upgrade();
        let w2 = weak.clone();
        let new_file = self.action("file.new", "Nouveau fichier…", Some("Primary+N"), move |w| {
            if let Some(me) = w2() {
                me.prompt_new_file(&w.new_item_dir());
            }
        });
        let w2 = weak.clone();
        let new_folder = self.action("file.new_folder", "Nouveau dossier…", None, move |w| {
            if let Some(me) = w2() {
                me.prompt_new_folder(&w.new_item_dir());
            }
        });
        let w2 = weak.clone();
        let open_file = self.action("file.open", "Ouvrir un fichier…", Some("Primary+O"), move |_| {
            if let Some(me) = w2() {
                me.open_file_dialog();
            }
        });
        let w2 = weak.clone();
        let open_folder = self.action("file.open_folder", "Ouvrir un dossier…", Some("Primary+Alt+O"), move |_| {
            if let Some(me) = w2() {
                me.open_folder_dialog();
            }
        });
        let w2 = weak.clone();
        let ws_new = self.action("workspace.new", "Nouvel espace de travail…", None, move |_| {
            if let Some(me) = w2() {
                me.new_workspace_dialog();
            }
        });
        let w2 = weak.clone();
        let ws_open = self.action("workspace.open", "Ouvrir un espace de travail…", None, move |_| {
            if let Some(me) = w2() {
                me.open_workspace_dialog();
            }
        });
        let w2 = weak.clone();
        let ws_add = self.action("workspace.add_folder", "Ajouter un dossier à l'espace de travail…", None, move |_| {
            if let Some(me) = w2() {
                me.add_folder_dialog();
            }
        });
        let w2 = weak.clone();
        let ws_save = self.action("workspace.save_as", "Enregistrer l'espace de travail sous…", None, move |_| {
            if let Some(me) = w2() {
                me.save_workspace_as();
            }
        });
        let mut recent_menu = Menu::new("Ouvrir récent");
        for (n, dir) in recent_others(&self.current_location()).into_iter().take(8).enumerate() {
            let w2 = weak.clone();
            let title = dir.display().to_string();
            let a = self.action(&format!("file.recent.{n}"), &title, None, move |_| {
                if let Some(me) = w2() {
                    me.open_folder(&dir);
                }
            });
            recent_menu = recent_menu.action(&a);
        }
        let w2 = weak.clone();
        let rename = self.action("file.rename", "Renommer…", Some("F2"), move |w| {
            if let (Some(me), Some(p)) = (w2(), w.sidebar.focused().or_else(|| w.editors.current_path())) {
                me.prompt_rename(&p);
            }
        });
        let w2 = weak.clone();
        let delete = self.action("file.delete", "Mettre à la corbeille", None, move |w| {
            if let (Some(me), Some(p)) = (w2(), w.sidebar.focused().or_else(|| w.editors.current_path())) {
                me.confirm_delete(&p);
            }
        });
        let reveal = self.action("file.reveal", sidebar::reveal_label(), None, |w| {
            if let Some(p) = w.editors.current_path().or_else(|| w.sidebar.focused()) {
                if let Err(e) = nativeui::system::reveal_in_file_manager(&p) {
                    w.show_error("Impossible d'afficher l'élément", &e);
                }
            }
        });
        let w2 = weak.clone();
        let welcome = self.action("help.welcome", "Page d'accueil", None, move |_| {
            if let Some(me) = w2() {
                me.editors.show_welcome();
            }
        });
        let undo = self.action("edit.undo", "Annuler", None, |w| w.edit_command(EditCommand::Undo));
        let redo = self.action("edit.redo", "Rétablir", None, |w| w.edit_command(EditCommand::Redo));
        let cut = self.action("edit.cut", "Couper", None, |w| w.edit_command(EditCommand::Cut));
        let copy = self.action("edit.copy", "Copier", None, |w| w.edit_command(EditCommand::Copy));
        let paste = self.action("edit.paste", "Coller", None, |w| w.edit_command(EditCommand::Paste));
        let select_all = self.action("edit.select_all", "Tout sélectionner", None, |w| w.edit_command(EditCommand::SelectAll));
        let save = self.action("file.save", "Enregistrer", Some("Primary+S"), |w| w.editors.save_current());
        let save_all = self.action("file.save_all", "Tout enregistrer", Some("Primary+Alt+S"), |w| w.editors.save_all());
        let w2 = weak.clone();
        let close = self.action("file.close", "Fermer l'éditeur", Some("Primary+W"), move |_| {
            if let Some(me) = w2() {
                me.editors.close_current();
            }
        });
        let w2 = weak.clone();
        let settings = self.action("app.settings", "Paramètres…", Some("Primary+,"), move |_| {
            if let Some(me) = w2() {
                me.open_settings();
            }
        });
        let w2 = weak.clone();
        let quit = self.action("app.quit", "Quitter", Some("Primary+Q"), move |_| {
            if let Some(me) = w2() {
                me.request_quit();
            }
        });

        let format = self.action("edit.format", "Mettre en forme le document", Some("Shift+Alt+F"), |w| w.format_document());
        let find = self.action("edit.find_in_files", "Rechercher dans les fichiers", Some("Primary+Shift+F"), |w| w.show_view(View::Search));
        // Recherche dans le document (barre en haut de l'éditeur).
        let find_doc = self.action("edit.find", "Rechercher…", Some("Primary+F"), |w| w.with_editor(|e| e.open_find(false)));
        let replace_doc = self.action("edit.replace", "Remplacer…", Some("Primary+H"), |w| w.with_editor(|e| e.open_find(true)));
        let find_next = self.action("edit.find_next", "Occurrence suivante", Some("F3"), |w| w.with_editor(|e| e.find_next(false)));
        let find_prev = self.action("edit.find_previous", "Occurrence précédente", Some("Shift+F3"), |w| w.with_editor(|e| e.find_next(true)));

        // Sélection : curseurs multiples et lignes.
        let add_next = self.action("selection.add_next", "Ajouter l'occurrence suivante", Some("Primary+D"), |w| w.with_editor(|e| e.add_next_occurrence()));
        let all_occ = self.action("selection.all_occurrences", "Sélectionner toutes les occurrences", Some("Primary+Shift+L"), |w| w.with_editor(|e| e.select_all_occurrences()));
        let cursor_up = self.action("selection.cursor_above", "Ajouter un curseur au-dessus", Some("Primary+Alt+Up"), |w| w.with_editor(|e| e.add_cursor_vertical(true)));
        let cursor_down = self.action("selection.cursor_below", "Ajouter un curseur en dessous", Some("Primary+Alt+Down"), |w| w.with_editor(|e| e.add_cursor_vertical(false)));
        let line_up = self.action("selection.move_line_up", "Déplacer la ligne vers le haut", Some("Alt+Up"), |w| w.with_editor(|e| e.move_lines(true)));
        let line_down = self.action("selection.move_line_down", "Déplacer la ligne vers le bas", Some("Alt+Down"), |w| w.with_editor(|e| e.move_lines(false)));
        let copy_up = self.action("selection.copy_line_up", "Dupliquer la ligne au-dessus", Some("Shift+Alt+Up"), |w| w.with_editor(|e| e.copy_lines(true)));
        let copy_down = self.action("selection.copy_line_down", "Dupliquer la ligne en dessous", Some("Shift+Alt+Down"), |w| w.with_editor(|e| e.copy_lines(false)));
        let delete_line = self.action("selection.delete_line", "Supprimer la ligne", Some("Primary+Shift+K"), |w| w.with_editor(|e| e.delete_lines()));

        // Pliage du code (blocs repérés par l'indentation, tous langages).
        let fold = self.action("fold.fold", "Replier le bloc", Some("Primary+-"), |w| w.with_editor(|e| e.fold()));
        let unfold = self.action("fold.unfold", "Déplier le bloc", Some("Primary+="), |w| w.with_editor(|e| e.unfold()));
        let fold_all = self.action("fold.fold_all", "Tout replier", Some("Primary+Alt+-"), |w| w.with_editor(|e| e.fold_all()));
        let unfold_all = self.action("fold.unfold_all", "Tout déplier", Some("Primary+Alt+="), |w| w.with_editor(|e| e.unfold_all()));
        let go_line = self.action("nav.line", "Aller à la ligne…", Some("Primary+G"), |w| w.prompt_go_to_line());

        let explorer = self.action("view.explorer", "Explorateur", Some("Primary+Shift+E"), |w| w.show_view(View::Explorer));
        let search = self.action("view.search", "Recherche", None, |w| w.show_view(View::Search));
        let scm = self.action("view.scm", "Contrôle de code source", Some("Primary+Shift+G"), |w| w.show_view(View::SourceControl));
        let run_view = self.action("view.run", "Exécution et débogage", Some("Primary+Shift+D"), |w| w.show_view(View::Run));
        let mods = self.action("view.mods", "Mods", Some("Primary+Shift+X"), |w| w.show_view(View::Mods));
        let sidebar = self.action("view.sidebar", "Afficher ou masquer la barre latérale", Some("Primary+B"), |w| w.toggle_sidebar());
        let panel = self.action("view.panel", "Afficher ou masquer le panneau", Some("Primary+J"), |w| w.toggle_panel());
        let aside = self.action("view.aside", "Afficher ou masquer le volet de droite (assistant)", Some("Primary+Alt+B"), |w| w.toggle_aside(None));
        let problems = self.action("view.problems", "Problèmes", Some("Primary+Shift+M"), |w| {
            if !w.panel.is_visible() {
                w.toggle_panel();
            }
            w.panel.show_problems();
        });
        let terminal = self.action("view.terminal", "Terminal", Some("Alt+F12"), |w| w.open_terminal()).with_icon(StandardIcon::Terminal);
        let refresh = self.action("view.refresh", "Actualiser l'explorateur", None, |w| w.sidebar.refresh_tree());
        let palette = self.action("view.command_palette", "Palette de commandes…", Some("Primary+Shift+P"), |w| {
            if let Some(me) = w.self_weak().upgrade() {
                me.show_command_palette();
            }
        });

        // Navigation et refactorisation (serveurs de langage).
        let definition = self.action("nav.definition", "Aller à la définition", Some("F12"), |w| w.go_to_definition());
        let references = self.action("nav.references", "Rechercher toutes les références", Some("Shift+F12"), |w| w.find_references());
        let symbols = self.action("nav.symbols", "Symboles du fichier", Some("Primary+Shift+O"), |w| w.document_symbols());
        let hover = self.action("nav.hover", "Afficher la documentation", Some("Primary+Shift+I"), |w| w.show_hover());
        let w2 = weak.clone();
        let rename_symbol = self.action("nav.rename", "Renommer le symbole (F2 dans l'éditeur)", None, move |_| {
            if let Some(me) = w2() {
                me.rename_symbol();
            }
        });
        let quick_fix = self.action("nav.quick_fix", "Actions rapides et correctifs", Some("Primary+."), |w| w.quick_fix());
        let organize = self.action("nav.organize_imports", "Organiser les imports", Some("Shift+Alt+O"), |w| w.organize_imports());

        // Construire, exécuter, déboguer : débogueurs déclarés par les Mods.
        let build = self.action("run.build", "Construire", Some("Primary+Shift+B"), |w| w.run_build()).with_icon(StandardIcon::Build);
        let start = self.action("run.start", "Démarrer ou continuer le débogage", Some("F5"), |w| w.debug_start_or_continue()).with_icon(StandardIcon::Play);
        let start_nodebug = self.action("run.start_nodebug", "Exécuter sans débogage", Some("Primary+F5"), |w| w.debug_start(true));
        let stop = self.action("run.stop", "Arrêter", Some("Shift+F5"), |w| w.debug_stop()).with_icon(StandardIcon::Stop);
        let pause = self.action("run.pause", "Suspendre", Some("F6"), |w| w.debug_step("pause"));
        let step_over = self.action("run.step_over", "Pas à pas principal", Some("F8"), |w| w.debug_step("next"));
        let step_into = self.action("run.step_into", "Pas à pas détaillé", Some("F7"), |w| w.debug_step("stepIn"));
        let step_out = self.action("run.step_out", "Pas à pas sortant", Some("Shift+F8"), |w| w.debug_step("stepOut"));
        let choose_target = self.action("run.choose_target", "Choisir le fichier à exécuter…", None, |w| {
            w.show_view(View::Run);
            w.refresh_run_candidates();
        });
        let target_current = self.action("run.target_current", "Exécuter le document courant (oublier le choix)", None, |w| w.set_run_target(None));
        let breakpoint = self.action("run.toggle_breakpoint", "Basculer le point d'arrêt", Some("F9"), |w| w.toggle_breakpoint());

        // Thèmes : mêmes couleurs sur tous les OS.
        let mut theme_menu = Menu::new("Thème");
        for t in look::themes() {
            let id = t.id;
            let a = self.action(&format!("look.theme.{id}"), t.title, None, move |w| w.set_look(|p| p.theme = id.to_string()));
            theme_menu = theme_menu.action(&a);
        }
        theme_menu = theme_menu.separator();
        for (id, title, scheme) in [("dark", "Sombre", ColorScheme::Dark), ("light", "Clair", ColorScheme::Light), ("system", "Comme le système", ColorScheme::System)] {
            let a = self.action(&format!("look.scheme.{id}"), title, None, move |w| w.set_look(|p| p.scheme = scheme));
            theme_menu = theme_menu.action(&a);
        }

        let about = self.action("help.about", "À propos d'EuropaIDE", None, |w| {
            let m = format!("EuropaIDE {} — Core {} — licence MIT", env!("EUROPA_APP_VERSION"), w.core_version);
            w.status.set_message(&m);
            w.panel.log(&m);
            w.panel.show_output();
        });

        let menus = vec![
            Menu::new("Fichier")
                .action(&new_file)
                .action(&new_folder)
                .separator()
                .action(&open_file)
                .action(&open_folder)
                .submenu(recent_menu)
                .separator()
                .action(&ws_new)
                .action(&ws_open)
                .action(&ws_add)
                .action(&ws_save)
                .separator()
                .action(&save)
                .action(&save_all)
                .separator()
                .action(&rename)
                .action(&delete)
                .action(&reveal)
                .separator()
                .action(&close)
                .separator()
                .action(&settings)
                .separator()
                .action(&quit),
            Menu::new("Édition")
                .action(&undo)
                .action(&redo)
                .separator()
                .action(&cut)
                .action(&copy)
                .action(&paste)
                .action(&select_all)
                .separator()
                .action(&format)
                .action(&organize)
                .action(&quick_fix)
                .action(&rename_symbol)
                .separator()
                .action(&find_doc)
                .action(&replace_doc)
                .action(&find_next)
                .action(&find_prev)
                .action(&find),
            Menu::new("Sélection")
                .action(&add_next)
                .action(&all_occ)
                .action(&cursor_up)
                .action(&cursor_down)
                .separator()
                .action(&line_up)
                .action(&line_down)
                .action(&copy_up)
                .action(&copy_down)
                .action(&delete_line),
            Menu::new("Affichage")
                .action(&palette)
                .separator()
                .action(&explorer)
                .action(&search)
                .action(&scm)
                .action(&run_view)
                .action(&mods)
                .separator()
                .action(&sidebar)
                .action(&panel)
                .action(&aside)
                .action(&problems)
                .action(&terminal)
                .separator()
                .submenu(Menu::new("Pliage").action(&fold).action(&unfold).action(&fold_all).action(&unfold_all))
                .separator()
                .submenu(theme_menu)
                .separator()
                .action(&refresh),
            Menu::new("Aller").action(&go_line).separator().action(&definition).action(&references).action(&symbols).separator().action(&hover),
            Menu::new("Exécuter")
                .action(&start)
                .action(&start_nodebug)
                .action(&stop)
                .separator()
                .action(&choose_target)
                .action(&target_current)
                .separator()
                .action(&pause)
                .action(&step_over)
                .action(&step_into)
                .action(&step_out)
                .separator()
                .action(&breakpoint)
                .separator()
                .action(&build),
            Menu::new("Aide").action(&welcome).action(&about),
        ];
        self.window.set_menu_bar(&menus);
        *self.base_menus.borrow_mut() = menus;
        // Construire, exécuter, déboguer et « Aller au fichier » sont dans la
        // barre d'outils de la fenêtre (ui/workbench.nuiv).
        let me = Rc::downgrade(self);
        self.goto_file.text_changed().connect(move |q| {
            if let Some(me) = me.upgrade() {
                me.sidebar.filter(q);
            }
        });
    }

    pub fn show(&self) {
        self.window.show();
    }
}

/// Dossiers récents, sans le dossier ouvert.
fn recent_others(root: &Path) -> Vec<PathBuf> {
    if cfg!(test) {
        return Vec::new();
    }
    recent::folders().into_iter().filter(|p| p != root).collect()
}

// ── Barre d'état ────────────────────────────────────────────────────────

/// Barre d'état : branche, message, langage, encodage, fin de ligne, Core.
pub struct StatusBar {
    /// Branche Git, dans la barre d'outils (clic : contrôle de code source,
    /// ou la commande du Mod Git quand il la fournit).
    branch: PushButton,
    branch_command: RefCell<Option<String>>,
    /// Nom du projet ou de l'espace de travail, dans la barre d'outils.
    pub project: PushButton,
    /// Éléments posés par les Mods (branche Git, conteneurs…), par id.
    mod_box: HBoxLayout,
    mod_items: RefCell<Vec<(String, PushButton)>>,
    message: Label,
    position: Label,
    language: Label,
    encoding: Label,
    eol: Label,
    core: Label,
    mod_commands: RefCell<HashMap<String, String>>,
    /// Fichier lancé par F5 (clic : vue Exécution et débogage).
    pub run_target: PushButton,
}

/// Ce que la barre d'état montre du document courant.
pub struct DocInfo {
    pub language: &'static str,
    pub line_ending: &'static str,
    pub lines: usize,
}

impl StatusBar {
    /// Barre d'état décrite dans ui/workbench.nuiv (`#status-bar`).
    fn new(view: &nativeui::View) -> Self {
        Self {
            branch: view.get("branch-button"),
            branch_command: RefCell::new(None),
            project: view.get("project-button"),
            mod_box: view.get("mod-items"),
            mod_items: RefCell::new(Vec::new()),
            message: view.get("message"),
            position: view.get("position"),
            language: view.get("language"),
            encoding: view.get("encoding"),
            eol: view.get("eol"),
            core: view.get("core"),
            mod_commands: RefCell::new(HashMap::new()),
            run_target: view.get("run-target"),
        }
    }

    /// Nom du fichier lancé par F5 (sans choix : le document courant).
    pub fn set_run_target(&self, name: Option<String>) {
        self.run_target.set_text(name.unwrap_or_else(|| "Document courant".into()));
    }

    /// Clic sur la branche : commande du Mod Git, sinon la vue Git.
    fn wire_branch(&self, wb: &Rc<Workbench>) {
        let me = Rc::downgrade(wb);
        self.branch.clicked().connect(move |_| {
            let Some(me) = me.upgrade() else { return };
            let command = me.status.branch_command.borrow().clone();
            match command.as_deref() {
                Some(c) if c.starts_with("workbench:") => me.trigger_action(&c["workbench:".len()..]),
                Some(c) if !c.is_empty() => me.run_mod_command(c, json!([]), |w, r| {
                    if let Err(e) = r {
                        w.status.set_message(&e);
                    }
                }),
                _ => me.show_view(View::SourceControl),
            }
        });
    }

    /// Élément de la barre d'état posé par un Mod : `{id, text, tooltip,
    /// icon, command}` ; un texte vide le retire. L'élément « git.branch »
    /// remplace l'affichage intégré de la branche.
    fn set_mod_item(&self, wb: &Rc<Workbench>, e: &Value) {
        let id = e.get("id").and_then(Value::as_str).unwrap_or_default().to_string();
        let text = e.get("text").and_then(Value::as_str).unwrap_or_default().to_string();
        if id.is_empty() {
            return;
        }
        // La branche du Mod Git prend la place de la branche intégrée, dans
        // la barre d'outils.
        if id == "git.branch" {
            let command = e.get("command").and_then(Value::as_str).map(str::to_string);
            *self.branch_command.borrow_mut() = if text.is_empty() { None } else { command };
            if !text.is_empty() {
                self.branch.set_text(text);
                self.branch.set_tool_tip(e.get("tooltip").and_then(Value::as_str).unwrap_or_default());
            }
            return;
        }
        let mut items = self.mod_items.borrow_mut();
        let existing = items.iter().position(|(i, _)| *i == id);
        if text.is_empty() {
            if let Some(i) = existing {
                let (_, b) = items.remove(i);
                self.mod_box.remove_widget(&b);
                b.delete_later();
            }
            return;
        }
        let button = match existing {
            Some(i) => items[i].1.clone(),
            None => {
                let b = PushButton::new("");
                b.add_class("status-item");
                self.mod_box.add_widget(&b);
                let me = Rc::downgrade(wb);
                let item_id = id.clone();
                b.clicked().connect(move |_| {
                    let Some(me) = me.upgrade() else { return };
                    let command = me.status.mod_commands.borrow().get(&item_id).cloned();
                    if let Some(action) = command.as_deref().and_then(|c| c.strip_prefix("workbench:")) {
                        // Élément de Mod qui ouvre une action de l'interface.
                        me.trigger_action(action);
                    } else if let Some(c) = command {
                        me.run_mod_command(&c, json!([]), |w, r| {
                            if let Err(e) = r {
                                w.status.set_message(&e);
                            }
                        });
                    }
                });
                items.push((id.clone(), b.clone()));
                b
            }
        };
        match e.get("icon").and_then(Value::as_str).and_then(mod_views::icon) {
            Some(i) => button.set_icon(i),
            None => {}
        }
        button.set_text(text);
        button.set_tool_tip(e.get("tooltip").and_then(Value::as_str).unwrap_or_default());
        let command = e.get("command").and_then(Value::as_str).unwrap_or_default().to_string();
        self.mod_commands.borrow_mut().insert(id.clone(), command);
    }

    fn update(&self, branch: Option<&str>, doc: Option<&DocInfo>, core: &str) {
        if self.branch_command.borrow().is_none() {
            self.branch.set_text(branch.unwrap_or("pas de dépôt Git"));
        }
        match doc {
            Some(d) => {
                self.language.set_text(d.language);
                self.eol.set_text(d.line_ending);
                self.encoding.set_visible(true);
                self.language.set_tool_tip(&format!("{} lignes", d.lines));
            }
            None => {
                self.language.set_text("");
                self.eol.set_text("");
                self.encoding.set_visible(false);
            }
        }
        self.core.set_text(format!("Core {core}"));
    }

    /// Position du curseur (ligne, colonne), masquée sans éditeur.
    pub fn set_position(&self, pos: Option<(usize, usize)>) {
        match pos {
            Some((l, c)) => self.position.set_text(format!("Ligne {l}, colonne {c}")),
            None => self.position.set_text(""),
        }
    }

    pub fn set_message(&self, m: &str) {
        self.message.set_text(m);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::{headless_app, TempDir};
    use nativeui_platform::{Mutation, Prop, UiEvent};

    #[test]
    fn settings_page_opens_once_from_its_shortcut() {
        let (_app, _b) = headless_app();
        let d = TempDir::new();
        let wb = Workbench::new(d.0.clone(), "0.1.0".into());
        let tabs = wb.editors.tabs.count();
        wb.trigger_action("app.settings");
        assert!(wb.editors.tool_open("settings"));
        assert_eq!(wb.editors.tabs.count(), tabs + 1);
        wb.trigger_action("app.settings");
        assert_eq!(wb.editors.tabs.count(), tabs + 1, "une seule page Paramètres");
        assert!(wb.shortcuts.borrow().iter().any(|(s, id)| id == "app.settings" && s.primary && s.key == Key::Char(',')));
    }

    #[test]
    fn style_sheets_are_valid() {
        for (name, text) in [
            ("europaide.nuis", include_str!("../../ui/europaide.nuis")),
            ("theme-exemple.nuis", include_str!("../../ui/theme-exemple.nuis")),
        ] {
            if let Err(e) = StyleSheet::parse(text) {
                panic!("ui/{name}:{e}");
            }
        }
    }

    #[test]
    fn workbench_opens_saves_and_toggles_panes() {
        let (_app, b) = headless_app();
        let d = TempDir::new();
        std::fs::create_dir_all(d.0.join("src")).unwrap();
        let file = d.0.join("src/lib.rs");
        std::fs::write(&file, "pub fn f() {}\n").unwrap();

        let wb = Workbench::new(d.0.clone(), "0.1.0".into());
        let log = b.take_log();
        // Menus installés, avec raccourci d'enregistrement.
        let menus = log.iter().rev().find_map(|m| match m {
            Mutation::Set { prop: Prop::MenuBar(m), .. } => Some(m.clone()),
            _ => None,
        });
        assert_eq!(menus.expect("menus").len(), 7);

        wb.open(&file);
        assert_eq!(wb.editors.tabs.count(), 2);
        // L'explorateur a déplié « src » pour montrer le fichier.
        assert!(wb.sidebar.root().join("src").is_dir());

        b.fire(UiEvent::ActionTriggered(wb.window.widget_id(), "view.sidebar".into()));
        assert!(!wb.sidebar.is_visible());
        b.fire(UiEvent::ActionTriggered(wb.window.widget_id(), "view.sidebar".into()));
        assert!(wb.sidebar.is_visible());
        b.fire(UiEvent::ActionTriggered(wb.window.widget_id(), "view.panel".into()));
        assert!(!wb.panel.is_visible());

        b.fire(UiEvent::ActionTriggered(wb.window.widget_id(), "file.save".into()));
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "pub fn f() {}\n");
    }
}
