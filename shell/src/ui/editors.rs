//! Zone d'édition : un onglet par document, plus la page d'accueil.
//!
//! Chaque document est un [`CodeEditor`] : vue dessinée sur le `Canvas` de
//! NativeUI, texte dans le tampon du Core (`eu::text::TextBuffer`).

use std::cell::{Cell, RefCell};
use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;

use nativeui::system::{self, ButtonRole, Dialog, DialogButton, DialogKind};

use super::code_editor::{CodeEditor, EditCommand};
use super::sidebar::file_icon;
use super::welcome::Welcome;
use super::DocInfo;
use crate::core_ffi::{LineEnding, Pos};
use crate::workspace;

enum Page {
    Welcome(Rc<Welcome>),
    /// Éditeur, sous son fil d'Ariane (dossiers › fichier).
    Editor(Rc<CodeEditor>, EditorPage),
    /// Autre vue d'un fichier (diagramme UML…).
    Custom(Rc<dyn CustomDoc>),
}

/// Document affiché par une vue autre que l'éditeur de texte (diagramme
/// UML…) : il s'enregistre lui-même.
pub trait CustomDoc {
    fn widget(&self) -> &VBoxLayout;
    fn is_modified(&self) -> bool;
    fn save(&self, path: &Path) -> Result<(), String>;
}

/// Contenu d'un onglet de document : fil d'Ariane au-dessus de l'éditeur.
struct EditorPage {
    root: VBoxLayout,
    crumbs: HBoxLayout,
}

struct Doc {
    page: Page,
    path: Option<PathBuf>,
    modified: bool,
}

pub struct Editors {
    pub tabs: TabWidget,
    docs: RefCell<Vec<Doc>>,
    /// Dossier ouvert (début du fil d'Ariane).
    root: RefCell<PathBuf>,
    /// Commande de la page d'accueil (id d'action du workbench, ou
    /// « recent:<dossier> »).
    pub welcome_command: Signal<String>,
    /// Document courant ou état d'un document changé (barre d'état).
    pub changed: Signal<()>,
    /// Message pour la barre d'état et la sortie.
    pub message: Signal<String>,
    /// Position du curseur du document courant (ligne, colonne).
    pub cursor_moved: Signal<Option<(usize, usize)>>,
    /// Fichier ouvert dans un nouvel onglet.
    pub opened: Signal<PathBuf>,
    /// Fichier enregistré.
    pub saved: Signal<PathBuf>,
    /// Onglet d'un fichier fermé.
    pub closed: Signal<PathBuf>,
    /// Texte d'un document modifié.
    pub text_changed: Signal<PathBuf>,
    /// Complétion demandée dans un document (caractère déclencheur).
    pub completion_requested: Signal<(PathBuf, Option<char>)>,
    /// Ctrl+clic sur un symbole.
    pub definition_requested: Signal<(PathBuf, Pos)>,
    /// Clic dans la colonne des points d'arrêt (ligne à partir de 0).
    pub breakpoint_toggled: Signal<(PathBuf, usize)>,
    /// Clic sur l'icône ▶ d'une fonction `main` (ligne à partir de 0).
    pub run_requested: Signal<(PathBuf, usize)>,
    /// Choix dans une liste ouverte par `CodeEditor::show_choices`.
    pub choice_made: Signal<(PathBuf, usize)>,
    /// Touche non traitée par un éditeur (raccourcis F5, F12…).
    pub editor_key: Signal<KeyEvent>,
    /// Commande du menu contextuel de l'éditeur (id d'action du workbench).
    pub context_command: Signal<String>,
    /// Pointeur immobile sur un mot (documentation au survol).
    pub hover_requested: Signal<(PathBuf, Pos)>,
    /// Ctrl+Espace : menu « Générer ».
    pub generate_requested: Signal<PathBuf>,
    /// Éléments cochés dans une liste de `CodeEditor::show_checklist`.
    pub choices_checked: Signal<(PathBuf, Vec<usize>)>,
    /// Pause de frappe dans un document : proposition de l'IA possible.
    pub inline_requested: Signal<PathBuf>,
    /// Modèle d'IA disponible : complétion en ligne et entrées « Assistant »
    /// du menu contextuel.
    ai: Cell<AiMenu>,
    /// Avant l'enregistrement demandé d'un document texte : si le crochet
    /// renvoie true, il appellera lui-même `save_path_now` (participants
    /// des Mods : modifications appliquées d'abord).
    pub before_save: RefCell<Option<Rc<dyn Fn(&Path) -> bool>>>,
    /// Entrées des Mods pour le menu contextuel de l'éditeur :
    /// chemin -> [(commande, titre)] ; choisies, elles émettent
    /// `context_command` « mod:<commande> ».
    pub extra_context: RefCell<Option<Rc<dyn Fn(&Path) -> Vec<(String, String)>>>>,
}

