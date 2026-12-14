//! Interface déclarative des Mods (Mod API 1.4) : vues `.nuiv`, menus
//! contextuels, barre d'outils, titres des vues, palette de commandes et
//! raccourcis, filtrés par les clauses « when » évaluées par le Core.
//!
//! Contexte d'une clause : clés du Core (`context/set` des Mods, préfixées
//! par leur espace de noms) et clés de l'interface : `editorLangId`,
//! `resourcePath`, `resourceFilename`, `resourceExtname`,
//! `explorerResourceIsFolder`, `resourceRole` (organisation des projets :
//! `module`, `sources`, `tests`, `resources`, `testResources`), `view`.

use std::path::Path;
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::{json, Map, Value};

use super::mod_views;
use super::Workbench;
use crate::mods;

/// Entrée de menu contribuée : commande, titre, icône.
pub(super) type MenuEntry = (String, String, Option<String>);

/// Touches gardées par l'éditeur et passées aux Mods par `run_editor_key`.
pub(super) const EDITOR_KEYS: &[&str] = &["Primary+Space"];

impl Workbench {
    /// Arguments d'une commande lancée depuis l'éditeur (raccourci, menu
    /// contextuel) : `[chemin, {line, column}]` (positions depuis 0), ou `[]`
    /// sans document.
    pub(super) fn editor_args(&self) -> Value {
        match self.current_doc() {
            Some((p, e)) => {
                let pos = e.cursor_pos();
                let mut at = json!({"line": pos.line, "column": pos.column});
                let selected = e.selected_text();
                if !selected.is_empty() {
                    at["selectedText"] = json!(selected);
                }
                json!([p.to_string_lossy(), at])
            }
            None => json!([]),
        }
    }

    /// Touche gardée par l'éditeur (Ctrl+Espace) : commande de Mod qui la
    /// déclare et dont la clause when est vraie ; false s'il n'y en a pas.
    pub(super) fn run_editor_key(&self, key: &str, path: &Path) -> bool {
        let ctx = self.context_for(Some(path), Some(false), None);
        let command = {
            let meta = self.command_meta.borrow();
            meta.iter()
                .filter(|(id, m)| m.get("enabled").and_then(Value::as_bool) != Some(false) && !id.is_empty())
                .find_map(|(id, m)| {
                    m.get("keybindings")?.as_array()?.iter().find_map(|kb| {
                        let k = if cfg!(target_os = "macos") { kb.get("mac").and_then(Value::as_str).or_else(|| kb.get("key").and_then(Value::as_str)) } else { kb.get("key").and_then(Value::as_str) }?;
                        (normalize_key(k).eq_ignore_ascii_case(key) && mods::when(&str_of(kb, "when"), &ctx)).then(|| id.clone())
                    })
                })
        };
        match command {
            Some(c) => {
                self.run_contributed(&c, self.editor_args());
                true
            }
            None => false,
        }
    }

