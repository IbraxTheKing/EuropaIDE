//! Vues fournies par les Mods (contrôle de code source, conteneurs…).
//!
//! Un Mod décrit le contenu de sa vue en JSON (`view/update`, voir
//! `docs/mods/protocole.md`) ; l'interface la dessine avec des widgets natifs :
//!
//! ```text
//! ┌──────────────────────────────────────────┐
//! │ message (branche, état…)                 │
//! │ [ champ de saisie          ] [Valider]   │
//! │ [⟳] [↓ Tirer] [↑ Pousser]   ← actions    │
//! │ MODIFICATIONS INDEXÉES (2)  ← section    │
//! │  ▢ main.rs        src · M   ← éléments   │
//! │ main.rs : [Retirer] [Ouvrir] ← actions   │
//! │           de l'élément sélectionné       │
//! └──────────────────────────────────────────┘
//! ```

use std::cell::RefCell;
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::Value;

/// Action de l'utilisateur dans une vue : élément (vide = la vue), action,
/// texte saisi.
#[derive(Clone, Debug, PartialEq)]
pub struct ViewAction {
    pub view: String,
    pub item: String,
    pub action: String,
    pub value: String,
}

/// Icône nommée dans le protocole → icône standard de l'OS.
pub fn icon(name: &str) -> Option<StandardIcon> {
    Some(match name {
        "document" | "file" => StandardIcon::Document,
        "folder" => StandardIcon::Folder,
        "branch" | "git" => StandardIcon::Branch,
        "refresh" => StandardIcon::Refresh,
        "add" => StandardIcon::Add,
        "remove" | "delete" => StandardIcon::Delete,
        "edit" => StandardIcon::Edit,
        "play" | "start" => StandardIcon::Play,
        "stop" => StandardIcon::Stop,
        "server" | "container" => StandardIcon::Server,
        "storage" | "image" | "volume" => StandardIcon::Storage,
        "network" => StandardIcon::Network,
        "settings" => StandardIcon::Settings,
        "search" => StandardIcon::Search,
        "terminal" | "logs" => StandardIcon::Terminal,
        "code" => StandardIcon::Code,
        "up" | "push" => StandardIcon::ArrowUp,
        "down" | "pull" => StandardIcon::ArrowDown,
        "warning" => StandardIcon::Warning,
        "error" => StandardIcon::Error,
        "info" => StandardIcon::Info,
        "success" | "check" => StandardIcon::Success,
        "save" => StandardIcon::Save,
        "build" => StandardIcon::Build,
        "bug" => StandardIcon::Bug,
        "extensions" | "mod" => StandardIcon::Extensions,
        "activity" => StandardIcon::Activity,
        "sparkle" | "ai" => StandardIcon::Performance,
        "close" => StandardIcon::Close,
        _ => return None,
    })
}

#[derive(Clone, Debug, Default)]
struct Action {
    id: String,
    title: String,
    icon: Option<String>,
    destructive: bool,
}

#[derive(Clone, Debug, Default)]
struct Item {
    id: String,
    label: String,
    description: String,
    icon: Option<String>,
    indent: u32,
    actions: Vec<Action>,
    /// Activer l'élément envoie l'action « open ».
    open: bool,
}

#[derive(Clone, Debug, Default)]
struct Section {
    title: String,
    items: Vec<Item>,
}