/// Ce que l'IA propose dans l'éditeur.
#[derive(Clone, Copy, Default, PartialEq, Eq, Debug)]
pub struct AiMenu {
    /// Entrées « Commenter / Expliquer / Discuter » du menu contextuel.
    pub menu: bool,
    /// Propositions en gris pendant la frappe.
    pub inline: bool,
}

impl Editors {
    pub fn new() -> Rc<Self> {
        let tabs = TabWidget::new();
        tabs.set_hexpand(true);
        tabs.set_vexpand(true);
        let me = Rc::new(Self {
            tabs,
            docs: RefCell::new(Vec::new()),
            root: RefCell::new(PathBuf::new()),
            welcome_command: Signal::new(),
            changed: Signal::new(),
            message: Signal::new(),
            cursor_moved: Signal::new(),
            opened: Signal::new(),
            saved: Signal::new(),
            closed: Signal::new(),
            text_changed: Signal::new(),
            completion_requested: Signal::new(),
            definition_requested: Signal::new(),
            breakpoint_toggled: Signal::new(),
            run_requested: Signal::new(),
            choice_made: Signal::new(),
            editor_key: Signal::new(),
            context_command: Signal::new(),
            hover_requested: Signal::new(),
            generate_requested: Signal::new(),
            before_save: RefCell::new(None),
            extra_context: RefCell::new(None),
            choices_checked: Signal::new(),
            inline_requested: Signal::new(),
            ai: Cell::new(AiMenu::default()),
        });

        let w = Rc::downgrade(&me);
        me.tabs.current_changed().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.changed.emit(&());
                let ed = me.current_editor();
                me.cursor_moved.emit(&ed.as_ref().map(|e| e.cursor()));
                if let Some(e) = ed {
                    e.focus();
                }
            }
        });
        let w = Rc::downgrade(&me);
        me.tabs.close_requested().connect(move |i| {
            if let Some(me) = w.upgrade() {
                me.request_close(*i);
            }
        });
        me.add_welcome();
        me
    }

    fn add_welcome(self: &Rc<Self>) {
        let welcome = Welcome::new();
        let w = Rc::downgrade(self);
        welcome.command.connect(move |c| {
            if let Some(me) = w.upgrade() {
                me.welcome_command.emit(c);
            }
        });
        let i = self.tabs.count();
        self.tabs.insert_tab(
            i,
            &welcome.root,
            TabItem { title: "Bienvenue".into(), icon: Some(StandardIcon::Info), closable: true, ..Default::default() },
        );
        self.docs.borrow_mut().push(Doc { page: Page::Welcome(welcome), path: None, modified: false });
    }

    /// Affiche (ou crée) la page d'accueil.
    pub fn show_welcome(self: &Rc<Self>) {
        let i = self.docs.borrow().iter().position(|d| matches!(d.page, Page::Welcome(_)));
        match i {
            Some(i) => self.tabs.set_current_index(i),
            None => {
                self.add_welcome();
                self.tabs.set_current_index(self.tabs.count() - 1);
            }
        }
    }

    /// Dossier ouvert et dossiers récents (page d'accueil, fil d'Ariane).
    pub fn set_root(&self, root: &Path, recent: &[PathBuf]) {
        *self.root.borrow_mut() = root.to_path_buf();
        for d in self.docs.borrow().iter() {
            if let Page::Welcome(w) = &d.page {
                w.set_recent(recent);
            }
        }
    }

    /// Fil d'Ariane d'un document : dossiers depuis la racine, puis le
    /// fichier avec son icône.
    fn fill_crumbs(&self, crumbs: &HBoxLayout, path: &Path) {
        crumbs.clear();
        let root = self.root.borrow().clone();
        let rel = path.strip_prefix(&root).unwrap_or(path);
        let mut parts: Vec<String> = rel.parent().into_iter().flat_map(|p| p.iter()).map(|c| c.to_string_lossy().into_owned()).collect();
        if let Some(name) = root.file_name() {
            if path.starts_with(&root) {
                parts.insert(0, name.to_string_lossy().into_owned());
            }
        }
        for part in parts {
            let l = Label::styled(&part, TextStyle::Caption);
            l.set_tone(Tone::Dim);
            crumbs.add_widget(&l);
            let sep = Icon::sized(StandardIcon::ChevronRight, 10);
            crumbs.add_widget(&sep);
        }
        crumbs.add_widget(&Icon::sized(file_icon(path), 14));
        crumbs.add_widget(&Label::styled(&display_name(path), TextStyle::Caption));
        crumbs.add_stretch();
    }

    /// Ouvre `path` dans un onglet, ou active l'onglet qui l'affiche déjà.
    pub fn open(self: &Rc<Self>, path: &Path) {
        if let Some(i) = self.docs.borrow().iter().position(|d| d.path.as_deref() == Some(path)) {
            self.tabs.set_current_index(i);
            return;
        }
        let text = match workspace::read_text(path) {
            Ok(t) => t,
            Err(e) => {
                self.message.emit(&format!("Impossible d'ouvrir {} : {e}", display_name(path)));
                return;
            }
        };
        let editor = CodeEditor::new(&text);
        editor.set_run_marker(run_marker_for(path));
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.run_requested.connect(move |line| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if let Some(p) = me.path_of_editor(&e) {
                me.run_requested.emit(&(p, *line));
            }
        });
        let w = Rc::downgrade(self);
        let p = path.to_path_buf();
        editor.edited.connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.on_edited(&p);
                me.text_changed.emit(&p);
            }
        });
        let w = Rc::downgrade(self);
        let p = path.to_path_buf();
        editor.completion_requested.connect(move |c| {
            if let Some(me) = w.upgrade() {
                me.completion_requested.emit(&(p.clone(), *c));
            }
        });
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.definition_requested.connect(move |pos| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if let Some(p) = me.path_of_editor(&e) {
                me.definition_requested.emit(&(p, *pos));
            }
        });
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.breakpoint_toggled.connect(move |line| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if let Some(p) = me.path_of_editor(&e) {
                me.breakpoint_toggled.emit(&(p, *line));
            }
        });
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.choice_made.connect(move |i| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if let Some(p) = me.path_of_editor(&e) {
                me.choice_made.emit(&(p, *i));
            }
        });
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.choices_checked.connect(move |v| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if let Some(p) = me.path_of_editor(&e) {
                me.choices_checked.emit(&(p, v.clone()));
            }
        });
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.hover_requested.connect(move |pos| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if let Some(p) = me.path_of_editor(&e) {
                me.hover_requested.emit(&(p, *pos));
            }
        });
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.generate_requested.connect(move |_| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if let Some(p) = me.path_of_editor(&e) {
                me.generate_requested.emit(&p);
            }
        });
        editor.set_inline_enabled(self.ai.get().inline);
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.inline_requested.connect(move |_| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if let Some(p) = me.path_of_editor(&e) {
                me.inline_requested.emit(&p);
            }
        });
        let w = Rc::downgrade(self);
        editor.unhandled_key.connect(move |k| {
            if let Some(me) = w.upgrade() {
                me.editor_key.emit(k);
            }
        });
        let w = Rc::downgrade(self);
        let ew = Rc::downgrade(&editor);
        editor.cursor_moved.connect(move |c| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if me.current_editor().is_some_and(|cur| Rc::ptr_eq(&cur, &e)) {
                me.cursor_moved.emit(&Some(*c));
            }
        });

        // Menu contextuel de l'éditeur : commandes d'édition natives.
        let ew = Rc::downgrade(&editor);
        let w = Rc::downgrade(self);
        let menu_path = path.to_path_buf();
        editor.canvas.context_menu_requested().connect(move |&(x, y)| {
            let (Some(e), Some(me)) = (ew.upgrade(), w.upgrade()) else { return };
            e.place_cursor_for_menu(x, y);
            let command = |id: &str, title: &str| {
                let a = Action::new(&format!("ed.{id}"), title);
                let w = Rc::downgrade(&me);
                let id = id.to_string();
                a.triggered().connect(move |_| {
                    if let Some(me) = w.upgrade() {
                        me.context_command.emit(&id);
                    }
                });
                a
            };
            let item = |id: &str, title: &str, c: EditCommand| {
                let a = Action::new(id, title);
                let ew = Rc::downgrade(&e);
                a.triggered().connect(move |_| {
                    if let Some(e) = ew.upgrade() {
                        e.run_edit_command(c);
                    }
                });
                a
            };
            let mut menu = Menu::new("");
            if me.ai.get().menu {
                // Assistant d'IA : sur la sélection, sinon la fonction au curseur.
                let what = if e.selected_text().is_empty() { "la fonction" } else { "la sélection" };
                // Entrées à plat (les sous-menus des menus contextuels ne sont
                // pas rendus pareil sur toutes les plateformes).
                menu = menu
                    .action(&command("ai.document_function", "IA : commenter la fonction"))
                    .action(&command("ai.document_file", "IA : commenter tout le fichier"))
                    .action(&command("ai.explain", &format!("IA : expliquer {what}")))
                    .action(&command("ai.discuss", &format!("IA : discuter de {what}…")))
                    .action(&command("ai.discuss_file", "IA : discuter du fichier…"))
                    .separator();
            }
            let extra = me.extra_context.borrow().clone();
            if let Some(extra) = extra {
                let items = extra(&menu_path);
                for (cmd, title) in &items {
                    menu = menu.action(&command(&format!("mod:{cmd}"), title));
                }
                if !items.is_empty() {
                    menu = menu.separator();
                }
            }
            let menu = menu
                .action(&command("nav.definition", "Aller à la définition"))
                .action(&command("nav.references", "Rechercher toutes les références"))
                .action(&command("nav.rename", "Renommer le symbole"))
                .action(&command("nav.quick_fix", "Actions rapides et correctifs"))
                .separator()
                .action(&item("ed.undo", "Annuler", EditCommand::Undo))
                .action(&item("ed.redo", "Rétablir", EditCommand::Redo))
                .separator()
                .action(&item("ed.cut", "Couper", EditCommand::Cut))
                .action(&item("ed.copy", "Copier", EditCommand::Copy))
                .action(&item("ed.paste", "Coller", EditCommand::Paste))
                .separator()
                .action(&item("ed.select_all", "Tout sélectionner", EditCommand::SelectAll));
            e.canvas.popup_menu(&menu, x, y);
        });

        let item = TabItem {
            title: display_name(path),
            tooltip: Some(path.display().to_string()),
            icon: Some(file_icon(path)),
            closable: true,
            modified: false,
        };
        let root = VBoxLayout::with_spacing(0);
        let crumbs = HBoxLayout::with_spacing(6);
        crumbs.set_contents_margins(14, 5, 14, 5);
        self.fill_crumbs(&crumbs, path);
        root.add_widget(&crumbs);
        root.add_widget(&editor.canvas);
        root.set_hexpand(true);
        root.set_vexpand(true);
        let page = EditorPage { root, crumbs };
        // Ouvert à droite de l'onglet courant, comme les éditeurs de l'OS.
        let at = self.tabs.current_index().map(|i| i + 1).unwrap_or(self.tabs.count());
        self.tabs.insert_tab(at, &page.root, item);
        self.docs.borrow_mut().insert(at, Doc { page: Page::Editor(editor.clone(), page), path: Some(path.to_path_buf()), modified: false });
        self.tabs.set_current_index(at);
        editor.focus();
        self.changed.emit(&());
        self.opened.emit(&path.to_path_buf());
    }

    /// Chemin actuel du document d'un éditeur (il a pu être renommé).
    pub fn path_of_editor(&self, e: &Rc<CodeEditor>) -> Option<PathBuf> {
        self.docs.borrow().iter().find_map(|d| match (&d.page, &d.path) {
            (Page::Editor(x, _), Some(p)) if Rc::ptr_eq(x, e) => Some(p.clone()),
            _ => None,
        })
    }

    /// Onglet déjà ouvert pour `path` : le montre.
    pub fn show_if_open(&self, path: &Path) -> bool {
        match self.index_of(path) {
            Some(i) => {
                self.tabs.set_current_index(i);
                true
            }
            None => false,
        }
    }

    /// Ferme l'éditeur de texte de `path` s'il n'est pas modifié (le fichier
    /// va s'ouvrir dans un éditeur spécialisé) ; true s'il a été fermé.
    pub fn close_text_if_unmodified(&self, path: &Path) -> bool {
        let i = self.docs.borrow().iter().position(|d| !d.modified && matches!(d.page, Page::Editor(..)) && d.path.as_deref() == Some(path));
        match i {
            Some(i) => {
                self.force_close(i);
                true
            }
            None => false,
        }
    }

    /// Ouvre un document dans une vue personnalisée (diagramme…).
    pub fn open_custom(self: &Rc<Self>, path: &Path, doc: Rc<dyn CustomDoc>, icon: StandardIcon) {
        if let Some(i) = self.index_of(path) {
            self.tabs.set_current_index(i);
            return;
        }
        let item = TabItem {
            title: display_name(path),
            tooltip: Some(path.display().to_string()),
            icon: Some(icon),
            closable: true,
            modified: false,
        };
        let at = self.tabs.current_index().map(|i| i + 1).unwrap_or(self.tabs.count());
        self.tabs.insert_tab(at, doc.widget(), item);
        self.docs.borrow_mut().insert(at, Doc { page: Page::Custom(doc), path: Some(path.to_path_buf()), modified: false });
        self.tabs.set_current_index(at);
        self.changed.emit(&());
    }

    /// Une vue personnalisée signale un changement de son état « modifié ».
    pub fn custom_changed(&self, path: &Path) {
        self.on_edited(path);
    }

    /// Éditeur qui affiche `path`.
    /// Modèle d'IA prêt (ou plus) : met à jour tous les éditeurs.
    pub fn set_ai(&self, ai: AiMenu) {
        if self.ai.replace(ai) == ai {
            return;
        }
        for (_, e) in self.open_documents() {
            e.set_inline_enabled(ai.inline);
        }
    }

    pub fn editor_for(&self, path: &Path) -> Option<Rc<CodeEditor>> {
        self.docs.borrow().iter().find_map(|d| match (&d.page, &d.path) {
            (Page::Editor(e, _), Some(p)) if p == path => Some(e.clone()),
            _ => None,
        })
    }

    /// Documents ouverts.
    pub fn open_documents(&self) -> Vec<(PathBuf, Rc<CodeEditor>)> {
        self.docs
            .borrow()
            .iter()
            .filter_map(|d| match (&d.page, &d.path) {
                (Page::Editor(e, _), Some(p)) => Some((p.clone(), e.clone())),
                _ => None,
            })
            .collect()
    }

    /// Chemin du document courant.
    pub fn current_path(&self) -> Option<PathBuf> {
        let i = self.tabs.current_index()?;
        self.docs.borrow().get(i)?.path.clone()
    }

    /// Éditeur du document courant.
    pub fn current_editor(&self) -> Option<Rc<CodeEditor>> {
        let i = self.tabs.current_index()?;
        match &self.docs.borrow().get(i)?.page {
            Page::Editor(e, _) => Some(e.clone()),
            Page::Welcome(_) | Page::Custom(_) => None,
        }
    }

    fn on_edited(&self, path: &Path) {
        let (i, modified) = {
            let mut docs = self.docs.borrow_mut();
            let Some(i) = docs.iter().position(|d| d.path.as_deref() == Some(path)) else { return };
            let d = &mut docs[i];
            let m = match &d.page {
                Page::Editor(e, _) => e.modified(),
                Page::Custom(c) => c.is_modified(),
                Page::Welcome(_) => false,
            };
            if m == d.modified {
                return;
            }
            d.modified = m;
            (i, m)
        };
        self.tabs.set_tab_modified(i, modified);
    }

    pub fn save_current(&self) {
        if let Some(i) = self.tabs.current_index() {
            self.save_requested(i);
        }
    }

    /// Enregistrement demandé : passe d'abord par `before_save`.
    fn save_requested(&self, i: usize) -> bool {
        let path = {
            let docs = self.docs.borrow();
            match docs.get(i) {
                Some(Doc { page: Page::Editor(..), path: Some(p), .. }) => Some(p.clone()),
                _ => None,
            }
        };
        let hook = self.before_save.borrow().clone();
        if let (Some(path), Some(hook)) = (path, hook) {
            if hook(&path) {
                return true;
            }
        }
        self.save(i)
    }

    /// Enregistre tout de suite le document `path` s'il est encore ouvert.
    pub fn save_path_now(&self, path: &Path) -> bool {
        match self.index_of(path) {
            Some(i) => self.save(i),
            None => false,
        }
    }

    pub fn save_all(&self) {
        let n = self.docs.borrow().len();
        let mut saved = 0;
        for i in 0..n {
            if self.docs.borrow()[i].modified && self.save_requested(i) {
                saved += 1;
            }
        }
        self.message.emit(&format!("{saved} fichier(s) enregistré(s)"));
    }

    fn save(&self, i: usize) -> bool {
        let custom = {
            let docs = self.docs.borrow();
            match docs.get(i) {
                Some(Doc { page: Page::Custom(c), path: Some(p), .. }) => Some((c.clone(), p.clone())),
                _ => None,
            }
        };
        if let Some((c, path)) = custom {
            return match c.save(&path) {
                Ok(()) => {
                    if let Some(d) = self.docs.borrow_mut().get_mut(i) {
                        d.modified = false;
                    }
                    self.tabs.set_tab_modified(i, false);
                    self.message.emit(&format!("{} enregistré", display_name(&path)));
                    self.saved.emit(&path);
                    true
                }
                Err(e) => {
                    self.message.emit(&format!("Échec de l'enregistrement de {} : {e}", display_name(&path)));
                    false
                }
            };
        }
        let (path, text, editor) = {
            let docs = self.docs.borrow();
            let Some(d) = docs.get(i) else { return false };
            let (Some(path), Page::Editor(e, _)) = (&d.path, &d.page) else { return false };
            (path.clone(), e.contents(), e.clone())
        };
        match workspace::write_text(&path, &text) {
            Ok(()) => {
                editor.mark_saved();
                if let Some(d) = self.docs.borrow_mut().get_mut(i) {
                    d.modified = false;
                }
                self.tabs.set_tab_modified(i, false);
                self.message.emit(&format!("{} enregistré", display_name(&path)));
                self.saved.emit(&path);
                true
            }
            Err(e) => {
                self.message.emit(&format!("Échec de l'enregistrement de {} : {e}", display_name(&path)));
                false
            }
        }
    }

    pub fn close_current(self: &Rc<Self>) {
        if let Some(i) = self.tabs.current_index() {
            self.request_close(i);
        }
    }

    /// Fermeture d'un onglet : un document modifié demande d'abord s'il
    /// faut l'enregistrer (dialogue natif).
    fn request_close(self: &Rc<Self>, i: usize) {
        let (modified, path) = {
            let docs = self.docs.borrow();
            let Some(d) = docs.get(i) else { return };
            (d.modified, d.path.clone())
        };
        let Some(path) = path.filter(|_| modified) else {
            self.force_close(i);
            return;
        };
        let w = Rc::downgrade(self);
        system::show_dialog(None, save_dialog(&format!("Enregistrer les modifications de « {} » ?", display_name(&path))), move |r| {
            let Some(me) = w.upgrade() else { return };
            // L'onglet a pu bouger pendant que le dialogue était ouvert.
            let Some(i) = me.index_of(&path) else { return };
            match r.button {
                Some(0) => {
                    if me.save(i) {
                        me.force_close(i);
                    }
                }
                Some(1) => me.force_close(i),
                _ => {}
            }
        });
    }

    fn index_of(&self, path: &Path) -> Option<usize> {
        self.docs.borrow().iter().position(|d| d.path.as_deref() == Some(path))
    }

    /// Ferme l'onglet `i` sans rien demander.
    fn force_close(&self, i: usize) {
        if i >= self.docs.borrow().len() {
            return;
        }
        let doc = self.docs.borrow_mut().remove(i);
        self.tabs.remove_tab(i);
        doc_widget(&doc).delete_later();
        self.changed.emit(&());
        if let Some(p) = &doc.path {
            self.closed.emit(p);
        }
    }

    /// Documents modifiés non enregistrés.
    pub fn unsaved(&self) -> Vec<PathBuf> {
        self.docs.borrow().iter().filter(|d| d.modified).filter_map(|d| d.path.clone()).collect()
    }

    /// Avant de quitter ou de changer de dossier : propose d'enregistrer les
    /// documents modifiés. `done(true)` si l'on peut continuer.
    pub fn confirm_discard_all(self: &Rc<Self>, done: impl FnOnce(bool) + 'static) {
        let unsaved = self.unsaved();
        if unsaved.is_empty() {
            done(true);
            return;
        }
        let title = match unsaved.as_slice() {
            [one] => format!("Enregistrer les modifications de « {} » ?", display_name(one)),
            many => format!("Enregistrer les modifications de {} fichiers ?", many.len()),
        };
        let mut d = save_dialog(&title);
        if unsaved.len() > 1 {
            d.buttons[0].label = "Tout enregistrer".into();
            d.message = format!(
                "{}\n\n{}",
                unsaved.iter().map(|p| display_name(p)).collect::<Vec<_>>().join(", "),
                d.message
            );
        }
        let w = Rc::downgrade(self);
        system::show_dialog(None, d, move |r| {
            let Some(me) = w.upgrade() else { return };
            match r.button {
                Some(0) => {
                    me.save_all();
                    done(me.unsaved().is_empty());
                }
                Some(1) => done(true),
                _ => done(false),
            }
        });
    }

    /// Suit le renommage (ou le déplacement) d'un fichier ou d'un dossier :
    /// les onglets concernés changent de chemin, de titre et de fil d'Ariane.
    pub fn path_renamed(&self, from: &Path, to: &Path) {
        let mut moved = Vec::new();
        {
            let mut docs = self.docs.borrow_mut();
            for (i, d) in docs.iter_mut().enumerate() {
                let Some(old) = d.path.clone() else { continue };
                let Ok(rest) = old.strip_prefix(from) else { continue };
                let new = if rest.as_os_str().is_empty() { to.to_path_buf() } else { to.join(rest) };
                d.path = Some(new.clone());
                moved.push((i, old, new));
            }
        }
        for (i, old, new) in moved {
            self.tabs.update_tab(i, |t| {
                t.title = display_name(&new);
                t.tooltip = Some(new.display().to_string());
                t.icon = Some(file_icon(&new));
            });
            if let Some(Page::Editor(e, page)) = self.docs.borrow().get(i).map(|d| &d.page) {
                self.fill_crumbs(&page.crumbs, &new);
                // Les serveurs de langage voient la fermeture de l'ancien
                // document et l'ouverture du nouveau (langage éventuellement changé).
                self.closed.emit(&old);
                let _ = e;
            }
            self.opened.emit(&new);
        }
        self.changed.emit(&());
    }

    /// Fichier ou dossier supprimé : ferme ses onglets non modifiés ; un
    /// document modifié reste ouvert (on peut encore l'enregistrer).
    pub fn path_deleted(&self, path: &Path) {
        loop {
            let i = self.docs.borrow().iter().position(|d| !d.modified && d.path.as_deref().is_some_and(|p| p.starts_with(path)));
            match i {
                Some(i) => self.force_close(i),
                None => break,
            }
        }
    }

    /// Langage, fin de ligne et taille du document courant.
    pub fn current_info(&self) -> Option<DocInfo> {
        let i = self.tabs.current_index()?;
        let docs = self.docs.borrow();
        let d = docs.get(i)?;
        let (Some(path), Page::Editor(e, _)) = (&d.path, &d.page) else { return None };
        let line_ending = match e.line_ending() {
            LineEnding::Lf => "LF",
            LineEnding::CrLf => "CRLF",
        };
        Some(DocInfo { language: workspace::language(path), line_ending, lines: e.line_count() })
    }
}

