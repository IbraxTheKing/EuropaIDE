//! Volet de droite : vues des Mods déclarées `location: "aside"` (assistant
//! IA…), à côté des éditeurs, comme les fenêtres d'outils de droite des IDE.
//!
//! ```text
//! ┌ éditeurs ───────────────────────┬ ✦ Assistant        [+] [×] ┐
//! │                                 │ conversation               │
//! │                                 │ …                          │
//! │                                 │ [ question…        ] [➤]   │
//! └─────────────────────────────────┴────────────────────────────┘
//! ```
//!
//! Chaque vue a un bouton dans la barre d'outils (à droite) qui montre ou
//! masque le volet ; Ctrl+Alt+B fait de même pour la dernière vue montrée.

use std::cell::{Cell, RefCell};
use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::Value;

use super::mod_views::{self, ModView, ViewAction};

struct AsideView {
    id: String,
    title: String,
    view: Rc<ModView>,
    button: PushButton,
}

pub struct Aside {
    pub root: VBoxLayout,
    title: Label,
    title_actions: HBoxLayout,
    pages: StackedWidget,
    views: RefCell<Vec<AsideView>>,
    current: Cell<Option<usize>>,
    visible: Cell<bool>,
    /// Boutons des vues, posés dans la barre d'outils.
    pub buttons: HBoxLayout,
    pub view_action: Signal<ViewAction>,
    /// (vue, commande) d'un bouton du titre.
    pub view_command: Signal<(String, String)>,
    /// Vue montrée pour la première fois (activation `onView:` de son Mod).
    pub view_opened: Signal<String>,
    pub insert_code: Signal<String>,
    /// Bouton d'une vue cliqué : le volet est montré ou masqué.
    pub toggle_requested: Signal<String>,
    opened: RefCell<Vec<String>>,
}