fn s(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

fn actions(v: &Value) -> Vec<Action> {
    v.get("actions")
        .and_then(Value::as_array)
        .map(|a| {
            a.iter()
                .map(|x| Action {
                    id: s(x, "id"),
                    title: s(x, "title"),
                    icon: x.get("icon").and_then(Value::as_str).map(String::from),
                    destructive: x.get("destructive").and_then(Value::as_bool).unwrap_or(false),
                })
                .filter(|a| !a.id.is_empty())
                .collect()
        })
        .unwrap_or_default()
}

fn item(v: &Value) -> Item {
    let mut description = s(v, "description");
    let decoration = s(v, "decoration");
    if !decoration.is_empty() {
        description = if description.is_empty() { decoration } else { format!("{description} · {decoration}") };
    }
    Item {
        id: s(v, "id"),
        label: s(v, "label"),
        description,
        icon: v.get("icon").and_then(Value::as_str).map(String::from),
        indent: v.get("indent").and_then(Value::as_u64).unwrap_or(0) as u32,
        actions: actions(v),
        open: v.get("open").and_then(Value::as_bool).unwrap_or(true),
    }
}

fn sections(v: &Value) -> Vec<Section> {
    let mut out: Vec<Section> = v
        .get("sections")
        .and_then(Value::as_array)
        .map(|a| {
            a.iter()
                .map(|sec| Section {
                    title: s(sec, "title"),
                    items: sec.get("items").and_then(Value::as_array).map(|i| i.iter().map(item).collect()).unwrap_or_default(),
                })
                .collect()
        })
        .unwrap_or_default();
    if let Some(items) = v.get("items").and_then(Value::as_array) {
        out.insert(0, Section { title: String::new(), items: items.iter().map(item).collect() });
    }
    out
}

pub struct ModView {
    pub root: VBoxLayout,
    id: String,
    message: Label,
    input_row: HBoxLayout,
    input: LineEdit,
    submit: PushButton,
    toolbar: HBoxLayout,
    body: VBoxLayout,
    selection: HBoxLayout,
    empty: Label,
    state: RefCell<State>,
    /// Action de l'utilisateur, à transmettre au Mod.
    pub action: Signal<ViewAction>,
}

#[derive(Default)]
struct State {
    input_action: String,
    sections: Vec<Section>,
    lists: Vec<ListWidget>,
    /// Élément sélectionné (section, index).
    selected: Option<(usize, usize)>,
    last: Value,
}

impl ModView {
    pub fn new(id: &str) -> Rc<Self> {
        let root = VBoxLayout::with_spacing(6);
        root.set_contents_margins(10, 4, 10, 8);
        let message = Label::new("");
        message.set_word_wrap(true);
        message.set_tone(Tone::Dim);
        message.set_visible(false);

        let input_row = HBoxLayout::with_spacing(6);
        let input = LineEdit::new();
        input.set_hexpand(true);
        let submit = PushButton::new("");
        submit.set_style(ButtonStyle::Accent);
        input_row.add_widget(&input);
        input_row.add_widget(&submit);
        input_row.set_visible(false);

        let toolbar = HBoxLayout::with_spacing(2);
        toolbar.set_visible(false);

        let body = VBoxLayout::with_spacing(4);
        let empty = Label::new("");
        empty.set_word_wrap(true);
        empty.set_tone(Tone::Dim);
        empty.set_visible(false);

        let selection = HBoxLayout::with_spacing(4);
        selection.set_visible(false);

        root.add_widget(&message);
        root.add_widget(&input_row);
        root.add_widget(&toolbar);
        root.add_widget(&empty);
        root.add_widget(&body);
        root.add_widget(&selection);

        let v = Rc::new(Self {
            root,
            id: id.to_string(),
            message,
            input_row,
            input,
            submit,
            toolbar,
            body,
            selection,
            empty,
            state: RefCell::new(State::default()),
            action: Signal::new(),
        });
        let w = Rc::downgrade(&v);
        v.submit.clicked().connect(move |_| {
            if let Some(v) = w.upgrade() {
                v.submit_input();
            }
        });
        let w = Rc::downgrade(&v);
        v.input.return_pressed().connect(move |_| {
            if let Some(v) = w.upgrade() {
                v.submit_input();
            }
        });
        v
    }

    fn emit(&self, item: &str, action: &str, value: &str) {
        self.action.emit(&ViewAction { view: self.id.clone(), item: item.into(), action: action.into(), value: value.into() });
    }

    fn submit_input(&self) {
        let action = self.state.borrow().input_action.clone();
        if action.is_empty() {
            return;
        }
        let text = self.input.text();
        self.emit("", &action, &text);
    }

    /// Remplace le contenu de la vue (paramètres de `view/update`).
    pub fn update(self: &Rc<Self>, content: &Value) {
        if self.state.borrow().last == *content {
            return;
        }
        self.state.borrow_mut().last = content.clone();

        let message = s(content, "message");
        self.message.set_text(message.as_str());
        self.message.set_visible(!message.is_empty());

        match content.get("input") {
            Some(input) if input.is_object() => {
                self.input.set_placeholder_text(&s(input, "placeholder"));
                if let Some(v) = input.get("value").and_then(Value::as_str) {
                    self.input.set_text(v);
                }
                let label = s(input, "submitLabel");
                self.submit.set_text(if label.is_empty() { "OK".to_string() } else { label });
                self.state.borrow_mut().input_action = s(input, "action");
                self.input_row.set_visible(true);
            }
            _ => {
                self.state.borrow_mut().input_action.clear();
                self.input_row.set_visible(false);
            }
        }

        self.toolbar.clear();
        let acts = actions(content);
        for a in &acts {
            let b = action_button(a, true);
            let w = Rc::downgrade(self);
            let id = a.id.clone();
            b.clicked().connect(move |_| {
                if let Some(v) = w.upgrade() {
                    // Le texte du champ accompagne aussi les actions de la vue.
                    let text = v.input.text();
                    v.emit("", &id, &text);
                }
            });
            self.toolbar.add_widget(&b);
        }
        self.toolbar.add_stretch();
        self.toolbar.set_visible(!acts.is_empty());

        let secs = sections(content);
        let empty = s(content, "empty");
        let nothing = secs.iter().all(|s| s.items.is_empty());
        self.empty.set_text(empty.as_str());
        self.empty.set_visible(nothing && !empty.is_empty());

        // Garde la sélection si l'élément existe encore.
        let previous = {
            let st = self.state.borrow();
            st.selected.and_then(|(si, ii)| st.sections.get(si).and_then(|s| s.items.get(ii)).map(|i| i.id.clone()))
        };
        self.body.clear();
        let mut lists = Vec::new();
        for (si, sec) in secs.iter().enumerate() {
            if sec.items.is_empty() && !sec.title.is_empty() {
                continue;
            }
            if !sec.title.is_empty() {
                let h = Label::styled(&format!("{} ({})", sec.title.to_uppercase(), sec.items.len()), TextStyle::Caption);
                h.set_tone(Tone::Dim);
                h.set_contents_margins(0, 6, 0, 0);
                self.body.add_widget(&h);
            }
            let list = ListWidget::new();
            list.set_items(
                sec.items
                    .iter()
                    .map(|i| ListItem {
                        title: i.label.clone(),
                        subtitle: (!i.description.is_empty()).then(|| i.description.clone()),
                        icon: i.icon.as_deref().and_then(icon),
                        indent: i.indent,
                        tint: None,
                    })
                    .collect(),
            );
            let w = Rc::downgrade(self);
            list.current_row_changed().connect(move |row| {
                if let (Some(v), Some(row)) = (w.upgrade(), *row) {
                    v.select(si, row, true);
                }
            });
            self.body.add_widget(&list);
            lists.push(list);
        }
        // Une liste par section non vide : index de liste ≠ index de section.
        let mut st = self.state.borrow_mut();
        st.sections = secs.into_iter().filter(|s| !(s.items.is_empty() && !s.title.is_empty())).collect();
        st.lists = lists;
        st.selected = None;
        let reselect = previous.and_then(|id| {
            st.sections.iter().enumerate().find_map(|(si, s)| s.items.iter().position(|i| i.id == id).map(|ii| (si, ii)))
        });
        drop(st);
        match reselect {
            Some((si, ii)) => self.select(si, ii, false),
            None => self.selection.set_visible(false),
        }
    }

    /// Sélectionne un élément : barre de ses actions, et « open » si demandé.
    fn select(self: &Rc<Self>, section: usize, index: usize, activate: bool) {
        let item = {
            let mut st = self.state.borrow_mut();
            // Une seule sélection pour toute la vue.
            for (li, l) in st.lists.iter().enumerate() {
                if li != section {
                    l.set_current_row(None);
                }
            }
            if !activate {
                if let Some(l) = st.lists.get(section) {
                    l.set_current_row(Some(index));
                }
            }
            st.selected = Some((section, index));
            st.sections.get(section).and_then(|s| s.items.get(index)).cloned()
        };
        let Some(item) = item else { return };
        self.selection.clear();
        let label = Label::styled(&item.label, TextStyle::Caption);
        label.set_tone(Tone::Dim);
        self.selection.add_widget(&label);
        self.selection.add_stretch();
        for a in &item.actions {
            let b = action_button(a, false);
            let w = Rc::downgrade(self);
            let (item_id, action_id) = (item.id.clone(), a.id.clone());
            b.clicked().connect(move |_| {
                if let Some(v) = w.upgrade() {
                    let text = v.input.text();
                    v.emit(&item_id, &action_id, &text);
                }
            });
            self.selection.add_widget(&b);
        }
        self.selection.set_visible(!item.actions.is_empty());
        if activate && item.open {
            self.emit(&item.id, "open", "");
        }
    }
}

fn action_button(a: &Action, compact: bool) -> PushButton {
    let b = match a.icon.as_deref().and_then(icon) {
        Some(i) if compact => {
            let b = PushButton::new("");
            b.set_icon(i);
            b
        }
        Some(i) => PushButton::with_icon(i, &a.title),
        None => PushButton::new(&a.title),
    };
    b.set_style(if a.destructive { ButtonStyle::Destructive } else { ButtonStyle::Flat });
    b.set_tool_tip(&a.title);
    b
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::headless_app;
    use serde_json::json;
    use std::cell::RefCell;

    #[test]
    fn parses_sections_items_and_decorations() {
        let v = json!({
            "items": [{"id": "x", "label": "X"}],
            "sections": [{"title": "Indexées", "items": [{"id": "a", "label": "a.rs", "description": "src", "decoration": "M",
                "actions": [{"id": "unstage", "title": "Retirer", "icon": "remove"}]}]}]
        });
        let secs = sections(&v);
        assert_eq!(secs.len(), 2);
        assert_eq!(secs[0].items[0].id, "x");
        assert_eq!(secs[1].items[0].description, "src · M");
        assert_eq!(secs[1].items[0].actions[0].id, "unstage");
        assert_eq!(icon("push"), Some(StandardIcon::ArrowUp));
        assert_eq!(icon("inconnue"), None);
    }

    #[test]
    fn input_submit_and_item_selection_emit_actions() {
        let (_app, _b) = headless_app();
        let v = ModView::new("git.changes");
        let got = Rc::new(RefCell::new(Vec::<ViewAction>::new()));
        let g = got.clone();
        v.action.connect(move |a| g.borrow_mut().push(a.clone()));
        v.update(&json!({
            "input": {"placeholder": "Message", "action": "commit", "submitLabel": "Valider"},
            "sections": [{"title": "Modifications", "items": [{"id": "M:a.rs", "label": "a.rs",
                "actions": [{"id": "stage", "title": "Indexer", "icon": "add"}]}]}]
        }));
        v.input.set_text("premier commit");
        v.submit_input();
        v.select(0, 0, true);
        let got = got.borrow();
        assert_eq!(got[0], ViewAction { view: "git.changes".into(), item: "".into(), action: "commit".into(), value: "premier commit".into() });
        assert_eq!(got[1].item, "M:a.rs");
        assert_eq!(got[1].action, "open");
    }
}