    pub(super) fn wire_contributions(self: &Rc<Self>) {
        let w = Rc::downgrade(self);
        *self.editors.extra_context.borrow_mut() = Some(Rc::new(move |p: &Path| {
            let Some(me) = w.upgrade() else { return Vec::new() };
            let ctx = me.context_for(Some(p), None, None);
            me.menu_entries("editor/context", &ctx).into_iter().map(|(c, t, _)| (c, t)).collect()
        }));
        let w = Rc::downgrade(self);
        *self.sidebar.extra_context.borrow_mut() = Some(Rc::new(move |p: &Path, is_dir: bool| {
            let Some(me) = w.upgrade() else { return Vec::new() };
            let ctx = me.context_for(Some(p), Some(is_dir), None);
            me.menu_entries("explorer/context", &ctx).into_iter().map(|(c, t, _)| (c, t)).collect()
        }));
        let me = Rc::downgrade(self);
        self.sidebar.view_command.connect(move |(view, cmd)| {
            if let Some(me) = me.upgrade() {
                me.run_contributed(cmd, json!([view]));
            }
        });
        let me = Rc::downgrade(self);
        self.aside.view_command.connect(move |(view, cmd)| {
            if let Some(me) = me.upgrade() {
                me.run_contributed(cmd, json!([view]));
            }
        });
        let me = Rc::downgrade(self);
        self.editors.changed.connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.publish_ui_context();
                me.refresh_mod_toolbar();
            }
        });
    }

    /// Contexte des clauses when : Core, éditeur courant ou `path`.
    pub(super) fn context_for(&self, path: Option<&Path>, is_dir: Option<bool>, view: Option<&str>) -> Value {
        let mut ctx: Map<String, Value> = self.core_context.borrow().clone();
        let path = path.map(Path::to_path_buf).or_else(|| self.editors.current_path());
        if let Some(p) = &path {
            if is_dir != Some(true) {
                ctx.insert("editorLangId".into(), json!(self.language_of(p)));
                let selection = self.editors.editor_for(p).is_some_and(|e| !e.selected_text().is_empty());
                ctx.insert("editorHasSelection".into(), json!(selection));
            }
            ctx.insert("resourcePath".into(), json!(p.to_string_lossy()));
            ctx.insert("resourceFilename".into(), json!(p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()));
            ctx.insert("resourceExtname".into(), json!(p.extension().map(|e| format!(".{}", e.to_string_lossy())).unwrap_or_default()));
        }
        if let Some(d) = is_dir {
            ctx.insert("explorerResourceIsFolder".into(), json!(d));
        }
        if let Some(p) = &path {
            ctx.insert("resourceRole".into(), json!(resource_role(p)));
        }
        if let Some(v) = view {
            ctx.insert("view".into(), json!(v));
        }
        Value::Object(ctx)
    }

    /// Entrées visibles d'un emplacement de menu : clause when vraie et
    /// commande disponible.
    pub(super) fn menu_entries(&self, location: &str, ctx: &Value) -> Vec<MenuEntry> {
        let menus = self.ui_menus.borrow();
        let mut out = Vec::new();
        for it in menus.get(location).and_then(Value::as_array).into_iter().flatten() {
            let command = str_of(it, "command");
            if command.is_empty() || !self.command_enabled(&command) || !mods::when(&str_of(it, "when"), ctx) {
                continue;
            }
            out.push((command, str_of(it, "title"), it.get("icon").and_then(Value::as_str).map(str::to_string)));
        }
        out
    }

    /// Commande connue du Core et disponible (enablement).
    fn command_enabled(&self, command: &str) -> bool {
        self.command_meta.borrow().get(command).is_some_and(|m| m.get("enabled").and_then(Value::as_bool) != Some(false))
    }

    /// Commande d'un Mod depuis un menu, un bouton ou un raccourci.
    pub(super) fn run_contributed(&self, command: &str, args: Value) {
        self.run_mod_command(command, args, |w, r| {
            if let Err(e) = r {
                w.status.set_message(&e);
                w.panel.log(&e);
            }
        });
    }

    /// `menus` : emplacements et entrées vérifiés par le Core.
    pub(super) fn on_menus(self: &Rc<Self>, e: &Value) {
        *self.ui_menus.borrow_mut() = e.get("menus").cloned().unwrap_or(Value::Null);
        self.refresh_mod_toolbar();
        self.refresh_view_titles();
    }

    /// `views` : vues des Mods (balisage `.nuiv` compris).
    pub(super) fn on_views(self: &Rc<Self>, e: &Value) {
        let views = e.get("views").and_then(Value::as_array).cloned().unwrap_or_default();
        *self.ui_views.borrow_mut() = views.clone();
        for err in self.sidebar.set_views(&views).into_iter().chain(self.aside.set_views(&views)) {
            self.panel.log(&format!("Vue de Mod illisible : {err}"));
        }
        self.refresh_view_titles();
    }

    /// `viewSet` : propriétés des widgets d'une vue `.nuiv` (barre latérale
    /// ou onglet).
    pub(super) fn on_view_set(&self, e: &Value) {
        let view = str_of(e, "view");
        let values = e.get("values").unwrap_or(&Value::Null);
        if let Some(tab) = self.view_tabs.borrow().get(&view) {
            tab.view.set_values(values);
            return;
        }
        if !self.sidebar.set_view_values(&view, values) && !self.aside.set_view_values(&view, values) {
            self.panel.log(&format!("view/set : vue inconnue « {view} »"));
        }
    }

    /// `viewOpen` : vue `location: editor` dans un onglet (créé au premier
    /// appel), vue de la barre latérale montrée.
    pub(super) fn on_view_open(self: &Rc<Self>, e: &Value) {
        let id = str_of(e, "view");
        let Some(v) = self.ui_views.borrow().iter().find(|v| str_of(v, "id") == id).cloned() else { return };
        if self.aside.has(&id) {
            self.show_aside(&id);
            return;
        }
        if v.get("location").and_then(Value::as_str).unwrap_or("sidebar") != "editor" {
            self.sidebar.show_container(v.get("container").and_then(Value::as_str).unwrap_or("scm"));
            return;
        }
        let title = Some(str_of(e, "title")).filter(|t| !t.is_empty()).unwrap_or_else(|| str_of(&v, "title"));
        // Chemin relatif : jamais celui d'un fichier (toujours absolus).
        let key = std::path::PathBuf::from(&title);
        if self.editors.show_if_open(&key) {
            return;
        }
        let tab = match ViewTab::new(&id, &v) {
            Ok(t) => t,
            Err(err) => return self.show_error(&format!("Vue « {title} » illisible"), &err),
        };
        let me = Rc::downgrade(self);
        tab.view.action.connect(move |a: &mod_views::ViewAction| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": "viewAction", "view": a.view, "item": a.item, "action": a.action, "value": a.value}));
            }
        });
        self.view_tabs.borrow_mut().insert(id.clone(), tab.clone());
        self.view_tab_paths.borrow_mut().insert(key.clone(), id.clone());
        self.editors.open_custom(&key, tab, StandardIcon::Page);
        self.post_to_mods(json!({"type": "viewOpened", "view": id}));
    }

    /// `projectLayout` : organisation des projets réunie par le Core.
    pub(super) fn on_project_layout(&self, e: &Value) {
        let layout = crate::workspace::ProjectLayout::from_json(e.get("layout").unwrap_or(&Value::Null));
        let on = !layout.module_markers.is_empty() || !layout.source_roots.is_empty();
        if crate::workspace::set_project_layout(layout) {
            self.sidebar.set_layout_available(on);
        }
    }

    /// Onglet d'une vue fermé.
    pub(super) fn on_view_tab_closed(&self, path: &Path) {
        if let Some(id) = self.view_tab_paths.borrow_mut().remove(path) {
            self.view_tabs.borrow_mut().remove(&id);
        }
    }

    /// `context` : clés changées dans le Core (null : retirée).
    pub(super) fn on_context(self: &Rc<Self>, e: &Value) {
        {
            let mut ctx = self.core_context.borrow_mut();
            for (k, v) in e.get("values").and_then(Value::as_object).into_iter().flatten() {
                if v.is_null() {
                    ctx.remove(k);
                } else {
                    ctx.insert(k.clone(), v.clone());
                }
            }
        }
        self.refresh_mod_toolbar();
        self.refresh_view_titles();
    }

    /// `commands` : registre du Core (disponibilité, raccourcis).
    pub(super) fn on_commands(self: &Rc<Self>, e: &Value) {
        let mut map = std::collections::HashMap::new();
        for c in e.get("commands").and_then(Value::as_array).into_iter().flatten() {
            map.insert(str_of(c, "id"), c.clone());
        }
        let changed = *self.command_meta.borrow() != map;
        *self.command_meta.borrow_mut() = map;
        if changed {
            let mods = self.last_mods.borrow().clone();
            self.install_mod_commands(&mods);
            self.refresh_mod_toolbar();
            self.refresh_view_titles();
        }
    }

    /// Raccourci d'une commande de Mod pour cet OS (premier déclaré).
    pub(super) fn mod_shortcut(&self, command: &str) -> Option<(String, String)> {
        let meta = self.command_meta.borrow();
        let kb = meta.get(command)?.get("keybindings")?.as_array()?.first()?.clone();
        let key = if cfg!(target_os = "macos") { kb.get("mac").and_then(Value::as_str).unwrap_or_else(|| kb.get("key").and_then(Value::as_str).unwrap_or_default()) } else { kb.get("key").and_then(Value::as_str).unwrap_or_default() };
        (!key.is_empty()).then(|| (normalize_key(key), str_of(&kb, "when")))
    }

    /// Clés de l'interface transmises au Core (clauses enablement des Mods).
    fn publish_ui_context(&self) {
        let ctx = self.context_for(None, None, None);
        let mut values = Map::new();
        for k in ["editorLangId", "resourceExtname", "resourceFilename"] {
            values.insert(k.into(), ctx.get(k).cloned().unwrap_or(Value::Null));
        }
        let values = Value::Object(values);
        if *self.published_ui_context.borrow() == values {
            return;
        }
        *self.published_ui_context.borrow_mut() = values.clone();
        self.post_to_mods(json!({"type": "context", "values": values}));
    }

    /// Boutons des Mods dans la barre d'outils (emplacement « toolbar »).
    fn refresh_mod_toolbar(self: &Rc<Self>) {
        let entries = self.menu_entries("toolbar", &self.context_for(None, None, None));
        if *self.toolbar_entries.borrow() == entries {
            return;
        }
        self.mod_toolbar.clear();
        for (cmd, title, icon) in &entries {
            let b = match icon.as_deref().and_then(mod_views::icon) {
                Some(i) => PushButton::with_icon(i, ""),
                None => PushButton::new(title),
            };
            b.set_tool_tip(title);
            let me = Rc::downgrade(self);
            let cmd = cmd.clone();
            b.clicked().connect(move |_| {
                if let Some(me) = me.upgrade() {
                    me.run_contributed(&cmd, json!([]));
                }
            });
            self.mod_toolbar.add_widget(&b);
        }
        self.mod_toolbar.set_visible(!entries.is_empty());
        *self.toolbar_entries.borrow_mut() = entries;
    }

    /// Boutons du titre de chaque vue de Mod (emplacement « view/title »).
    pub(super) fn refresh_view_titles(&self) {
        for id in self.sidebar.mod_view_ids() {
            let entries = self.menu_entries("view/title", &self.context_for(None, None, Some(&id)));
            self.sidebar.set_view_title_actions(&id, &entries);
        }
        if let Some(id) = self.aside.current_id() {
            let entries = self.menu_entries("view/title", &self.context_for(None, None, Some(&id)));
            self.aside.set_view_title_actions(&id, &entries);
        }
    }

    /// Palette de commandes (Ctrl+Maj+P) : actions de l'IDE et commandes des
    /// Mods (emplacement « commandPalette » ou toute commande disponible).
    pub(super) fn show_command_palette(self: &Rc<Self>) {
        let entries = Rc::new(self.palette_entries());
        let dialog = nativeui::Dialog::new(&self.window, "Palette de commandes");
        let root = VBoxLayout::with_spacing(6);
        let filter = LineEdit::search();
        filter.set_placeholder_text("Tapez le nom d'une commande…");
        let list = ListWidget::new();
        list.set_compact(true);
        list.set_vexpand(true);
        list.set_minimum_size(520, 320);
        root.add_widget(&filter);
        root.add_widget(&list);
        dialog.set_content(&root);
        dialog.add_button("run", "Exécuter", ButtonRole::Default);
        dialog.add_button("cancel", nativeui::system::cancel_label(), ButtonRole::Cancel);
        dialog.set_width(560);
        // Lignes affichées : indices dans `entries`.
        let shown = Rc::new(std::cell::RefCell::new(Vec::<usize>::new()));
        let fill = {
            let (list, entries, shown) = (list.clone(), entries.clone(), shown.clone());
            move |q: &str| {
                let q = q.to_lowercase();
                let idx: Vec<usize> = (0..entries.len()).filter(|&i| q.is_empty() || entries[i].title.to_lowercase().contains(&q) || entries[i].category.to_lowercase().contains(&q)).take(300).collect();
                list.set_items(
                    idx.iter()
                        .map(|&i| ListItem {
                            title: entries[i].title.clone(),
                            subtitle: Some(match &entries[i].shortcut {
                                Some(s) => format!("{} · {s}", entries[i].category),
                                None => entries[i].category.clone(),
                            }),
                            icon: None,
                            indent: 0,
                            tint: None,
                        })
                        .collect(),
                );
                list.set_current_row(if idx.is_empty() { None } else { Some(0) });
                *shown.borrow_mut() = idx;
            }
        };
        fill("");
        let f2 = fill.clone();
        filter.text_changed().connect(move |q| f2(q));
        let run = {
            let (me, list, entries, shown, dialog) = (Rc::downgrade(self), list.clone(), entries.clone(), shown.clone(), dialog.clone());
            move || {
                let Some(me) = me.upgrade() else { return };
                let pick = list.current_row().and_then(|r| shown.borrow().get(r).copied()).or_else(|| shown.borrow().first().copied());
                dialog.close();
                if let Some(e) = pick.and_then(|i| entries.get(i)) {
                    match &e.target {
                        PaletteTarget::Action(id) => me.trigger_action(id),
                        PaletteTarget::Mod(cmd) => me.run_contributed(cmd, json!([])),
                    }
                }
            }
        };
        let r2 = run.clone();
        filter.return_pressed().connect(move |_| r2());
        let d2 = dialog.clone();
        dialog.response().connect(move |id| {
            if id == "run" {
                run();
            } else {
                d2.close();
            }
        });
        dialog.show();
        filter.grab_focus();
    }

    fn palette_entries(&self) -> Vec<PaletteEntry> {
        let mut out: Vec<PaletteEntry> = Vec::new();
        for (id, title, shortcut) in self.palette_titles.borrow().iter() {
            if id.starts_with("mod.") {
                continue; // commandes des Mods : ci-dessous, filtrées
            }
            out.push(PaletteEntry { title: title.clone(), category: "EuropaIDE".into(), shortcut: shortcut.as_deref().map(display_key), target: PaletteTarget::Action(id.clone()) });
        }
        let ctx = self.context_for(None, None, None);
        // Une commande listée dans « commandPalette » suit sa clause when ;
        // les autres commandes disponibles y sont aussi.
        let listed: std::collections::HashMap<String, (String, String)> = self
            .ui_menus
            .borrow()
            .get("commandPalette")
            .and_then(Value::as_array)
            .into_iter()
            .flatten()
            .map(|it| (str_of(it, "command"), (str_of(it, "title"), str_of(it, "when"))))
            .collect();
        let mut cmds: Vec<Value> = self.command_meta.borrow().values().cloned().collect();
        cmds.sort_by_key(|c| str_of(c, "title"));
        for c in &cmds {
            let id = str_of(c, "id");
            if c.get("enabled").and_then(Value::as_bool) == Some(false) {
                continue;
            }
            let mut title = str_of(c, "title");
            if let Some((t, when)) = listed.get(&id) {
                if !mods::when(when, &ctx) {
                    continue;
                }
                title = t.clone();
            }
            let category = str_of(c, "category");
            let mod_name = str_of(c, "mod");
            let category = if category.is_empty() { mod_name.rsplit('.').next().unwrap_or("Mods").to_string() } else { category };
            let shortcut = self.mod_shortcut(&id).map(|(k, _)| display_key(&k));
            out.push(PaletteEntry { title, category, shortcut, target: PaletteTarget::Mod(id) });
        }
        out
    }
}

