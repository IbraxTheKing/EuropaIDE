//! Page Paramètres (Ctrl+,) : apparence, éditeur et paramètres des Mods,
//! avec une recherche. Chaque changement s'applique tout de suite et
//! s'écrit dans `settings.json` (utilisateur ou projet).
//!
//! ```text
//!   Paramètres                       [ Rechercher un paramètre… ]
//!   Enregistrer dans : [Utilisateur ▾]           Ouvrir settings.json
//!
//!   APPARENCE
//!   Thème                                         [Ardoise ▾]
//!   ÉDITEUR
//!   Rouvrir les fichiers au démarrage                   (•)
//!   MOD GIT                                            (•) activé
//!   path   Chemin de git                         [________]
//! ```
//!
//! Les paramètres des Mods viennent de leur schéma (`contributes.settings`) :
//! le Core valide les valeurs et prévient les Mods.

use std::cell::RefCell;
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::{json, Value};

use super::look;

/// Paramètres propres à l'interface, en tête de `settings.json`.
pub const RESTORE_SESSION: &str = "editor.restoreSession";

/// Ligne de la page, pour la recherche : texte cherché et widget.
struct Row {
    haystack: String,
    widget: VBoxLayout,
    section: usize,
}

pub struct SettingsPage {
    pub root: VBoxLayout,
    body: VBoxLayout,
    search: LineEdit,
    scope: ComboBox,
    rows: RefCell<Vec<Row>>,
    sections: RefCell<Vec<VBoxLayout>>,
    /// Mods et schémas affichés (la page n'est reconstruite que s'ils changent).
    signature: RefCell<String>,
    /// Paramètre d'un Mod modifié : (Mod, clé, valeur ou null, couche projet).
    pub setting_changed: Signal<(String, String, Value, bool)>,
    /// Mod activé ou désactivé.
    pub mod_toggled: Signal<(String, bool)>,
    /// Paramètre de l'interface modifié (clé en tête de settings.json).
    pub shell_setting: Signal<(String, Value)>,
    /// Ouvrir settings.json (true : celui du projet).
    pub open_file: Signal<bool>,
    /// Action du workbench (thèmes : « look.theme.ardoise »…).
    pub action: Signal<String>,
}

