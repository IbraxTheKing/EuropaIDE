//! Assistant d'IA dans l'éditeur (Mod Intelligence).
//!
//! - Complétion en ligne : après une courte pause de frappe, la suite
//!   proposée par le modèle s'affiche en gris au curseur (Tab pour
//!   accepter, Ctrl+→ un mot, Échap pour l'écarter). Une seule demande à la
//!   fois ; le Mod abandonne celle qui est dépassée.
//! - Menu contextuel : commenter la fonction ou tout le fichier (le modèle
//!   rédige, l'insertion ne touche jamais au code), expliquer, discuter.
//!
//! Le Mod publie l'élément de barre d'état `intelligence.model` quand un
//! modèle est prêt : c'est ce qui active ces fonctions.

use std::path::{Path, PathBuf};
use std::rc::Rc;

use serde_json::{json, Value};

use super::Workbench;
use crate::codedoc;
use crate::core_ffi::Pos;
use crate::ui::editors::AiMenu;

/// Contexte envoyé au modèle autour du curseur.
const PREFIX_LINES: usize = 120;
const PREFIX_BYTES: usize = 6000;
const SUFFIX_LINES: usize = 40;
const SUFFIX_BYTES: usize = 2000;

#[derive(Default)]
pub(super) struct AiState {
    /// Une demande de complétion attend sa réponse.
    inline_busy: bool,
    /// Nouvelle pause de frappe pendant l'attente : redemander ensuite.
    inline_again: Option<PathBuf>,
    /// Commentaires du fichier en cours de rédaction (« Commenter le fichier »).
    documenting: bool,
    /// État du modèle déjà demandé au Mod (qui démarre à cette demande).
    probed: bool,
}

/// Dossier des composants téléchargés par les Mods (même règle que le Core).
fn components_dir() -> Option<PathBuf> {
    if cfg!(windows) {
        std::env::var_os("LOCALAPPDATA").map(|d| PathBuf::from(d).join("EuropaIDE").join("components"))
    } else if cfg!(target_os = "macos") {
        std::env::var_os("HOME").map(|h| PathBuf::from(h).join("Library/Application Support/EuropaIDE/components"))
    } else {
        std::env::var_os("XDG_DATA_HOME")
            .filter(|x| !x.is_empty())
            .map(|x| PathBuf::from(x).join("europaide"))
            .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".local/share/europaide")))
            .map(|d| d.join("components"))
    }
}

/// Un modèle est installé ou réglé : le Mod Intelligence vaut d'être démarré
/// (sinon il ne démarre qu'à l'ouverture de sa vue).
pub(super) fn ai_configured(settings: &Value) -> bool {
    let s = settings.get("com.europaide.intelligence");
    let set = |k: &str| s.and_then(|s| s.pointer(k)).and_then(Value::as_str).is_some_and(|v| !v.is_empty());
    set("/endpoint") || set("/server/model") || components_dir().is_some_and(|d| d.join("intelligence").join("state.json").is_file())
}

/// Coupe `s` à au plus `max` octets, côté gauche (garde la fin) ou droit.
fn clip(s: &str, max: usize, keep_end: bool) -> &str {
    if s.len() <= max {
        return s;
    }
    if keep_end {
        let mut i = s.len() - max;
        while !s.is_char_boundary(i) {
            i += 1;
        }
        &s[i..]
    } else {
        let mut i = max;
        while !s.is_char_boundary(i) {
            i -= 1;
        }
        &s[..i]
    }
}

/// Préfixe et suffixe autour de `pos`, et la fin de la ligne courante.
pub(super) fn fim_context(text: &str, pos: Pos) -> (String, String, String) {
    let lines: Vec<&str> = text.split('\n').collect();
    let line = lines.get(pos.line).copied().unwrap_or_default();
    let col = pos.column.min(line.len());
    let from = pos.line.saturating_sub(PREFIX_LINES);
    let mut prefix = lines[from..pos.line.min(lines.len())].join("\n");
    if pos.line > from {
        prefix.push('\n');
    }
    prefix.push_str(&line[..col]);
    let mut suffix = line[col..].to_string();
    for l in lines.iter().skip(pos.line + 1).take(SUFFIX_LINES) {
        suffix.push('\n');
        suffix.push_str(l);
    }
    (clip(&prefix, PREFIX_BYTES, true).to_string(), clip(&suffix, SUFFIX_BYTES, false).to_string(), line[col..].to_string())
}

