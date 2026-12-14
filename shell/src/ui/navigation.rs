//! Navigation et refactorisation par les serveurs de langage : aller à la
//! définition, références, symboles du fichier, renommer, actions rapides,
//! organiser les imports, documentation au survol, et application des
//! `WorkspaceEdit` (venant d'une réponse ou demandés par un serveur).

use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::system::{self, DialogInput};
use serde_json::{json, Value};

use super::code_editor::CodeEditor;
use super::language::lsp_pos;
use super::panel::ResultItem;
use super::Workbench;
use crate::core_ffi::Pos;
use crate::lsp::{self, EditOp};
use crate::workspace;

/// Liste de choix ouverte dans un éditeur (actions rapides, menu Générer).
#[derive(Default)]
pub struct NavState {
    choices: Option<(PathBuf, Vec<Value>)>,
    pub(super) generate: Option<super::generate::GenPick>,
    /// Menu de l'icône ▶ ouvert pour ce fichier.
    pub(super) run_menu: Option<PathBuf>,
}

impl Workbench {
    pub(super) fn wire_navigation(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.editors.definition_requested.connect(move |(p, pos)| {
            if let Some(me) = me.upgrade() {
                me.definition_at(p, *pos);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.run_requested.connect(move |(p, line)| {
            if let Some(me) = me.upgrade() {
                me.run_menu(p, *line);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.choice_made.connect(move |(p, i)| {
            if let Some(me) = me.upgrade() {
                me.on_choice(p, *i);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.context_command.connect(move |id| {
            if let Some(me) = me.upgrade() {
                match id.strip_prefix("mod:") {
                    // Commande d'un Mod : le document visé en argument.
                    Some(cmd) => {
                        let path = me.editors.current_path().map(|p| p.to_string_lossy().into_owned()).unwrap_or_default();
                        me.run_contributed(cmd, serde_json::json!([path]));
                    }
                    None => me.trigger_action(id),
                }
            }
        });
        let me = Rc::downgrade(self);
        self.panel.result_activated.connect(move |(p, line, character)| {
            if let Some(me) = me.upgrade() {
                me.goto_lsp(p, *line, *character);
            }
        });
    }

    /// Document et éditeur courants.
    fn current_doc(&self) -> Option<(PathBuf, Rc<CodeEditor>)> {
        Some((self.editors.current_path()?, self.editors.current_editor()?))
    }

    fn position_params(e: &CodeEditor, pos: Pos) -> Value {
        let line = e.line_text(pos.line).unwrap_or_default();
        json!({"position": lsp::from_pos(pos, &line)})
    }

    /// Ouvre `path` et place le curseur (position LSP).
    pub(super) fn goto_lsp(&self, path: &Path, line: usize, character: usize) {
        self.open(path);
        if let Some(e) = self.editors.editor_for(path) {
            e.goto(lsp_pos(&e, line, character));
            e.focus();
        }
    }

    // ── Définition ──

    pub fn go_to_definition(&self) {
        if let Some((p, e)) = self.current_doc() {
            self.definition_at(&p, e.cursor_pos());
        }
    }

    fn definition_at(&self, path: &Path, pos: Pos) {
        let Some(e) = self.editors.editor_for(path) else { return };
        let from = path.to_path_buf();
        self.lsp_request(path, "textDocument/definition", Self::position_params(&e, pos), move |wb, r| match r {
            Err(err) => wb.status.set_message(&format!("Définition introuvable : {err}")),
            Ok(v) => match lsp::parse_locations(&v).into_iter().next() {
                None => wb.status.set_message("Aucune définition trouvée."),
                Some(l) => wb.open_location(&from, &l.uri, l.line, l.character),
            },
        });
    }

    /// Ouvre un emplacement LSP. Les classes compilées (`jdt://…`) sont
    /// décompilées ou lues depuis leur source par le serveur, puis ouvertes
    /// depuis un fichier temporaire.
    pub(super) fn open_location(&self, from: &Path, uri: &str, line: usize, character: usize) {
        if let Some(p) = lsp::uri_to_path(uri) {
            self.goto_lsp(&p, line, character);
            return;
        }
        if !uri.starts_with("jdt:") {
            self.status.set_message(&format!("Emplacement non pris en charge : {uri}"));
            return;
        }
        let name = class_file_name(uri);
        let target = json!({"path": from.to_string_lossy(), "document": false});
        let uri = uri.to_string();
        self.lsp_request_with(target, "java/classFileContents", json!({"uri": uri}), move |wb, r| {
            let text = match r {
                Ok(Value::String(s)) if !s.is_empty() => s,
                Ok(_) => return wb.status.set_message("Source de la classe indisponible."),
                Err(e) => return wb.status.set_message(&format!("Source de la classe indisponible : {e}")),
            };
            let dir = std::env::temp_dir().join("europaide-sources").join(format!("{:016x}", fnv(&uri)));
            let file = dir.join(&name);
            if let Err(e) = std::fs::create_dir_all(&dir).and_then(|_| std::fs::write(&file, text)) {
                return wb.status.set_message(&format!("Impossible d'écrire {} : {e}", file.display()));
            }
            wb.goto_lsp(&file, line, character);
            wb.status.set_message(&format!("{name} (lecture seule : source d'une bibliothèque)"));
        });
    }

    // ── Références et symboles ──

    pub fn find_references(&self) {
        let Some((path, e)) = self.current_doc() else { return };
        let mut params = Self::position_params(&e, e.cursor_pos());
        params["context"] = json!({"includeDeclaration": true});
        let word = e.word_at_cursor();
        self.lsp_request(&path, "textDocument/references", params, move |wb, r| {
            let locs = match r {
                Ok(v) => lsp::parse_locations(&v),
                Err(err) => return wb.status.set_message(&format!("Références : {err}")),
            };
            let items: Vec<ResultItem> = locs
                .iter()
                .filter_map(|l| {
                    let p = lsp::uri_to_path(&l.uri)?;
                    let text = line_of(wb, &p, l.line);
                    Some(ResultItem { path: p, line: l.line, character: l.character, title: text.trim().to_string(), detail: String::new() })
                })
                .collect();
            wb.panel.set_results(&format!("{} référence(s) à « {word} »", items.len()), &items, &wb.sidebar.root());
        });
    }

    pub fn document_symbols(&self) {
        let Some((path, _)) = self.current_doc() else { return };
        let p = path.clone();
        self.lsp_request(&path, "textDocument/documentSymbol", json!({}), move |wb, r| {
            let v = match r {
                Ok(v) => v,
                Err(err) => return wb.status.set_message(&format!("Symboles : {err}")),
            };
            let mut items = Vec::new();
            collect_symbols(&v, &p, 0, &mut items);
            let name = p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            wb.panel.set_results(&format!("Symboles de {name}"), &items, &wb.sidebar.root());
        });
    }

    // ── Documentation ──

    pub fn show_hover(&self) {
        let Some((path, e)) = self.current_doc() else { return };
        self.lsp_request(&path, "textDocument/hover", Self::position_params(&e, e.cursor_pos()), |wb, r| {
            let text = r.ok().map(|v| lsp::hover_text(&v)).unwrap_or_default();
            if text.is_empty() {
                return wb.status.set_message("Pas de documentation ici.");
            }
            wb.status.set_message(text.lines().next().unwrap_or_default());
            wb.panel.log(&text);
            wb.panel.show_output();
        });
    }

    // ── Renommer ──

    pub fn rename_symbol(self: &Rc<Self>) {
        let Some((path, e)) = self.current_doc() else { return };
        let word = e.word_at_cursor();
        if word.is_empty() {
            return self.status.set_message("Placez le curseur sur un symbole à renommer.");
        }
        let pos = e.cursor_pos();
        let me = Rc::downgrade(self);
        let len = word.chars().count();
        let input = DialogInput { text: word.clone(), placeholder: String::new(), selection: Some((0, len)) };
        system::ask_text(Some(&self.window), &format!("Renommer « {word} »"), "Toutes les références du projet seront modifiées.", "Renommer", input, move |new| {
            let (Some(me), Some(new)) = (me.upgrade(), new) else { return };
            let new = new.trim().to_string();
            if new.is_empty() || new == word {
                return;
            }
            let Some(e) = me.editors.editor_for(&path) else { return };
            let mut params = Self::position_params(&e, pos);
            params["newName"] = json!(new);
            me.lsp_request(&path, "textDocument/rename", params, move |wb, r| match r {
                Err(err) => wb.show_error("Renommage impossible", &err),
                Ok(Value::Null) => wb.status.set_message("Rien à renommer ici."),
                Ok(edit) => {
                    let n = wb.apply_workspace_edit(&edit);
                    wb.status.set_message(&format!("« {word} » renommé en « {new} » ({n} fichier(s))"));
                }
            });
        });
    }

    // ── Actions rapides ──

    pub fn quick_fix(&self) {
        let Some((path, e)) = self.current_doc() else { return };
        let (a, b) = e.selection();
        let la = e.line_text(a.line).unwrap_or_default();
        let lb = e.line_text(b.line).unwrap_or_default();
        let diagnostics = self.raw_diagnostics_at(&path, a.line, b.line);
        let params = json!({
            "range": {"start": lsp::from_pos(a, &la), "end": lsp::from_pos(b, &lb)},
            "context": {"diagnostics": diagnostics, "triggerKind": 1},
        });
        let p = path.clone();
        self.lsp_request(&path, "textDocument/codeAction", params, move |wb, r| {
            let actions: Vec<Value> = match r {
                Ok(Value::Array(a)) => a.into_iter().filter(|x| x.get("disabled").is_none()).collect(),
                Ok(_) => Vec::new(),
                Err(err) => return wb.status.set_message(&format!("Actions rapides : {err}")),
            };
            if actions.is_empty() {
                return wb.status.set_message("Aucune action rapide ici.");
            }
            let Some(e) = wb.editors.editor_for(&p) else { return };
            // Correctifs d'abord, puis refactorisations et actions de source.
            let mut actions = actions;
            actions.sort_by_key(|a| (!a.get("isPreferred").and_then(Value::as_bool).unwrap_or(false), action_rank(a)));
            let labels = actions.iter().map(|a| (str_of(a, "title"), kind_label(a))).collect();
            wb.nav.borrow_mut().run_menu = None;
            wb.nav.borrow_mut().choices = Some((p.clone(), actions));
            e.show_choices(labels);
        });
    }

    /// Icône ▶ : « Exécuter » ou « Déboguer » le point d'entrée du fichier.
    fn run_menu(&self, path: &Path, line: usize) {
        let Some(e) = self.editors.editor_for(path) else { return };
        self.editors.open(path);
        e.goto(Pos::new(line, 0));
        let name = path.file_stem().unwrap_or_default().to_string_lossy().to_string();
        {
            let mut nav = self.nav.borrow_mut();
            nav.choices = None;
            nav.generate = None;
            nav.run_menu = Some(path.to_path_buf());
        }
        e.show_choices(vec![
            (format!("Exécuter « {name} »"), "Ctrl+F5".into()),
            (format!("Déboguer « {name} »"), "F5".into()),
        ]);
    }

    fn on_choice(&self, path: &Path, i: usize) {
        if let Some(p) = self.nav.borrow_mut().run_menu.take() {
            if p == path {
                // Lancer depuis ▶ en fait le fichier de F5 (comme IntelliJ).
                self.set_run_target(Some(p.clone()));
                self.debug_start_file(i == 0, Some(p));
            }
            return;
        }
        if self.on_generate_choice(path, i) {
            return;
        }
        let Some((p, actions)) = self.nav.borrow_mut().choices.take() else { return };
        if p != path {
            return;
        }
        if let Some(a) = actions.into_iter().nth(i) {
            self.run_code_action(path, a, true);
        }
    }

    /// Organise les imports du document courant (Maj+Alt+O).
    pub fn organize_imports(&self) {
        let Some((path, e)) = self.current_doc() else { return };
        let last = e.line_count().saturating_sub(1);
        let lt = e.line_text(last).unwrap_or_default();
        let params = json!({
            "range": {"start": {"line": 0, "character": 0}, "end": lsp::from_pos(Pos::new(last, lt.len()), &lt)},
            "context": {"diagnostics": [], "only": ["source.organizeImports"], "triggerKind": 1},
        });
        let p = path.clone();
        self.lsp_request(&path, "textDocument/codeAction", params, move |wb, r| {
            let first = match r {
                Ok(Value::Array(a)) => a.into_iter().next(),
                _ => None,
            };
            match first {
                Some(a) => wb.run_code_action(&p, a, true),
                None => wb.status.set_message("Le serveur de langage ne sait pas organiser les imports de ce fichier."),
            }
        });
    }

    /// Exécute une action (`CodeAction` ou `Command`) ; une action sans
    /// modification est d'abord complétée par `codeAction/resolve`.
    fn run_code_action(&self, path: &Path, a: Value, may_resolve: bool) {
        if a.get("command").and_then(Value::as_str).is_some() {
            return self.execute_command(path, &a);
        }
        let edit = a.get("edit").filter(|e| !e.is_null());
        let command = a.get("command").filter(|c| c.is_object());
        if edit.is_none() && command.is_none() {
            if !may_resolve {
                return self.status.set_message("Action sans effet.");
            }
            let p = path.to_path_buf();
            let target = json!({"path": path.to_string_lossy(), "document": false});
            return self.lsp_request_with(target, "codeAction/resolve", a, move |wb, r| match r {
                Ok(v) => wb.run_code_action(&p, v, false),
                Err(e) => wb.status.set_message(&format!("Action impossible : {e}")),
            });
        }
        if let Some(edit) = edit {
            let n = self.apply_workspace_edit(edit);
            self.status.set_message(&format!("{} ({n} fichier(s))", str_of(&a, "title")));
        }
        if let Some(c) = command {
            self.execute_command(path, c);
        }
    }

    /// Commande LSP : celles que le client doit appliquer lui-même, sinon
    /// `workspace/executeCommand` (le serveur renvoie ses modifications par
    /// `workspace/applyEdit`).
    fn execute_command(&self, path: &Path, c: &Value) {
        let name = str_of(c, "command");
        let args = c.get("arguments").cloned().unwrap_or(json!([]));
        if name == "java.apply.workspaceEdit" {
            if let Some(edit) = args.get(0) {
                self.apply_workspace_edit(edit);
            }
            return;
        }
        let target = json!({"path": path.to_string_lossy(), "document": false});
        self.lsp_request_with(target, "workspace/executeCommand", json!({"command": name, "arguments": args}), move |wb, r| {
            if let Err(e) = r {
                wb.status.set_message(&format!("Commande {name} : {e}"));
            }
        });
    }

    // ── WorkspaceEdit ──

    /// Applique un `WorkspaceEdit` : documents ouverts modifiés dans leur
    /// éditeur (annulable, à enregistrer), autres fichiers écrits sur le
    /// disque ; créations, renommages et suppressions de fichiers. Renvoie le
    /// nombre de fichiers touchés.
    pub(super) fn apply_workspace_edit(&self, edit: &Value) -> usize {
        let mut touched = 0;
        let mut tree_changed = false;
        for op in lsp::parse_workspace_edit(edit) {
            match op {
                EditOp::Text { uri, edits } => {
                    let Some(p) = lsp::uri_to_path(&uri) else { continue };
                    if edits.is_empty() {
                        continue;
                    }
                    touched += 1;
                    if let Some(e) = self.editors.editor_for(&p) {
                        let edits = edits.into_iter().map(|t| (lsp_pos(&e, t.start.0, t.start.1), lsp_pos(&e, t.end.0, t.end.1), t.text)).collect();
                        e.apply_edits(edits);
                        continue;
                    }
                    let result = workspace::read_text(&p).and_then(|t| workspace::write_text(&p, &lsp::apply_text_edits(&t, &edits)));
                    if let Err(err) = result {
                        self.panel.log(&format!("Modification de {} impossible : {err}", p.display()));
                    }
                }
                EditOp::Create { uri, overwrite } => {
                    let Some(p) = lsp::uri_to_path(&uri) else { continue };
                    if p.exists() && !overwrite {
                        continue;
                    }
                    let r = p.parent().map_or(Ok(()), std::fs::create_dir_all).and_then(|_| std::fs::write(&p, ""));
                    if let Err(err) = r {
                        self.panel.log(&format!("Création de {} impossible : {err}", p.display()));
                    }
                    touched += 1;
                    tree_changed = true;
                }
                EditOp::Rename { old_uri, new_uri } => {
                    let (Some(from), Some(to)) = (lsp::uri_to_path(&old_uri), lsp::uri_to_path(&new_uri)) else { continue };
                    if let Some(parent) = to.parent() {
                        let _ = std::fs::create_dir_all(parent);
                    }
                    match workspace::rename(&from, &to) {
                        Ok(()) => {
                            self.sidebar.renamed(&from, &to);
                            self.editors.path_renamed(&from, &to);
                            touched += 1;
                        }
                        Err(err) => self.panel.log(&format!("Renommage de {} impossible : {err}", from.display())),
                    }
                }
                EditOp::Delete { uri } => {
                    let Some(p) = lsp::uri_to_path(&uri) else { continue };
                    let r = if p.is_dir() { std::fs::remove_dir_all(&p) } else { std::fs::remove_file(&p) };
                    match r {
                        Ok(()) => {
                            self.editors.path_deleted(&p);
                            self.sidebar.removed(&p);
                            touched += 1;
                        }
                        Err(err) => self.panel.log(&format!("Suppression de {} impossible : {err}", p.display())),
                    }
                }
            }
        }
        if tree_changed {
            self.sidebar.refresh_tree();
        }
        self.refresh_status();
        touched
    }

    /// `applyEdit` : modification demandée par un serveur de langage.
    pub(super) fn on_apply_edit(&self, e: &Value) {
        let n = self.apply_workspace_edit(e.get("edit").unwrap_or(&Value::Null));
        let label = str_of(e, "label");
        if n > 0 {
            self.status.set_message(&if label.is_empty() { format!("{n} fichier(s) modifié(s)") } else { format!("{label} ({n} fichier(s))") });
        }
    }
}

fn str_of(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

/// Ordre d'affichage des actions : correctifs, refactorisations, source.
fn action_rank(a: &Value) -> u8 {
    let kind = a.get("kind").and_then(Value::as_str).unwrap_or_default();
    if kind.starts_with("quickfix") {
        0
    } else if kind.starts_with("refactor") {
        1
    } else if kind.starts_with("source") {
        2
    } else {
        3
    }
}

fn kind_label(a: &Value) -> String {
    match action_rank(a) {
        0 => "correctif",
        1 => "refactorisation",
        2 => "source",
        _ => "",
    }
    .to_string()
}

/// Texte d'une ligne : depuis l'éditeur ouvert, sinon depuis le disque.
fn line_of(wb: &Workbench, p: &Path, line: usize) -> String {
    if let Some(e) = wb.editors.editor_for(p) {
        return e.line_text(line).unwrap_or_default();
    }
    std::fs::read_to_string(p).ok().and_then(|t| t.lines().nth(line).map(str::to_string)).unwrap_or_default()
}

/// Nom de fichier d'une classe `jdt://contents/…/java.util/List.class?…`.
fn class_file_name(uri: &str) -> String {
    let before = uri.split(['?', '#']).next().unwrap_or(uri);
    let last = before.rsplit('/').next().unwrap_or("Classe.class");
    let stem = last.strip_suffix(".class").unwrap_or(last);
    // Classe interne : le fichier de la classe englobante.
    let stem = stem.split('$').next().unwrap_or(stem);
    format!("{}.java", if stem.is_empty() { "Classe" } else { stem })
}

fn fnv(s: &str) -> u64 {
    s.bytes().fold(0xcbf29ce484222325u64, |h, b| (h ^ b as u64).wrapping_mul(0x100000001b3))
}

/// `DocumentSymbol[]` (arborescent) ou `SymbolInformation[]`.
pub(super) fn collect_symbols(v: &Value, path: &Path, depth: usize, out: &mut Vec<ResultItem>) {
    for s in v.as_array().into_iter().flatten() {
        let name = str_of(s, "name");
        let range = s.get("selectionRange").or_else(|| s.pointer("/location/range")).or_else(|| s.get("range"));
        let n = |p: &str| range.and_then(|r| r.pointer(p)).and_then(Value::as_u64).unwrap_or(0) as usize;
        let kind = symbol_kind(s.get("kind").and_then(Value::as_u64).unwrap_or(0));
        let detail = [kind.to_string(), str_of(s, "detail"), str_of(s, "containerName")].into_iter().filter(|x| !x.is_empty()).collect::<Vec<_>>().join(" · ");
        out.push(ResultItem { path: path.to_path_buf(), line: n("/start/line"), character: n("/start/character"), title: format!("{}{name}", "    ".repeat(depth)), detail });
        if let Some(children) = s.get("children") {
            collect_symbols(children, path, depth + 1, out);
        }
    }
}

fn symbol_kind(k: u64) -> &'static str {
    match k {
        1 => "fichier",
        2 => "module",
        3 => "espace de noms",
        4 => "paquet",
        5 => "classe",
        6 => "méthode",
        7 => "propriété",
        8 => "champ",
        9 => "constructeur",
        10 => "énumération",
        11 => "interface",
        12 => "fonction",
        13 => "variable",
        14 => "constante",
        22 => "valeur d'énumération",
        23 => "structure",
        26 => "paramètre de type",
        _ => "",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn jdt_class_names() {
        assert_eq!(class_file_name("jdt://contents/java.base/java.util/List.class?=x/y"), "List.java");
        assert_eq!(class_file_name("jdt://contents/a.jar/p/Outer$Inner.class"), "Outer.java");
    }

    #[test]
    fn symbols_tree_and_flat() {
        let tree = json!([{"name": "Main", "kind": 5, "range": {}, "selectionRange": {"start": {"line": 2, "character": 13}},
            "children": [{"name": "main(String[])", "kind": 6, "selectionRange": {"start": {"line": 3, "character": 23}}}]}]);
        let mut out = Vec::new();
        collect_symbols(&tree, Path::new("/a/Main.java"), 0, &mut out);
        assert_eq!(out.len(), 2);
        assert_eq!(out[1].title, "    main(String[])");
        assert_eq!(out[1].line, 3);
        assert_eq!(out[0].detail, "classe");
        let flat = json!([{"name": "x", "kind": 13, "containerName": "f", "location": {"uri": "file:///a", "range": {"start": {"line": 7, "character": 1}}}}]);
        let mut out = Vec::new();
        collect_symbols(&flat, Path::new("/a"), 0, &mut out);
        assert_eq!((out[0].line, out[0].detail.as_str()), (7, "variable · f"));
    }

    #[test]
    fn actions_are_ranked() {
        assert!(action_rank(&json!({"kind": "quickfix"})) < action_rank(&json!({"kind": "source.organizeImports"})));
        assert_eq!(kind_label(&json!({"kind": "refactor.extract"})), "refactorisation");
    }
}