impl SettingsPage {
    pub fn new() -> Rc<Self> {
        let root = VBoxLayout::with_spacing(14);
        root.set_object_name("settings-page");
        root.set_contents_margins(32, 20, 32, 20);
        root.set_hexpand(true);
        root.set_vexpand(true);

        let head = HBoxLayout::with_spacing(12);
        head.add_widget(&Label::styled("Paramètres", TextStyle::Title));
        head.add_stretch();
        let search = LineEdit::search();
        search.set_placeholder_text("Rechercher un paramètre…");
        search.set_fixed_width(320);
        head.add_widget(&search);
        root.add_widget(&head);

        let bar = HBoxLayout::with_spacing(8);
        let l = Label::new("Enregistrer dans :");
        l.set_tone(Tone::Dim);
        bar.add_widget(&l);
        let scope = ComboBox::new(&["Utilisateur (tous les projets)", "Projet (.europaide/settings.json)"]);
        scope.set_current_index(Some(0));
        bar.add_widget(&scope);
        bar.add_stretch();
        let open = PushButton::with_icon(StandardIcon::Document, "Ouvrir settings.json");
        open.set_style(ButtonStyle::Flat);
        bar.add_widget(&open);
        root.add_widget(&bar);

        let body = VBoxLayout::with_spacing(18);
        body.set_contents_margins(0, 4, 12, 24);
        let scroll = ScrollArea::new();
        scroll.set_widget(&body);
        scroll.set_vexpand(true);
        scroll.set_hexpand(true);
        root.add_widget(&scroll);

        let me = Rc::new(Self {
            root,
            body,
            search,
            scope,
            rows: RefCell::new(Vec::new()),
            sections: RefCell::new(Vec::new()),
            signature: RefCell::new(String::from("-")),
            setting_changed: Signal::new(),
            mod_toggled: Signal::new(),
            shell_setting: Signal::new(),
            open_file: Signal::new(),
            action: Signal::new(),
        });
        let w = Rc::downgrade(&me);
        me.search.text_changed().connect(move |q| {
            if let Some(me) = w.upgrade() {
                me.filter(q);
            }
        });
        let w = Rc::downgrade(&me);
        open.clicked().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.open_file.emit(&me.workspace_scope());
            }
        });
        me
    }

    /// La couche choisie est celle du projet.
    fn workspace_scope(&self) -> bool {
        self.scope.current_index() == Some(1)
    }

    pub fn focus_search(&self) {
        self.search.grab_focus();
    }

    /// (Re)construit la page avec les Mods et les paramètres de l'interface.
    /// Les valeurs seules qui changent ne la reconstruisent pas (la saisie
    /// en cours n'est pas perdue).
    pub fn set_data(self: &Rc<Self>, mods: &[Value], shell: &Value) {
        let sig: String = mods
            .iter()
            .map(|m| format!("{}|{}|{}", str_of(m, "id"), str_of(m, "state") == "disabled", m.pointer("/settings/schema").map(Value::to_string).unwrap_or_default()))
            .collect::<Vec<_>>()
            .join(";");
        if *self.signature.borrow() == sig {
            return;
        }
        *self.signature.borrow_mut() = sig;
        self.body.clear();
        self.rows.borrow_mut().clear();
        self.sections.borrow_mut().clear();

        // Apparence : thèmes communs à tous les OS.
        let s = self.section("Apparence");
        let prefs = look::Prefs::load();
        let themes = look::themes();
        let names: Vec<&str> = themes.iter().map(|t| t.title).collect();
        let theme = ComboBox::new(&names);
        theme.set_current_index(themes.iter().position(|t| t.id == prefs.theme));
        let w = Rc::downgrade(self);
        theme.current_index_changed().connect(move |i| {
            if let (Some(me), Some(i)) = (w.upgrade(), *i) {
                me.action.emit(&format!("look.theme.{}", look::themes()[i].id));
            }
        });
        self.row(s, "Thème", "Couleurs de la fenêtre et de l'éditeur, identiques sur tous les systèmes.", "theme apparence couleurs", &theme);
        let schemes = ComboBox::new(&["Sombre", "Clair", "Comme le système"]);
        schemes.set_current_index(Some(match prefs.scheme {
            ColorScheme::Dark => 0,
            ColorScheme::Light => 1,
            _ => 2,
        }));
        let w = Rc::downgrade(self);
        schemes.current_index_changed().connect(move |i| {
            if let (Some(me), Some(i)) = (w.upgrade(), *i) {
                me.action.emit(&format!("look.scheme.{}", ["dark", "light", "system"][i.min(2)]));
            }
        });
        self.row(s, "Mode", "Sombre, clair, ou comme le système.", "sombre clair dark light scheme", &schemes);

        // Éditeur.
        let s = self.section("Éditeur");
        let restore = Switch::new(shell.get(RESTORE_SESSION).and_then(Value::as_bool).unwrap_or(true));
        let w = Rc::downgrade(self);
        restore.toggled().connect(move |on| {
            if let Some(me) = w.upgrade() {
                me.shell_setting.emit(&(RESTORE_SESSION.to_string(), json!(on)));
            }
        });
        self.row(s, "Rouvrir les fichiers au démarrage", "Les fichiers ouverts, l'onglet actif et la position du curseur reviennent quand le dossier est rouvert.", RESTORE_SESSION, &restore);

        // Un groupe par Mod : activation, puis les paramètres de son schéma.
        let mut sorted: Vec<&Value> = mods.iter().collect();
        sorted.sort_by_key(|m| str_of(m, "name").to_lowercase());
        for m in sorted {
            let id = str_of(m, "id");
            let name = str_of(m, "name");
            let s = self.section(&format!("Mod {}", if name.is_empty() { &id } else { &name }));
            let on = Switch::new(str_of(m, "state") != "disabled");
            let (w, mid) = (Rc::downgrade(self), id.clone());
            on.toggled().connect(move |v| {
                if let Some(me) = w.upgrade() {
                    me.mod_toggled.emit(&(mid.clone(), *v));
                }
            });
            self.row(s, "Activé", &str_of(m, "description"), &format!("{id} {name} activer désactiver"), &on);
            let schema = m.pointer("/settings/schema").cloned().unwrap_or(Value::Null);
            let values = m.pointer("/settings/values").cloned().unwrap_or(Value::Null);
            let Some(props) = schema.get("properties").and_then(Value::as_object) else { continue };
            for (key, p) in props {
                // « enabled » : déjà l'interrupteur « Activé ».
                if key == "enabled" {
                    continue;
                }
                let value = values.get(key).cloned().or_else(|| p.get("default").cloned()).unwrap_or(Value::Null);
                let title = p.get("title").and_then(Value::as_str).map(str::to_string).unwrap_or_else(|| key.clone());
                let mut desc = str_of(p, "description");
                if let Some(d) = p.get("default").filter(|d| !d.is_null() && !(d.is_string() && d.as_str() == Some(""))) {
                    if !matches!(d, Value::Bool(_)) {
                        desc = format!("{desc}{}Par défaut : {}", if desc.is_empty() { "" } else { " " }, short(d));
                    }
                }
                let hay = format!("{id} {name} {key} {title} {desc}");
                let control = self.control(&id, key, p, &value);
                self.row_dyn(s, &title, &desc, &hay, &control);
            }
        }
        let q = self.search.text();
        self.filter(&q);
    }

    /// Contrôle adapté au type du paramètre.
    fn control(self: &Rc<Self>, mod_id: &str, key: &str, p: &Value, value: &Value) -> HBoxLayout {
        let boxed = HBoxLayout::new();
        (self.control_widget(mod_id, key, p, value))(&boxed);
        boxed
    }

    fn control_widget(self: &Rc<Self>, mod_id: &str, key: &str, p: &Value, value: &Value) -> Box<dyn FnOnce(&HBoxLayout)> {
        let emit = {
            let (w, mod_id, key) = (Rc::downgrade(self), mod_id.to_string(), key.to_string());
            Rc::new(move |v: Value| {
                if let Some(me) = w.upgrade() {
                    me.setting_changed.emit(&(mod_id.clone(), key.clone(), v, me.workspace_scope()));
                }
            })
        };
        if let Some(options) = p.get("enum").and_then(Value::as_array) {
            let labels: Vec<String> = options.iter().map(short).collect();
            let refs: Vec<&str> = labels.iter().map(String::as_str).collect();
            let c = ComboBox::new(&refs);
            c.set_current_index(options.iter().position(|o| o == value));
            let options = options.clone();
            c.current_index_changed().connect(move |i| {
                if let Some(v) = i.and_then(|i| options.get(i)) {
                    emit(v.clone());
                }
            });
            return Box::new(move |h: &HBoxLayout| h.add_widget(&c));
        }
        match p.get("type").and_then(Value::as_str).unwrap_or_default() {
            "boolean" => {
                let s = Switch::new(value.as_bool().unwrap_or(false));
                s.toggled().connect(move |v| emit(json!(v)));
                Box::new(move |h: &HBoxLayout| h.add_widget(&s))
            }
            t @ ("integer" | "number") => {
                let min = p.get("minimum").and_then(Value::as_f64).unwrap_or(if t == "integer" { -1e9 } else { -1e12 });
                let max = p.get("maximum").and_then(Value::as_f64).unwrap_or(1e9);
                let step = if t == "integer" { 1.0 } else { 0.1 };
                let n = NumberField::new(min, max, step);
                if t == "number" {
                    n.set_digits(2);
                }
                n.set_value(value.as_f64().unwrap_or(min.max(0.0)));
                n.set_fixed_width(140);
                let integer = t == "integer";
                n.value_changed().connect(move |v| emit(if integer { json!(v.round() as i64) } else { json!(v) }));
                Box::new(move |h: &HBoxLayout| h.add_widget(&n))
            }
            "string" => {
                let e = LineEdit::new();
                e.set_text(value.as_str().unwrap_or_default());
                e.set_fixed_width(280);
                // Écrit après une courte pause de frappe (un seul écrit par mot).
                let timer = Timer::with_interval(600);
                let pending = Rc::new(RefCell::new(None::<String>));
                let (p2, t2) = (pending.clone(), timer.clone());
                e.text_changed().connect(move |t| {
                    *p2.borrow_mut() = Some(t.clone());
                    t2.stop();
                    t2.start();
                });
                let (p3, t3, emit2) = (pending.clone(), timer.clone(), emit.clone());
                timer.timeout().connect(move |_| {
                    t3.stop();
                    if let Some(t) = p3.borrow_mut().take() {
                        emit2(json!(t));
                    }
                });
                let (p4, t4) = (pending, timer);
                e.return_pressed().connect(move |_| {
                    t4.stop();
                    if let Some(t) = p4.borrow_mut().take() {
                        emit(json!(t));
                    }
                });
                Box::new(move |h: &HBoxLayout| h.add_widget(&e))
            }
            _ => {
                // Listes et objets : dans le fichier.
                let b = PushButton::new("Modifier dans settings.json");
                b.set_style(ButtonStyle::Flat);
                let w = Rc::downgrade(self);
                b.clicked().connect(move |_| {
                    if let Some(me) = w.upgrade() {
                        me.open_file.emit(&me.workspace_scope());
                    }
                });
                Box::new(move |h: &HBoxLayout| h.add_widget(&b))
            }
        }
    }

    fn section(&self, title: &str) -> usize {
        let v = VBoxLayout::with_spacing(10);
        let h = Label::styled(&title.to_uppercase(), TextStyle::Caption);
        h.set_tone(Tone::Dim);
        v.add_widget(&h);
        self.body.add_widget(&v);
        let mut s = self.sections.borrow_mut();
        s.push(v);
        s.len() - 1
    }

    fn row(&self, section: usize, title: &str, desc: &str, keywords: &str, control: &impl Widget) {
        self.row_dyn(section, title, desc, &format!("{title} {desc} {keywords}"), control);
    }

    fn row_dyn(&self, section: usize, title: &str, desc: &str, haystack: &str, control: &impl Widget) {
        let row = VBoxLayout::with_spacing(2);
        let top = HBoxLayout::with_spacing(12);
        top.add_widget(&Label::styled(title, TextStyle::Strong));
        top.add_stretch();
        top.add_widget(control);
        row.add_widget(&top);
        if !desc.is_empty() {
            let d = Label::new(desc);
            d.set_tone(Tone::Dim);
            d.set_word_wrap(true);
            row.add_widget(&d);
        }
        self.sections.borrow()[section].add_widget(&row);
        self.rows.borrow_mut().push(Row { haystack: format!("{title} {haystack}").to_lowercase(), widget: row, section });
    }

    /// Ne montre que les paramètres qui contiennent tous les mots cherchés.
    fn filter(&self, q: &str) {
        let words: Vec<String> = q.to_lowercase().split_whitespace().map(str::to_string).collect();
        let mut shown = vec![false; self.sections.borrow().len()];
        for r in self.rows.borrow().iter() {
            let ok = words.iter().all(|w| r.haystack.contains(w.as_str()));
            r.widget.set_visible(ok);
            if ok {
                shown[r.section] = true;
            }
        }
        for (s, on) in self.sections.borrow().iter().zip(shown) {
            s.set_visible(on);
        }
    }

    /// Paramètres visibles (tests).
    #[cfg(test)]
    pub fn visible_rows(&self) -> Vec<String> {
        let words: Vec<String> = self.search.text().to_lowercase().split_whitespace().map(str::to_string).collect();
        self.rows.borrow().iter().filter(|r| words.iter().all(|w| r.haystack.contains(w.as_str()))).map(|r| r.haystack.clone()).collect()
    }

    #[cfg(test)]
    pub fn search_for(&self, q: &str) {
        self.search.set_text(q);
        self.filter(q);
    }
}