impl Workbench {
    pub(super) fn wire_assistant(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.editors.inline_requested.connect(move |p| {
            if let Some(me) = me.upgrade() {
                me.request_inline(p);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.opened.connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.probe_ai();
            }
        });
        let w = Rc::downgrade(self);
        let act = move |id: &str, title: &str, f: fn(&Rc<Workbench>)| {
            let w = w.clone();
            if let Some(me) = w.upgrade() {
                me.action(id, title, None, move |_| {
                    if let Some(me) = w.upgrade() {
                        f(&me);
                    }
                });
            }
        };
        act("ai.document_function", "Commenter la fonction (IA)", |w| w.document_function());
        act("ai.document_file", "Commenter tout le fichier (IA)", |w| w.document_file());
        act("ai.explain", "Expliquer le code (IA)", |w| w.discuss_code(false, Some("Explique ce code simplement : ce qu'il fait, comment, et les points d'attention.")));
        act("ai.discuss", "Discuter du code (IA)", |w| w.discuss_code(false, None));
        act("ai.discuss_file", "Discuter du fichier (IA)", |w| w.discuss_code(true, None));
        act("ai.chat", "Assistant IA", |w| w.show_assistant());
    }

    /// Élément de barre d'état du Mod Intelligence : modèle prêt ou non.
    pub(super) fn on_ai_status(&self, e: &Value) {
        let ready = !e.get("text").and_then(Value::as_str).unwrap_or_default().is_empty();
        let inline = ready && e.get("inline").and_then(Value::as_bool).unwrap_or(true);
        self.editors.set_ai(AiMenu { menu: ready, inline });
    }

    /// Premier fichier ouvert avec un modèle installé : démarre le Mod et
    /// active la complétion selon sa réponse.
    fn probe_ai(&self) {
        if self.ai.borrow().probed || !ai_configured(&crate::mods::load_settings(&self.sidebar.root())) {
            return;
        }
        self.ai.borrow_mut().probed = true;
        self.run_mod_command("intelligence.status", json!([]), |w, r| {
            if let Ok(v) = r {
                let ready = v.get("ready").and_then(Value::as_bool).unwrap_or(false);
                let inline = ready && v.get("inline").and_then(Value::as_bool).unwrap_or(false);
                w.editors.set_ai(AiMenu { menu: ready, inline });
            }
        });
    }

    pub(super) fn show_assistant(&self) {
        if !self.sidebar.is_visible() {
            self.toggle_sidebar();
        }
        self.sidebar.show_container("intelligence");
    }

    // ── Complétion en ligne ──

    fn request_inline(self: &Rc<Self>, path: &Path) {
        if self.ai.borrow().inline_busy {
            self.ai.borrow_mut().inline_again = Some(path.to_path_buf());
            return;
        }
        let Some(ed) = self.editors.editor_for(path) else { return };
        let pos = ed.cursor_pos();
        let version = ed.version();
        let (prefix, suffix, rest) = fim_context(&ed.contents(), pos);
        // Au milieu d'un mot ou d'un code déjà écrit : pas de proposition.
        let rest_trim = rest.trim();
        if !rest_trim.is_empty() && !rest_trim.chars().all(|c| ")]}>;,'\"`".contains(c)) {
            return;
        }
        if prefix.trim().is_empty() {
            return;
        }
        self.ai.borrow_mut().inline_busy = true;
        let args = json!([{
            "path": path.to_string_lossy(),
            "language": self.language_of(path),
            "prefix": prefix,
            "suffix": suffix,
            "lineRest": rest,
            "maxTokens": 64,
        }]);
        let me = Rc::downgrade(self);
        let path = path.to_path_buf();
        self.run_mod_command("intelligence.complete", args, move |w, r| {
            w.ai.borrow_mut().inline_busy = false;
            if let Ok(v) = &r {
                if v.get("ready").and_then(Value::as_bool) == Some(false) {
                    w.editors.set_ai(AiMenu { menu: false, inline: false });
                }
                let text = v.get("text").and_then(Value::as_str).unwrap_or_default();
                if let Some(ed) = w.editors.editor_for(&path) {
                    if ed.version() == version && ed.cursor_pos() == pos {
                        ed.set_ghost(pos, text);
                    }
                }
            }
            let again = w.ai.borrow_mut().inline_again.take();
            if let (Some(p), Some(me)) = (again, me.upgrade()) {
                me.request_inline(&p);
            }
        });
    }

    // ── Documentation ──

