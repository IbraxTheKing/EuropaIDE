//! Questions des Mods à l'utilisateur (Mod API 1.6) : choix dans une liste
//! (`quickPick`, simple ou multiple), saisie (`inputBox`) et choix d'un
//! dossier ou d'un fichier (`openDialog`). L'interface reçoit « prompt »
//! et répond par `promptResult` (null si l'utilisateur annule).
//!
//! Un choix demandé avec `"at": "cursor"` s'ouvre sous le curseur de
//! l'éditeur courant (comme les actions rapides), sinon dans un dialogue
//! avec filtre.

use std::cell::RefCell;
use std::path::PathBuf;
use std::rc::Rc;

use nativeui::prelude::*;
use nativeui::system::{self, ButtonRole, Dialog, DialogButton, DialogInput, DialogKind, FileDialog, FileDialogMode};
use serde_json::{json, Value};

use super::Workbench;

/// Question posée sous le curseur, en attente du choix.
pub(super) struct CursorPrompt {
    pub id: String,
    pub path: PathBuf,
    pub multi: bool,
}

fn s(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

/// Élément de liste : chaîne, ou {label, description, detail, picked}.
fn item_texts(it: &Value) -> (String, String, bool) {
    match it {
        Value::String(t) => (t.clone(), String::new(), false),
        _ => {
            let detail = [s(it, "description"), s(it, "detail")].into_iter().filter(|x| !x.is_empty()).collect::<Vec<_>>().join(" · ");
            (s(it, "label"), detail, it.get("picked").and_then(Value::as_bool).unwrap_or(false))
        }
    }
}

impl Workbench {
    pub(super) fn on_prompt(self: &Rc<Self>, e: &Value) {
        let id = s(e, "promptId");
        if id.is_empty() {
            return;
        }
        match e.get("kind").and_then(Value::as_str) {
            Some("quickPick") => self.prompt_quick_pick(id, e),
            Some("inputBox") => self.prompt_input_box(id, e),
            Some("openDialog") => self.prompt_open_dialog(id, e),
            _ => self.answer_prompt(&id, Value::Null),
        }
    }

    /// Mod arrêté pendant la question : la liste sous le curseur est oubliée.
    pub(super) fn on_prompt_closed(&self, e: &Value) {
        let id = s(e, "promptId");
        let mut nav = self.nav.borrow_mut();
        if nav.prompt.as_ref().is_some_and(|p| p.id == id) {
            nav.prompt = None;
        }
    }

    pub(super) fn answer_prompt(&self, id: &str, result: Value) {
        self.post_to_mods(json!({"type": "promptResult", "promptId": id, "result": result}));
    }

    fn prompt_quick_pick(self: &Rc<Self>, id: String, e: &Value) {
        let items: Vec<(String, String, bool)> = e.get("items").and_then(Value::as_array).map(|a| a.iter().map(item_texts).collect()).unwrap_or_default();
        let multi = e.get("canPickMany").and_then(Value::as_bool).unwrap_or(false);
        if items.is_empty() {
            return self.answer_prompt(&id, Value::Null);
        }
        if s(e, "at") == "cursor" {
            if let Some((path, ed)) = self.current_doc() {
                // Une question précédente restée ouverte est annulée.
                let old = self.nav.borrow_mut().prompt.replace(CursorPrompt { id, path, multi });
                if let Some(old) = old {
                    self.answer_prompt(&old.id, Value::Null);
                }
                {
                    let mut nav = self.nav.borrow_mut();
                    nav.run_menu = None;
                    nav.choices = None;
                }
                let labels = items.iter().map(|(l, d, _)| (l.clone(), if multi && d.is_empty() { "Espace : cocher".into() } else { d.clone() })).collect();
                if multi {
                    ed.show_checklist(labels, items.iter().map(|(_, _, p)| *p).collect());
                } else {
                    ed.show_choices(labels);
                }
                return;
            }
        }
        self.quick_pick_dialog(id, e, items, multi);
    }

    /// Choix sous le curseur ; false si la liste ne vient pas d'une question.
    pub(super) fn on_prompt_choice(&self, path: &std::path::Path, i: usize) -> bool {
        let p = self.nav.borrow_mut().prompt.take();
        match p {
            Some(p) if p.path == path && !p.multi => {
                self.answer_prompt(&p.id, json!({"index": i}));
                true
            }
            other => {
                self.nav.borrow_mut().prompt = other;
                false
            }
        }
    }

    pub(super) fn on_prompt_checked(&self, path: &std::path::Path, picked: &[usize]) {
        let p = self.nav.borrow_mut().prompt.take();
        match p {
            Some(p) if p.path == path && p.multi => self.answer_prompt(&p.id, json!({"indices": picked})),
            other => self.nav.borrow_mut().prompt = other,
        }
    }

    fn quick_pick_dialog(self: &Rc<Self>, id: String, e: &Value, items: Vec<(String, String, bool)>, multi: bool) {
        let title = Some(s(e, "title")).filter(|t| !t.is_empty()).unwrap_or_else(|| "Choisir".into());
        let dialog = nativeui::Dialog::new(&self.window, &title);
        let root = VBoxLayout::with_spacing(6);
        let filter = LineEdit::search();
        filter.set_placeholder_text(&Some(s(e, "placeholder")).filter(|t| !t.is_empty()).unwrap_or_else(|| "Filtrer…".into()));
        root.add_widget(&filter);
        let items = Rc::new(items);
        let shown = Rc::new(RefCell::new(Vec::<usize>::new()));
        // Choix multiple : une case par élément ; simple : une liste filtrée.
        let checks: Vec<CheckBox> = if multi { items.iter().map(|(l, d, p)| {
            let c = CheckBox::new(&if d.is_empty() { l.clone() } else { format!("{l} — {d}") }, *p);
            root.add_widget(&c);
            c
        }).collect() } else { Vec::new() };
        let list = ListWidget::new();
        if !multi {
            list.set_compact(true);
            list.set_vexpand(true);
            list.set_minimum_size(460, 260);
            root.add_widget(&list);
        }
        let fill = {
            let (list, items, shown, checks) = (list.clone(), items.clone(), shown.clone(), checks.clone());
            move |q: &str| {
                let q = q.to_lowercase();
                let idx: Vec<usize> = (0..items.len()).filter(|&i| q.is_empty() || items[i].0.to_lowercase().contains(&q) || items[i].1.to_lowercase().contains(&q)).collect();
                for (i, c) in checks.iter().enumerate() {
                    c.set_visible(idx.contains(&i));
                }
                if checks.is_empty() {
                    list.set_items(idx.iter().map(|&i| ListItem { title: items[i].0.clone(), subtitle: Some(items[i].1.clone()).filter(|d| !d.is_empty()), icon: None, indent: 0, tint: None }).collect());
                    list.set_current_row(if idx.is_empty() { None } else { Some(0) });
                }
                *shown.borrow_mut() = idx;
            }
        };
        fill("");
        let f2 = fill.clone();
        filter.text_changed().connect(move |q| f2(q));
        dialog.set_content(&root);
        dialog.add_button("ok", "OK", ButtonRole::Default);
        dialog.add_button("cancel", nativeui::system::cancel_label(), ButtonRole::Cancel);
        dialog.set_width(500);
        let answered = Rc::new(std::cell::Cell::new(false));
        let finish = {
            let (me, list, shown, dialog, answered, id) = (Rc::downgrade(self), list.clone(), shown.clone(), dialog.clone(), answered.clone(), id.clone());
            move |ok: bool| {
                if answered.replace(true) {
                    return;
                }
                dialog.close();
                let Some(me) = me.upgrade() else { return };
                let result = match (ok, multi) {
                    (false, _) => Value::Null,
                    (true, true) => json!({"indices": checks.iter().enumerate().filter(|(_, c)| c.is_checked()).map(|(i, _)| i).collect::<Vec<_>>()}),
                    (true, false) => match list.current_row().and_then(|r| shown.borrow().get(r).copied()).or_else(|| shown.borrow().first().copied()) {
                        Some(i) => json!({"index": i}),
                        None => Value::Null,
                    },
                };
                me.answer_prompt(&id, result);
            }
        };
        let f = finish.clone();
        filter.return_pressed().connect(move |_| f(true));
        dialog.response().connect(move |r| finish(r == "ok"));
        dialog.show();
        filter.grab_focus();
    }

    fn prompt_input_box(self: &Rc<Self>, id: String, e: &Value) {
        let mut buttons: Vec<DialogButton> = e
            .get("buttons")
            .and_then(Value::as_array)
            .map(|a| a.iter().filter_map(Value::as_str).enumerate().map(|(i, l)| DialogButton { label: l.into(), role: if i == 0 { ButtonRole::Default } else { ButtonRole::Normal } }).collect())
            .unwrap_or_default();
        if buttons.is_empty() {
            buttons.push(DialogButton { label: "OK".into(), role: ButtonRole::Default });
        }
        let n = buttons.len();
        buttons.push(DialogButton { label: nativeui::system::cancel_label().into(), role: ButtonRole::Cancel });
        let dialog = Dialog {
            kind: DialogKind::Question,
            title: Some(s(e, "title")).filter(|t| !t.is_empty()).unwrap_or_else(|| "Saisie".into()),
            message: s(e, "prompt"),
            buttons,
            input: Some(DialogInput { text: s(e, "value"), placeholder: s(e, "placeholder"), selection: None }),
        };
        let me = Rc::downgrade(self);
        system::show_dialog(self.parent(), dialog, move |r| {
            let Some(me) = me.upgrade() else { return };
            let result = match r.button {
                Some(b) if b < n => json!({"value": r.text, "button": b}),
                _ => Value::Null,
            };
            me.answer_prompt(&id, result);
        });
    }

    fn prompt_open_dialog(self: &Rc<Self>, id: String, e: &Value) {
        let folders = e.get("folders").and_then(Value::as_bool).unwrap_or(false);
        let start = PathBuf::from(s(e, "defaultPath"));
        let d = FileDialog {
            mode: if folders { FileDialogMode::OpenFolder } else { FileDialogMode::OpenFile },
            title: Some(s(e, "title")).filter(|t| !t.is_empty()).unwrap_or_else(|| if folders { "Choisir un dossier".into() } else { "Choisir un fichier".into() }),
            directory: start.is_dir().then_some(start),
            accept_label: Some("Choisir".into()),
            ..Default::default()
        };
        let me = Rc::downgrade(self);
        system::show_file_dialog(None, d, move |paths| {
            let Some(me) = me.upgrade() else { return };
            let result = paths.into_iter().next().map(|p| json!({"path": p.to_string_lossy()})).unwrap_or(Value::Null);
            me.answer_prompt(&id, result);
        });
    }
}