fn str_of(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

/// Valeur JSON courte, lisible (chaînes sans guillemets).
fn short(v: &Value) -> String {
    match v {
        Value::String(s) => s.clone(),
        other => other.to_string(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::headless_app;

    #[test]
    fn page_lists_mod_settings_and_filters() {
        let (_app, _b) = headless_app();
        let page = SettingsPage::new();
        let mods = vec![json!({
            "id": "com.europaide.git", "name": "Git", "state": "running", "description": "Contrôle de version",
            "settings": {"schema": {"properties": {
                "path": {"type": "string", "default": "git", "description": "Exécutable git"},
                "autoRefreshSeconds": {"type": "integer", "minimum": 0, "default": 5},
                "mode": {"enum": ["rapide", "complet"], "default": "rapide"}
            }}, "values": {"path": "/usr/bin/git"}}
        })];
        let changed = Rc::new(RefCell::new(Vec::new()));
        let c2 = changed.clone();
        page.setting_changed.connect(move |c| c2.borrow_mut().push(c.clone()));
        page.set_data(&mods, &json!({}));
        // Apparence (2), éditeur (1), Git : activé + 3 paramètres.
        assert_eq!(page.visible_rows().len(), 7);
        page.search_for("git exécutable");
        assert_eq!(page.visible_rows().len(), 1);
        page.search_for("rouvrir");
        assert_eq!(page.visible_rows().len(), 1);
        // Même Mods et schémas : la page n'est pas reconstruite.
        let before = page.rows.borrow().len();
        page.set_data(&mods, &json!({}));
        assert_eq!(page.rows.borrow().len(), before);
    }
}