    fn document_function(self: &Rc<Self>) {
        let Some((path, ed)) = self.editors.current_path().zip(self.editors.current_editor()) else { return };
        let language = self.language_of(&path);
        let text = ed.contents();
        let Some(f) = codedoc::function_at(&text, &language, ed.cursor_pos().line) else {
            self.status.set_message("Placez le curseur dans une fonction pour la commenter.");
            return;
        };
        self.status.set_message(&format!("Rédaction du commentaire de {}…", f.name));
        self.document_one(path, ed.version(), f, None);
    }

    /// Demande le commentaire d'une fonction puis l'insère au-dessus (sauf si
    /// le document a changé à cet endroit entre-temps) ; `then` continue la
    /// file (« Commenter le fichier »).
    fn document_one(self: &Rc<Self>, path: PathBuf, _version: u64, f: codedoc::FnSpan, then: Option<Box<dyn FnOnce(&Rc<Workbench>, bool)>>) {
        let Some(ed) = self.editors.editor_for(&path) else { return };
        let language = self.language_of(&path);
        let text = ed.contents();
        let code = codedoc::span_text(&text, &f);
        let args = json!([{ "kind": "function", "language": language, "name": f.name, "code": code }]);
        let me = Rc::downgrade(self);
        // Le rappel est un `Fn` : la suite n'est prise qu'une fois.
        let then = std::cell::RefCell::new(then);
        self.run_mod_command("intelligence.document", args, move |w, r| {
            let Some(me) = me.upgrade() else { return };
            let then = then.borrow_mut().take();
            let ok = match r {
                Ok(v) => {
                    let doc = v.get("text").and_then(Value::as_str).unwrap_or_default().to_string();
                    me.insert_doc(&path, &f, &doc)
                }
                Err(e) => {
                    w.status.set_message(&format!("Assistant : {e}"));
                    w.panel.log(&format!("[intelligence] {e}"));
                    if then.is_none() {
                        me.show_assistant();
                    }
                    false
                }
            };
            match then {
                Some(next) => next(&me, ok),
                None if ok => w.status.set_message(&format!("Commentaire ajouté à {} (Ctrl+Z pour annuler).", f.name)),
                None => {}
            }
        });
    }

    /// Insère la documentation de `f` si sa déclaration est toujours là.
    fn insert_doc(&self, path: &Path, f: &codedoc::FnSpan, doc: &str) -> bool {
        let Some(ed) = self.editors.editor_for(path) else { return false };
        if doc.trim().is_empty() {
            return false;
        }
        let language = self.language_of(path);
        let text = ed.contents();
        // Le texte a pu bouger : on retrouve la fonction par son nom et sa ligne.
        let now = codedoc::functions(&text, &language).into_iter().filter(|g| g.name == f.name).min_by_key(|g| g.decl.abs_diff(f.decl));
        let Some(g) = now else { return false };
        let (line, indent) = codedoc::doc_insertion(&text, &language, &g);
        let mut comment = codedoc::format_doc(doc, &language, &indent, false);
        // Fichier sans fin de ligne après la dernière ligne : rien à adapter,
        // l'insertion se fait toujours en début de ligne.
        if line >= ed.line_count() {
            comment.insert(0, '\n');
            comment.pop();
        }
        let at = Pos::new(line.min(ed.line_count()), 0);
        ed.apply_edits(vec![(at, at, comment)]);
        true
    }

    fn document_file(self: &Rc<Self>) {
        let Some((path, ed)) = self.editors.current_path().zip(self.editors.current_editor()) else { return };
        if self.ai.borrow().documenting {
            self.status.set_message("Commentaires déjà en cours de rédaction…");
            return;
        }
        let language = self.language_of(&path);
        let text = ed.contents();
        // Du bas vers le haut : une insertion ne décale pas les suivantes.
        let mut todo: Vec<codedoc::FnSpan> = codedoc::functions(&text, &language).into_iter().filter(|f| !f.documented).collect();
        todo.reverse();
        let total = todo.len();
        let header = codedoc::header_line(&text, &language);
        if total == 0 && header.is_none() {
            self.status.set_message("Toutes les fonctions de ce fichier ont déjà un commentaire.");
            return;
        }
        self.ai.borrow_mut().documenting = true;
        self.panel.log(&format!("Assistant : rédaction de {total} commentaire(s) pour {}…", path.display()));
        self.document_next(path, todo, total, 0, header);
    }

