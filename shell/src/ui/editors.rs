//! Zone d'édition : un onglet par document, plus la page d'accueil.
//!
//! Chaque document est un [`CodeEditor`] : vue dessinée sur le `Canvas` de
//! NativeUI, texte dans le tampon du Core (`eu::text::TextBuffer`).

use std::cell::RefCell;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;

use super::code_editor::CodeEditor;
use super::DocInfo;
use crate::core_ffi::LineEnding;
use crate::workspace;

enum Page {
    Welcome(VBoxLayout),
    Editor(Rc<CodeEditor>),
}

struct Doc {
    page: Page,
    path: Option<PathBuf>,
    modified: bool,
    /// Une première demande de fermeture d'un document modifié l'arme ; la
    /// seconde ferme sans enregistrer (en attendant les boîtes de dialogue).
    close_armed: bool,
}

pub struct Editors {
    pub tabs: TabWidget,
    docs: RefCell<Vec<Doc>>,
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
}

impl Editors {
    pub fn new() -> Rc<Self> {
        let tabs = TabWidget::new();
        tabs.set_hexpand(true);
        tabs.set_vexpand(true);
        let me = Rc::new(Self {
            tabs,
            docs: RefCell::new(Vec::new()),
            changed: Signal::new(),
            message: Signal::new(),
            cursor_moved: Signal::new(),
            opened: Signal::new(),
            saved: Signal::new(),
            closed: Signal::new(),
            text_changed: Signal::new(),
            completion_requested: Signal::new(),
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

    fn add_welcome(&self) {
        let page = VBoxLayout::with_spacing(10);
        page.set_alignment(Align::Center, Align::Center);
        page.add_widget(&Icon::sized(StandardIcon::Code, 64));
        page.add_widget(&Label::styled("EuropaIDE", TextStyle::LargeTitle));
        let sub = Label::new("IDE natif, modulaire et open source");
        sub.set_tone(Tone::Dim);
        page.add_widget(&sub);
        page.add_spacing(12);
        for (keys, what) in [
            ("Ctrl+Maj+E", "Explorateur"),
            ("Ctrl+Maj+F", "Rechercher dans les fichiers"),
            ("Ctrl+S", "Enregistrer"),
            ("Ctrl+W", "Fermer l'éditeur"),
            ("Ctrl+B", "Barre latérale"),
            ("Ctrl+J", "Panneau du bas"),
        ] {
            let row = HBoxLayout::with_spacing(12);
            let k = Label::styled(&keys_for_os(keys), TextStyle::Monospace);
            k.set_fixed_width(120);
            row.add_widget(&k);
            row.add_widget(&Label::new(what));
            page.add_widget(&row);
        }
        let i = self.tabs.count();
        self.tabs.insert_tab(
            i,
            &page,
            TabItem { title: "Bienvenue".into(), icon: Some(StandardIcon::Info), closable: true, ..Default::default() },
        );
        self.docs.borrow_mut().push(Doc { page: Page::Welcome(page), path: None, modified: false, close_armed: false });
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
        editor.cursor_moved.connect(move |c| {
            let (Some(me), Some(e)) = (w.upgrade(), ew.upgrade()) else { return };
            if me.current_editor().is_some_and(|cur| Rc::ptr_eq(&cur, &e)) {
                me.cursor_moved.emit(&Some(*c));
            }
        });

        let item = TabItem {
            title: display_name(path),
            tooltip: Some(path.display().to_string()),
            icon: None,
            closable: true,
            modified: false,
        };
        // Ouvert à droite de l'onglet courant, comme les éditeurs de l'OS.
        let at = self.tabs.current_index().map(|i| i + 1).unwrap_or(self.tabs.count());
        self.docs.borrow_mut().insert(at, Doc { page: Page::Editor(editor.clone()), path: Some(path.to_path_buf()), modified: false, close_armed: false });
        self.tabs.insert_tab(at, &editor.canvas, item);
        self.tabs.set_current_index(at);
        editor.focus();
        self.changed.emit(&());
        self.opened.emit(&path.to_path_buf());
    }

    /// Éditeur qui affiche `path`.
    pub fn editor_for(&self, path: &Path) -> Option<Rc<CodeEditor>> {
        self.docs.borrow().iter().find_map(|d| match (&d.page, &d.path) {
            (Page::Editor(e), Some(p)) if p == path => Some(e.clone()),
            _ => None,
        })
    }

    /// Documents ouverts.
    pub fn open_documents(&self) -> Vec<(PathBuf, Rc<CodeEditor>)> {
        self.docs
            .borrow()
            .iter()
            .filter_map(|d| match (&d.page, &d.path) {
                (Page::Editor(e), Some(p)) => Some((p.clone(), e.clone())),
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
            Page::Editor(e) => Some(e.clone()),
            Page::Welcome(_) => None,
        }
    }

    fn on_edited(&self, path: &Path) {
        let (i, modified) = {
            let mut docs = self.docs.borrow_mut();
            let Some(i) = docs.iter().position(|d| d.path.as_deref() == Some(path)) else { return };
            let d = &mut docs[i];
            let m = match &d.page {
                Page::Editor(e) => e.modified(),
                Page::Welcome(_) => false,
            };
            if m == d.modified {
                return;
            }
            d.modified = m;
            d.close_armed = false;
            (i, m)
        };
        self.tabs.set_tab_modified(i, modified);
    }

    pub fn save_current(&self) {
        if let Some(i) = self.tabs.current_index() {
            self.save(i);
        }
    }

    pub fn save_all(&self) {
        let n = self.docs.borrow().len();
        let mut saved = 0;
        for i in 0..n {
            if self.docs.borrow()[i].modified && self.save(i) {
                saved += 1;
            }
        }
        self.message.emit(&format!("{saved} fichier(s) enregistré(s)"));
    }

    fn save(&self, i: usize) -> bool {
        let (path, text, editor) = {
            let docs = self.docs.borrow();
            let Some(d) = docs.get(i) else { return false };
            let (Some(path), Page::Editor(e)) = (&d.path, &d.page) else { return false };
            (path.clone(), e.contents(), e.clone())
        };
        match workspace::write_text(&path, &text) {
            Ok(()) => {
                editor.mark_saved();
                if let Some(d) = self.docs.borrow_mut().get_mut(i) {
                    d.modified = false;
                    d.close_armed = false;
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

    pub fn close_current(&self) {
        if let Some(i) = self.tabs.current_index() {
            self.request_close(i);
        }
    }

    fn request_close(&self, i: usize) {
        let name = {
            let mut docs = self.docs.borrow_mut();
            let Some(d) = docs.get_mut(i) else { return };
            if d.modified && !d.close_armed {
                d.close_armed = true;
                Some(d.path.as_deref().map(display_name).unwrap_or_default())
            } else {
                None
            }
        };
        if let Some(name) = name {
            self.message.emit(&format!("{name} a des modifications non enregistrées : Ctrl+S pour enregistrer, fermez de nouveau pour les abandonner"));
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

    /// Langage, fin de ligne et taille du document courant.
    pub fn current_info(&self) -> Option<DocInfo> {
        let i = self.tabs.current_index()?;
        let docs = self.docs.borrow();
        let d = docs.get(i)?;
        let (Some(path), Page::Editor(e)) = (&d.path, &d.page) else { return None };
        let line_ending = match e.line_ending() {
            LineEnding::Lf => "LF",
            LineEnding::CrLf => "CRLF",
        };
        Some(DocInfo { language: workspace::language(path), line_ending, lines: e.line_count() })
    }
}

fn doc_widget(d: &Doc) -> &dyn Widget {
    match &d.page {
        Page::Welcome(w) => w,
        Page::Editor(e) => &e.canvas,
    }
}

fn display_name(p: &Path) -> String {
    p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| p.display().to_string())
}

/// « Ctrl » devient « ⌘ » sous macOS.
fn keys_for_os(keys: &str) -> String {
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
            Page::Editor(t) => t.canvas.widget_id(),
            Page::Welcome(_) => panic!("page d'accueil"),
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
