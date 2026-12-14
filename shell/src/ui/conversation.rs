//! Vue « conversation » d'un Mod (assistant IA…) : messages en Markdown
//! rendu par des contrôles natifs, champ de saisie en bas.
//!
//! Contenu envoyé par le Mod dans `view/update` (voir
//! `docs/mods/protocole.md`) :
//!
//! ```json
//! {"conversation": {
//!    "messages": [{"role": "user", "title": "Vous", "markdown": "…"},
//!                 {"role": "assistant", "title": "Assistant", "markdown": "…", "pending": true}],
//!    "empty": "Posez une question…"},
//!  "message": "état", "input": {"placeholder": "…", "action": "ask"},
//!  "actions": [{"id": "new", "title": "Nouvelle conversation", "icon": "add"}]}
//! ```
//!
//! ```text
//! ┌─────────────────────────────────────┐
//! │ [+] [📎] [⚙]            état        │  actions de la vue
//! │ ┌─ Vous ──────────────────────────┐ │
//! │ │ Que fait changePassword ?        │ │  message de l'utilisateur
//! │ └──────────────────────────────────┘ │
//! │ ✦ Assistant                          │
//! │ Il **vérifie** l'ancien mot…        │  Markdown rendu
//! │ ┌ java ─────────────── [⧉] [↧] ┐    │  bloc de code : copier, insérer
//! │ └───────────────────────────────┘    │
//! │ [ Demander à l'assistant…  ] [➤]     │
//! └─────────────────────────────────────┘
//! ```

use std::cell::RefCell;
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::Value;

use super::mod_views::icon;

/// Message affiché : rôle et widgets.
struct Shown {
    role: String,
    root: VBoxLayout,
    title: Label,
    body: Markdown,
}

pub struct Conversation {
    pub root: VBoxLayout,
    toolbar: HBoxLayout,
    status: Label,
    list: VBoxLayout,
    empty: Label,
    input: LineEdit,
    send: PushButton,
    shown: RefCell<Vec<Shown>>,
    input_action: RefCell<String>,
    /// (action, valeur) à transmettre au Mod.
    pub action: Signal<(String, String)>,
    /// Code d'un bloc à insérer dans l'éditeur courant.
    pub insert_code: Signal<String>,
}