fn doc_widget(d: &Doc) -> &dyn Widget {
    match &d.page {
        Page::Welcome(w) => &w.root,
        Page::Editor(_, p) => &p.root,
        Page::Custom(c) => c.widget(),
    }
}

/// « Enregistrer les modifications ? » : Enregistrer, Ne pas enregistrer,
/// Annuler (rangés par chaque OS selon sa convention).
fn save_dialog(title: &str) -> Dialog {
    Dialog {
        kind: DialogKind::Warning,
        title: title.into(),
        message: "Vos modifications seront perdues si vous ne les enregistrez pas.".into(),
        buttons: vec![
            DialogButton { label: "Enregistrer".into(), role: ButtonRole::Default },
            DialogButton { label: "Ne pas enregistrer".into(), role: ButtonRole::Destructive },
            DialogButton { label: system::cancel_label().into(), role: ButtonRole::Cancel },
        ],
        input: None,
    }
}

fn display_name(p: &Path) -> String {
    p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| p.display().to_string())
}

/// « Ctrl » devient « ⌘ » sous macOS.
pub(super) fn keys_for_os(keys: &str) -> String {
    if cfg!(target_os = "macos") {
        keys.replace("Ctrl+", "⌘").replace("Maj+", "⇧")
    } else {
        keys.to_string()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::{headless_app, TempDir};
    use nativeui_platform::UiEvent;

    fn editor_id(e: &Editors, i: usize) -> nativeui_platform::WidgetId {
        match &e.docs.borrow()[i].page {
            Page::Editor(t, _) => t.canvas.widget_id(),
            _ => panic!("pas un éditeur"),
        }
    }

    fn key(id: nativeui_platform::WidgetId, k: Key, primary: bool) -> UiEvent {
        UiEvent::KeyPressed(id, KeyEvent { key: k, modifiers: Modifiers { primary, ..Default::default() } })
    }

    #[test]
    fn edit_save_and_close() {
        let (_app, b) = headless_app();
        let d = TempDir::new();
        let file = d.0.join("main.cpp");
        std::fs::write(&file, "int main() {}\n").unwrap();

        let ed = Editors::new();
        assert_eq!(ed.tabs.count(), 1, "page d'accueil");
        ed.open(&file);
        ed.open(&file);
        assert_eq!(ed.tabs.count(), 2, "un seul onglet par fichier");
        assert_eq!(ed.tabs.current_index(), Some(1));
        assert_eq!(ed.current_info().unwrap().language, "C++");

        let id = editor_id(&ed, 1);
        b.fire(key(id, Key::Right, true)); // après « int »
        b.fire(key(id, Key::Right, true)); // après « main »
        b.fire(key(id, Key::Right, false));
        b.fire(key(id, Key::Right, false));
        b.fire(key(id, Key::Right, false));
        b.fire(key(id, Key::Right, false)); // après « { »
        b.fire(UiEvent::TextInput(id, " return 0; ".into()));
        assert!(ed.tabs.tab(1).unwrap().modified);

        // Fermer un document modifié demande confirmation.
        ed.close_current();
        assert_eq!(ed.tabs.count(), 2);

        ed.save_current();
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "int main() { return 0; }\n");
        assert!(!ed.tabs.tab(1).unwrap().modified);

        // Revenir au texte enregistré (annuler) efface l'indicateur.
        b.fire(UiEvent::TextInput(id, "x".into()));
        assert!(ed.tabs.tab(1).unwrap().modified);
        b.fire(key(id, Key::Char('z'), true));
        assert!(!ed.tabs.tab(1).unwrap().modified);
        assert_eq!(ed.current_info().unwrap().lines, 2);

        b.fire(UiEvent::TabCloseRequested(ed.tabs.widget_id(), 1));
        assert_eq!(ed.tabs.count(), 1);
        assert_eq!(ed.tabs.current_index(), Some(0));
    }

    #[test]
    fn binary_file_is_not_opened() {
        let (_app, _b) = headless_app();
        let d = TempDir::new();
        let file = d.0.join("a.bin");
        std::fs::write(&file, [0u8, 159, 146]).unwrap();
        let ed = Editors::new();
        let got = std::rc::Rc::new(std::cell::RefCell::new(String::new()));
        let g = got.clone();
        ed.message.connect(move |m| *g.borrow_mut() = m.clone());
        ed.open(&file);
        assert_eq!(ed.tabs.count(), 1);
        assert!(got.borrow().contains("binaire"));
    }
}