fn str_of(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

impl Aside {
    pub fn new() -> Rc<Self> {
        let root = VBoxLayout::with_spacing(0);
        root.set_object_name("aside");
        root.add_class("tool-pane");
        let header = HBoxLayout::with_spacing(2);
        header.add_class("pane-header");
        let title = Label::new("");
        title.add_class("pane-title");
        title.set_hexpand(true);
        let title_actions = HBoxLayout::with_spacing(0);
        let close = PushButton::with_icon(StandardIcon::Close, "");
        close.set_style(ButtonStyle::Flat);
        close.set_compact(true);
        close.set_tool_tip("Masquer le volet (Ctrl+Alt+B)");
        header.add_widget(&title);
        header.add_widget(&title_actions);
        header.add_widget(&close);
        let pages = StackedWidget::new();
        pages.set_vexpand(true);
        pages.set_hexpand(true);
        root.add_widget(&header);
        root.add_widget(&Separator::new());
        root.add_widget(&pages);
        let buttons = HBoxLayout::with_spacing(2);
        buttons.set_visible(false);
        let a = Rc::new(Self {
            root,
            title,
            title_actions,
            pages,
            views: RefCell::new(Vec::new()),
            current: Cell::new(None),
            visible: Cell::new(false),
            buttons,
            view_action: Signal::new(),
            view_command: Signal::new(),
            view_opened: Signal::new(),
            insert_code: Signal::new(),
            toggle_requested: Signal::new(),
            opened: RefCell::new(Vec::new()),
        });
        let w = Rc::downgrade(&a);
        close.clicked().connect(move |_| {
            if let Some(a) = w.upgrade() {
                if let Some(id) = a.current_id() {
                    a.toggle_requested.emit(&id);
                }
            }
        });
        a
    }

    /// Vues `aside` des Mods (évènement `views`) ; renvoie les erreurs de
    /// balisage `.nuiv`.
    pub fn set_views(self: &Rc<Self>, views: &[Value]) -> Vec<String> {
        let mut errors = Vec::new();
        for v in views.iter().filter(|v| str_of(v, "location") == "aside") {
            let id = str_of(v, "id");
            if id.is_empty() || self.views.borrow().iter().any(|a| a.id == id) {
                continue;
            }
            let title = str_of(v, "title");
            let view = ModView::new(&id);
            let markup = str_of(v, "markupPath");
            if !markup.is_empty() {
                let style = str_of(v, "stylePath");
                let style = (!style.is_empty()).then(|| PathBuf::from(style));
                if let Err(e) = view.load_markup(Path::new(&markup), style.as_deref(), &str_of(v, "mod")) {
                    errors.push(format!("vue {id} : {e}"));
                }
            }
            let w = Rc::downgrade(self);
            view.action.connect(move |a| {
                if let Some(me) = w.upgrade() {
                    me.view_action.emit(a);
                }
            });
            let w = Rc::downgrade(self);
            let vid = id.clone();
            view.command.connect(move |cmd| {
                if let Some(me) = w.upgrade() {
                    me.view_command.emit(&(vid.clone(), cmd.clone()));
                }
            });
            let w = Rc::downgrade(self);
            view.insert_code.connect(move |code| {
                if let Some(me) = w.upgrade() {
                    me.insert_code.emit(code);
                }
            });
            // Une conversation défile elle-même.
            view.root.set_vexpand(true);
            self.pages.add_widget(&view.root);
            let icon = v.get("icon").and_then(Value::as_str).and_then(mod_views::icon).unwrap_or(StandardIcon::Page);
            let button = PushButton::with_icon(icon, "");
            button.set_tool_tip(&format!("{title} (Ctrl+Alt+B)"));
            button.set_style(ButtonStyle::Flat);
            button.set_compact(true);
            let w = Rc::downgrade(self);
            let vid = id.clone();
            button.clicked().connect(move |_| {
                if let Some(me) = w.upgrade() {
                    me.toggle_requested.emit(&vid);
                }
            });
            self.buttons.add_widget(&button);
            self.buttons.set_visible(true);
            self.views.borrow_mut().push(AsideView { id, title, view, button });
        }
        errors
    }

    fn index(&self, id: &str) -> Option<usize> {
        self.views.borrow().iter().position(|v| v.id == id)
    }

    pub fn has(&self, id: &str) -> bool {
        self.index(id).is_some()
    }

    pub fn current_id(&self) -> Option<String> {
        self.current.get().and_then(|i| self.views.borrow().get(i).map(|v| v.id.clone()))
    }

    /// Vue à montrer par défaut : la dernière montrée, sinon la première.
    pub fn default_id(&self) -> Option<String> {
        self.current_id().or_else(|| self.views.borrow().first().map(|v| v.id.clone()))
    }

    pub fn is_visible(&self) -> bool {
        self.visible.get()
    }

    /// Montre la vue `id` dans le volet (le volet lui-même est montré par
    /// l'atelier).
    pub fn show(&self, id: &str) {
        let Some(i) = self.index(id) else { return };
        self.current.set(Some(i));
        self.pages.set_current_index(i);
        let views = self.views.borrow();
        self.title.set_text(views[i].title.as_str());
        let view = views[i].view.clone();
        drop(views);
        self.refresh_buttons();
        view.focus_input();
        if !self.opened.borrow().iter().any(|o| o == id) {
            self.opened.borrow_mut().push(id.to_string());
            self.view_opened.emit(&id.to_string());
        }
    }

    pub fn set_visible(&self, v: bool) {
        self.visible.set(v);
        self.root.set_visible(v);
        self.refresh_buttons();
    }

    fn refresh_buttons(&self) {
        let cur = self.current.get();
        for (i, v) in self.views.borrow().iter().enumerate() {
            v.button.set_checked(self.visible.get() && cur == Some(i));
        }
    }

    /// Contenu d'une vue envoyé par son Mod ; false si la vue n'est pas ici.
    pub fn update_view(&self, id: &str, content: &Value) -> bool {
        let view = self.views.borrow().iter().find(|v| v.id == id).map(|v| v.view.clone());
        match view {
            Some(v) => {
                v.update(content);
                true
            }
            None => false,
        }
    }

    pub fn set_view_values(&self, id: &str, values: &Value) -> bool {
        let view = self.views.borrow().iter().find(|v| v.id == id).map(|v| v.view.clone());
        view.map(|v| v.set_values(values)).is_some()
    }

    /// Boutons du titre (menus « view/title ») de la vue montrée.
    pub fn set_view_title_actions(self: &Rc<Self>, id: &str, items: &[(String, String, Option<String>)]) {
        if self.current_id().as_deref() != Some(id) {
            return;
        }
        self.title_actions.clear();
        for (cmd, title, ic) in items {
            let b = match ic.as_deref().and_then(mod_views::icon) {
                Some(i) => PushButton::with_icon(i, ""),
                None => PushButton::new(title),
            };
            b.set_style(ButtonStyle::Flat);
            b.set_compact(true);
            b.set_tool_tip(title);
            let w = Rc::downgrade(self);
            let (cmd, vid) = (cmd.clone(), id.to_string());
            b.clicked().connect(move |_| {
                if let Some(me) = w.upgrade() {
                    me.view_command.emit(&(vid.clone(), cmd.clone()));
                }
            });
            self.title_actions.add_widget(&b);
        }
    }
}