fn s(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

impl Conversation {
    pub fn new() -> Rc<Self> {
        let root = VBoxLayout::with_spacing(0);
        root.add_class("conversation");
        root.set_vexpand(true);
        root.set_hexpand(true);

        let toolbar = HBoxLayout::with_spacing(2);
        toolbar.add_class("conversation-toolbar");
        toolbar.set_contents_margins(8, 4, 8, 2);
        let status = Label::styled("", TextStyle::Caption);
        status.set_tone(Tone::Dim);
        status.set_word_wrap(true);
        status.add_class("conversation-status");

        let list = VBoxLayout::with_spacing(10);
        list.add_class("conversation-messages");
        list.set_contents_margins(12, 10, 12, 10);
        let empty = Label::new("");
        empty.set_word_wrap(true);
        empty.set_tone(Tone::Dim);
        list.add_widget(&empty);
        let scroll = ScrollArea::new();
        scroll.set_widget(&list);
        scroll.set_vexpand(true);
        scroll.set_follow_end(true);

        let input_row = HBoxLayout::with_spacing(4);
        input_row.add_class("conversation-input");
        input_row.set_contents_margins(8, 6, 8, 8);
        let input = LineEdit::new();
        input.set_hexpand(true);
        let send = PushButton::with_icon(StandardIcon::ArrowUp, "");
        send.set_style(ButtonStyle::Accent);
        send.set_tool_tip("Envoyer (Entrée)");
        input_row.add_widget(&input);
        input_row.add_widget(&send);

        root.add_widget(&toolbar);
        let status_row = HBoxLayout::with_spacing(0);
        status_row.set_contents_margins(12, 0, 12, 6);
        status.set_hexpand(true);
        status_row.add_widget(&status);
        root.add_widget(&status_row);
        root.add_widget(&Separator::new());
        root.add_widget(&scroll);
        root.add_widget(&Separator::new());
        root.add_widget(&input_row);

        let c = Rc::new(Self {
            root,
            toolbar,
            status,
            list,
            empty,
            input,
            send,
            shown: RefCell::new(Vec::new()),
            input_action: RefCell::new(String::new()),
            action: Signal::new(),
            insert_code: Signal::new(),
        });
        let w = Rc::downgrade(&c);
        c.send.clicked().connect(move |_| {
            if let Some(c) = w.upgrade() {
                c.submit();
            }
        });
        let w = Rc::downgrade(&c);
        c.input.return_pressed().connect(move |_| {
            if let Some(c) = w.upgrade() {
                c.submit();
            }
        });
        c
    }

    /// Donne le focus au champ de saisie.
    pub fn focus_input(&self) {
        self.input.grab_focus();
    }

    fn submit(&self) {
        let action = self.input_action.borrow().clone();
        let text = self.input.text();
        if action.is_empty() || text.trim().is_empty() {
            return;
        }
        self.action.emit(&(action, text));
    }

    /// Contenu de `view/update` (clés `conversation`, `message`, `input`,
    /// `actions`).
    pub fn update(self: &Rc<Self>, content: &Value) {
        let conv = content.get("conversation").cloned().unwrap_or(Value::Null);

        // Barre d'actions : boutons à icône, état à droite.
        self.toolbar.clear();
        for a in content.get("actions").and_then(Value::as_array).into_iter().flatten() {
            let (id, title) = (s(a, "id"), s(a, "title"));
            if id.is_empty() {
                continue;
            }
            let b = match a.get("icon").and_then(Value::as_str).and_then(icon) {
                Some(i) => PushButton::with_icon(i, ""),
                None => PushButton::new(&title),
            };
            b.set_style(ButtonStyle::Flat);
            b.set_compact(true);
            b.set_tool_tip(&title);
            let w = Rc::downgrade(self);
            b.clicked().connect(move |_| {
                if let Some(c) = w.upgrade() {
                    let text = c.input.text();
                    c.action.emit(&(id.clone(), text));
                }
            });
            self.toolbar.add_widget(&b);
        }
        self.toolbar.add_stretch();

        let message = s(content, "message");
        self.status.set_text(message.as_str());
        self.status.set_visible(!message.is_empty());

        match content.get("input").filter(|i| i.is_object()) {
            Some(input) => {
                self.input.set_placeholder_text(&s(input, "placeholder"));
                if let Some(v) = input.get("value").and_then(Value::as_str) {
                    self.input.set_text(v);
                }
                let enabled = input.get("enabled").and_then(Value::as_bool).unwrap_or(true);
                self.input.set_enabled(enabled);
                self.send.set_enabled(enabled);
                *self.input_action.borrow_mut() = s(input, "action");
                self.input.set_visible(true);
                self.send.set_visible(true);
            }
            None => {
                self.input_action.borrow_mut().clear();
                self.input.set_visible(false);
                self.send.set_visible(false);
            }
        }

        let messages = conv.get("messages").and_then(Value::as_array).cloned().unwrap_or_default();
        let empty = s(&conv, "empty");
        self.empty.set_text(empty.as_str());
        self.empty.set_visible(messages.is_empty() && !empty.is_empty());
        self.set_messages(&messages);
    }

    fn set_messages(self: &Rc<Self>, messages: &[Value]) {
        let mut shown = self.shown.borrow_mut();
        // Messages en trop (nouvelle conversation) ou de rôle différent.
        let keep = shown.iter().zip(messages).take_while(|(m, v)| m.role == s(v, "role")).count();
        for m in shown.drain(keep..) {
            m.root.delete_later();
        }
        for (i, v) in messages.iter().enumerate() {
            let role = s(v, "role");
            let title = Some(s(v, "title")).filter(|t| !t.is_empty()).unwrap_or_else(|| match role.as_str() {
                "user" => "Vous".to_string(),
                "assistant" => "Assistant".to_string(),
                r => r.to_string(),
            });
            let pending = v.get("pending").and_then(Value::as_bool).unwrap_or(false);
            let title = if pending { format!("{title} · …") } else { title };
            let text = s(v, "markdown");
            if i >= shown.len() {
                shown.push(self.make(&role));
            }
            let m = &shown[i];
            if m.title.text() != title {
                m.title.set_text(title.as_str());
            }
            m.body.set_markdown(&text);
        }
    }

    fn make(self: &Rc<Self>, role: &str) -> Shown {
        let root = VBoxLayout::with_spacing(4);
        root.add_class("chat-message");
        root.add_class(if role == "user" { "chat-user" } else { "chat-assistant" });
        let head = HBoxLayout::with_spacing(6);
        head.add_class("chat-head");
        let ic = Icon::sized(if role == "user" { StandardIcon::User } else { StandardIcon::Performance }, 14);
        let title = Label::styled("", TextStyle::Strong);
        head.add_widget(&ic);
        head.add_widget(&title);
        root.add_widget(&head);
        let body = Markdown::new();
        body.set_code_actions(vec![
            ("copy".into(), "Copier".into(), Some(StandardIcon::Copy)),
            ("insert".into(), "Insérer dans l'éditeur (au curseur)".into(), Some(StandardIcon::Download)),
        ]);
        let w = Rc::downgrade(self);
        body.code_action().connect(move |(action, code)| {
            if let (Some(c), "insert") = (w.upgrade(), action.as_str()) {
                c.insert_code.emit(code);
            }
        });
        root.add_widget(&body);
        self.list.add_widget(&root);
        Shown { role: role.to_string(), root, title, body }
    }

    /// Nombre de messages affichés (tests).
    #[cfg(test)]
    pub fn shown_len(&self) -> usize {
        self.shown.borrow().len()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::headless_app;
    use serde_json::json;

    #[test]
    fn messages_render_and_stream_in_place() {
        let (_app, _b) = headless_app();
        let c = Conversation::new();
        let got = Rc::new(RefCell::new(Vec::new()));
        let g = got.clone();
        c.action.connect(move |a| g.borrow_mut().push(a.clone()));
        c.update(&json!({
            "input": {"placeholder": "Demander…", "action": "ask"},
            "actions": [{"id": "new", "title": "Nouvelle conversation", "icon": "add"}],
            "conversation": {"messages": [
                {"role": "user", "markdown": "Que fait `f` ?"},
                {"role": "assistant", "markdown": "Elle **compare**", "pending": true}]}
        }));
        assert_eq!(c.shown_len(), 2);
        assert_eq!(c.shown.borrow()[1].title.text(), "Assistant · …");
        let body = c.shown.borrow()[1].body.clone();
        c.update(&json!({"input": {"action": "ask"}, "conversation": {"messages": [
            {"role": "user", "markdown": "Que fait `f` ?"},
            {"role": "assistant", "markdown": "Elle **compare** les mots de passe.\n\n1. un\n2. deux"}]}}));
        // Même widget, contenu complété.
        assert_eq!(c.shown_len(), 2);
        assert_eq!(c.shown.borrow()[1].body.widget_id(), body.widget_id());
        assert_eq!(body.blocks().len(), 2);
        assert_eq!(c.shown.borrow()[1].title.text(), "Assistant");
        c.input.set_text("Et g ?");
        c.submit();
        assert_eq!(got.borrow()[0], ("ask".to_string(), "Et g ?".to_string()));
        // Nouvelle conversation : messages retirés.
        c.update(&json!({"conversation": {"messages": [], "empty": "Posez une question"}}));
        assert_eq!(c.shown_len(), 0);
    }
}