struct PaletteEntry {
    title: String,
    category: String,
    shortcut: Option<String>,
    target: PaletteTarget,
}

enum PaletteTarget {
    Action(String),
    Mod(String),
}

/// Rôle d'un chemin dans l'organisation des projets des Mods : `module`
/// (dossier de module), `sources`, `tests`, `resources`, `testResources`
/// (racine ou dossier dessous), sinon vide.
pub(super) fn resource_role(path: &Path) -> &'static str {
    use crate::workspace::{folder_role, FolderRole};
    if path.is_dir() && folder_role(path) == FolderRole::Module {
        return "module";
    }
    for p in path.ancestors().take(24) {
        match folder_role(p) {
            FolderRole::Sources => return "sources",
            FolderRole::Tests => return "tests",
            FolderRole::Resources => return "resources",
            FolderRole::TestResources => return "testResources",
            FolderRole::Module => return "",
            _ => {}
        }
    }
    ""
}

/// Raccourci affiché : touche principale de l'OS.
fn display_key(k: &str) -> String {
    k.replace("Primary", if cfg!(target_os = "macos") { "⌘" } else { "Ctrl" })
}

fn str_of(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

/// « ctrl+shift+g » (manifestes, façon VS Code) -> « Primary+Shift+G »
/// (raccourcis NativeUI) ; ctrl et cmd deviennent Primary (Ctrl, ou ⌘ sur macOS).
pub(super) fn normalize_key(key: &str) -> String {
    key.split('+')
        .map(|p| match p.trim().to_lowercase().as_str() {
            "ctrl" | "cmd" | "meta" | "primary" => "Primary".to_string(),
            "shift" => "Shift".to_string(),
            "alt" | "option" => "Alt".to_string(),
            k if k.len() == 1 => k.to_uppercase(),
            k if k.starts_with('f') && k[1..].parse::<u8>().is_ok() => k.to_uppercase(),
            k => {
                let mut c = k.chars();
                c.next().map(|f| f.to_uppercase().collect::<String>() + c.as_str()).unwrap_or_default()
            }
        })
        .collect::<Vec<_>>()
        .join("+")
}

#[cfg(test)]
mod tests {
    use super::normalize_key;

    #[test]
    fn keys_from_manifests_use_nativeui_names() {
        assert_eq!(normalize_key("ctrl+shift+g"), "Primary+Shift+G");
        assert_eq!(normalize_key("cmd+alt+f12"), "Primary+Alt+F12");
        assert_eq!(normalize_key("shift+enter"), "Shift+Enter");
    }
}

/// Vue `.nuiv` d'un Mod dans un onglet d'éditeur (`location: editor`).
pub(super) struct ViewTab {
    root: VBoxLayout,
    pub view: Rc<mod_views::ModView>,
}

impl ViewTab {
    fn new(id: &str, v: &Value) -> Result<Rc<Self>, String> {
        let markup = str_of(v, "markupPath");
        if markup.is_empty() {
            return Err("la vue n'a pas de balisage .nuiv (markup)".into());
        }
        let view = mod_views::ModView::new(id);
        let style = str_of(v, "stylePath");
        let style = (!style.is_empty()).then(|| std::path::PathBuf::from(style));
        view.load_markup(Path::new(&markup), style.as_deref(), &str_of(v, "mod"))?;
        let root = VBoxLayout::with_spacing(0);
        root.set_hexpand(true);
        root.set_vexpand(true);
        root.add_widget(&view.root);
        Ok(Rc::new(Self { root, view }))
    }
}

impl super::editors::CustomDoc for ViewTab {
    fn widget(&self) -> &VBoxLayout {
        &self.root
    }

    fn is_modified(&self) -> bool {
        false
    }

    fn save(&self, _: &Path) -> Result<(), String> {
        Ok(())
    }
}