/// Lignes qui déclarent un point d'entrée, selon le langage du fichier.
fn run_marker_for(path: &Path) -> Option<fn(&str) -> bool> {
    match path.extension().and_then(|e| e.to_str()) {
        Some("java") => Some(is_java_main),
        Some("kt") => Some(is_kotlin_main),
        _ => None,
    }
}

/// `public static void main(String[] args)` ou, depuis Java 21, `void main()`.
pub fn is_java_main(line: &str) -> bool {
    let t = line.trim_start();
    if t.starts_with("//") || t.starts_with('*') {
        return false;
    }
    let Some(i) = t.find("void main(").or_else(|| t.find("void main (")) else { return false };
    let before = &t[..i];
    before.split_whitespace().all(|w| matches!(w, "public" | "static" | "protected" | "final" | "synchronized" | "strictfp") || w.starts_with('@'))
}

/// `fun main(` au niveau du fichier ou dans un `companion object`.
pub fn is_kotlin_main(line: &str) -> bool {
    let t = line.trim_start();
    if t.starts_with("//") || t.starts_with('*') {
        return false;
    }
    let Some(i) = t.find("fun main(") else { return false };
    t[..i].split_whitespace().all(|w| matches!(w, "public" | "internal" | "suspend") || w.starts_with('@'))
}

#[cfg(test)]
mod run_marker_tests {
    use super::*;

    #[test]
    fn detects_entry_points() {
        assert!(is_java_main("    public static void main(String[] args) {"));
        assert!(is_java_main("void main() {"));
        assert!(!is_java_main("    // public static void main(String[] args)"));
        assert!(!is_java_main("    main(args);"));
        assert!(!is_java_main("    private void mainLoop() {"));
        assert!(is_kotlin_main("fun main() {"));
        assert!(is_kotlin_main("fun main(args: Array<String>) {"));
        assert!(is_kotlin_main("    @JvmStatic fun main(args: Array<String>) {"));
        assert!(!is_kotlin_main("    val x = fun main() {}") );
    }
}