    fn document_next(self: &Rc<Self>, path: PathBuf, mut todo: Vec<codedoc::FnSpan>, total: usize, done: usize, header: Option<usize>) {
        let Some(f) = todo.pop() else {
            // En dernier : le résumé en tête du fichier.
            match header {
                Some(_) => self.document_header(path, total, done),
                None => self.finish_documenting(total, done),
            }
            return;
        };
        self.status.set_message(&format!("Commentaires : {}/{total} · {}…", total - todo.len(), f.name));
        let version = self.editors.editor_for(&path).map(|e| e.version()).unwrap_or(0);
        let p = path.clone();
        self.document_one(
            path,
            version,
            f,
            Some(Box::new(move |me: &Rc<Workbench>, ok: bool| {
                // Le fichier a été fermé : on s'arrête.
                if me.editors.editor_for(&p).is_none() {
                    return me.finish_documenting(total, done);
                }
                me.document_next(p, todo, total, done + usize::from(ok), header);
            })),
        );
    }

    fn document_header(self: &Rc<Self>, path: PathBuf, total: usize, done: usize) {
        let Some(ed) = self.editors.editor_for(&path) else { return self.finish_documenting(total, done) };
        let language = self.language_of(&path);
        let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        let args = json!([{ "kind": "file", "language": language, "name": name, "code": ed.contents() }]);
        let me = Rc::downgrade(self);
        self.status.set_message("Commentaires : résumé du fichier…");
        self.run_mod_command("intelligence.document", args, move |_, r| {
            let Some(me) = me.upgrade() else { return };
            let mut done = done;
            if let (Ok(v), Some(ed)) = (r, me.editors.editor_for(&path)) {
                let doc = v.get("text").and_then(Value::as_str).unwrap_or_default();
                let text = ed.contents();
                if let (false, Some(line)) = (doc.trim().is_empty(), codedoc::header_line(&text, &language)) {
                    let mut c = codedoc::format_doc(doc, &language, "", true);
                    c.push('\n');
                    let at = Pos::new(line, 0);
                    ed.apply_edits(vec![(at, at, c)]);
                    done += 1;
                }
            }
            me.finish_documenting(total + 1, done);
        });
    }

    fn finish_documenting(&self, total: usize, done: usize) {
        self.ai.borrow_mut().documenting = false;
        let m = format!("Assistant : {done}/{total} commentaire(s) ajouté(s) (Ctrl+Z annule une insertion à la fois).");
        self.status.set_message(&m);
        self.panel.log(&m);
    }

    // ── Discussion ──

    /// Joint la sélection, la fonction au curseur ou le fichier à la
    /// conversation ; pose `question` tout de suite si elle est donnée.
    fn discuss_code(self: &Rc<Self>, whole_file: bool, question: Option<&str>) {
        let Some((path, ed)) = self.editors.current_path().zip(self.editors.current_editor()) else { return };
        let language = self.language_of(&path);
        let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        let text = ed.contents();
        let selected = ed.selected_text();
        let (title, code) = if whole_file {
            (name.clone(), text)
        } else if !selected.trim().is_empty() {
            (format!("sélection ({name})"), selected)
        } else if let Some(f) = codedoc::function_at(&text, &language, ed.cursor_pos().line) {
            (format!("{} ({name})", f.name), codedoc::span_text(&text, &f))
        } else {
            (name.clone(), text)
        };
        let args = json!([{ "title": title, "language": language, "code": code, "question": question.unwrap_or_default() }]);
        self.run_mod_command("intelligence.discuss", args, |w, r| {
            if let Err(e) = r {
                w.status.set_message(&format!("Assistant : {e}"));
            }
        });
        self.show_assistant();
        if question.is_none() {
            self.status.set_message(&format!("{title} est joint : posez votre question dans l'Assistant."));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fim_context_splits_around_the_cursor() {
        let text = "a\nfn f(x\nb\n";
        let (prefix, suffix, rest) = fim_context(text, Pos::new(1, 6));
        assert_eq!(prefix, "a\nfn f(x");
        assert_eq!(rest, "");
        assert_eq!(suffix, "\nb\n");
        let (p, s, r) = fim_context("foo()", Pos::new(0, 4));
        assert_eq!((p.as_str(), s.as_str(), r.as_str()), ("foo(", ")", ")"));
    }

    #[test]
    fn ai_is_configured_by_settings_or_a_downloaded_model() {
        assert!(ai_configured(&json!({"com.europaide.intelligence": {"endpoint": "http://127.0.0.1:11434/v1"}})));
        assert!(ai_configured(&json!({"com.europaide.intelligence": {"server": {"model": "/m/q.gguf"}}})));
    }

    #[test]
    fn clip_keeps_char_boundaries() {
        assert_eq!(clip("ééé", 3, true), "é");
        assert_eq!(clip("ééé", 3, false), "é");
        assert_eq!(clip("abc", 10, true), "abc");
    }
}
