//! Fichier à exécuter ou déboguer (F5, Ctrl+F5) : choisi dans la vue
//! « Exécution et débogage » (liste des fichiers lançables de l'espace de
//! travail), par l'explorateur (« Choisir comme fichier à exécuter ») ou par
//! l'icône ▶ de la gouttière. Le choix est gardé dans
//! `.europaide/launch.json` du dossier principal ; la barre d'état le montre.
//! Sans choix, F5 lance le document courant, comme avant.

use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::{json, Value};

use super::Workbench;
use crate::workspace;

/// Widgets de la vue « Exécution et débogage ».
pub struct RunView {
    current: Label,
    list: ListWidget,
    empty: Label,
}

/// Fichiers proposés au plus.
const MAX_TARGETS: usize = 200;

/// Le fichier peut-il être lancé ? Points d'entrée déclarés par le Mod du
/// langage (`entry`), sinon tout fichier du langage.
pub fn is_launchable(language: &str, text: &str, entries: &[(String, regex::Regex)]) -> bool {
    let res: Vec<&regex::Regex> = entries.iter().filter(|(l, _)| l == language).map(|(_, r)| r).collect();
    res.is_empty() || text.lines().any(|line| res.iter().any(|r| r.is_match(line)))
}

/// Fichiers lançables des dossiers `roots`, pour les langages `languages`.
pub fn find_targets(roots: &[PathBuf], languages: &[String], entries: &[(String, regex::Regex)]) -> Vec<PathBuf> {
    let mut out = Vec::new();
    for root in roots {
        for p in workspace::all_files(root, 30_000) {
            let lang = workspace::language_id(&p);
            if !languages.iter().any(|l| l == lang) {
                continue;
            }
            // Déclarations TypeScript (types seulement) : rien à exécuter.
            let name = p.file_name().map(|n| n.to_string_lossy().to_lowercase()).unwrap_or_default();
            if [".d.ts", ".d.mts", ".d.cts"].iter().any(|e| name.ends_with(e)) {
                continue;
            }
            let Ok(text) = workspace::read_text(&p) else { continue };
            if is_launchable(lang, &text, entries) {
                out.push(p);
                if out.len() >= MAX_TARGETS {
                    return out;
                }
            }
        }
    }
    out
}

fn launch_file(root: &Path) -> PathBuf {
    root.join(".europaide").join("launch.json")
}

/// Fichier choisi, lu dans `.europaide/launch.json`.
pub fn load_target(root: &Path) -> Option<PathBuf> {
    let text = std::fs::read_to_string(launch_file(root)).ok()?;
    let v: Value = serde_json::from_str(&text).ok()?;
    let rel = v.get("target")?.as_str()?;
    let p = PathBuf::from(rel);
    let p = if p.is_absolute() { p } else { root.join(p) };
    p.is_file().then_some(p)
}

/// Garde le choix (les autres clés du fichier sont gardées).
pub fn save_target(root: &Path, target: Option<&Path>) -> std::io::Result<()> {
    let file = launch_file(root);
    let mut v: Value = std::fs::read_to_string(&file).ok().and_then(|t| serde_json::from_str(&t).ok()).unwrap_or_else(|| json!({}));
    if !v.is_object() {
        v = json!({});
    }
    match target {
        Some(t) => {
            let shown = t.strip_prefix(root).map(|r| r.to_string_lossy().replace('\\', "/")).unwrap_or_else(|_| t.display().to_string());
            v["target"] = Value::String(shown);
        }
        None => {
            v.as_object_mut().map(|o| o.remove("target"));
        }
    }
    if let Some(dir) = file.parent() {
        std::fs::create_dir_all(dir)?;
    }
    std::fs::write(file, serde_json::to_string_pretty(&v).unwrap_or_default() + "\n")
}

impl Workbench {
    pub(super) fn wire_run_targets(self: &Rc<Self>) {
        let page = &self.sidebar.run_page;
        let caption = |t: &str| {
            let l = Label::styled(t, TextStyle::Caption);
            l.set_tone(Tone::Dim);
            l
        };
        page.add_widget(&caption("FICHIER À EXÉCUTER (F5, Ctrl+F5)"));
        let current = Label::new("");
        current.set_word_wrap(true);
        page.add_widget(&current);
        let buttons = HBoxLayout::with_spacing(4);
        for (id, text, icon) in [
            ("run.start_nodebug", "Exécuter", Some(StandardIcon::Play)),
            ("run.start", "Déboguer", Some(StandardIcon::Bug)),
            ("run.target_current", "Fichier courant", None),
        ] {
            let b = PushButton::new(text);
            if let Some(i) = icon {
                b.set_icon(i);
            }
            b.set_compact(true);
            let me = Rc::downgrade(self);
            b.clicked().connect(move |_| {
                if let Some(me) = me.upgrade() {
                    me.trigger_action(id);
                }
            });
            buttons.add_widget(&b);
        }
        page.add_widget(&buttons);
        page.add_spacing(6);
        page.add_widget(&caption("FICHIERS LANÇABLES DE L'ESPACE DE TRAVAIL"));
        let empty = Label::new("");
        empty.set_word_wrap(true);
        empty.set_tone(Tone::Dim);
        page.add_widget(&empty);
        let list = ListWidget::new();
        list.set_compact(true);
        let scroll = ScrollArea::new();
        scroll.set_widget(&list);
        scroll.set_vexpand(true);
        page.add_widget(&scroll);
        let view = Rc::new(RunView { current, list, empty });
        *self.run_view.borrow_mut() = Some(view.clone());

        let me = Rc::downgrade(self);
        view.list.current_row_changed().connect(move |row| {
            let (Some(me), Some(row)) = (me.upgrade(), *row) else { return };
            let p = me.run_candidates.borrow().get(row).cloned();
            if let Some(p) = p {
                me.set_run_target(Some(p));
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.page_shown.connect(move |i| {
            if let (Some(me), true) = (me.upgrade(), *i == 3) {
                me.refresh_run_candidates();
            }
        });
        *self.debug_target.borrow_mut() = load_target(&self.sidebar.root());
        self.refresh_run_view();
    }

    /// Choisit (ou oublie, `None`) le fichier lancé par F5.
    pub fn set_run_target(&self, target: Option<PathBuf>) {
        if let Err(e) = save_target(&self.sidebar.root(), target.as_deref()) {
            self.panel.log(&format!("Choix du fichier à exécuter non enregistré : {e}"));
        }
        let msg = match &target {
            Some(p) => format!("F5 exécutera {}", self.sidebar.display_path(p)),
            None => "F5 exécutera le document courant".into(),
        };
        *self.debug_target.borrow_mut() = target;
        self.status.set_message(&msg);
        self.refresh_run_view();
    }

    /// Fichier choisi, s'il existe toujours.
    pub(super) fn run_target(&self) -> Option<PathBuf> {
        self.debug_target.borrow().clone().filter(|p| p.is_file())
    }

    /// Langages qui ont un débogueur (Mods actifs).
    pub(super) fn launchable_languages(&self) -> Vec<String> {
        let mut out: Vec<String> = Vec::new();
        for d in self.debug.borrow().debuggers() {
            for l in d.get("languages").and_then(Value::as_array).into_iter().flatten().filter_map(Value::as_str) {
                if !out.iter().any(|x| x == l) {
                    out.push(l.to_string());
                }
            }
        }
        out
    }

    /// Relit les fichiers lançables (vue affichée, débogueurs changés).
    pub(super) fn refresh_run_candidates(&self) {
        let languages = self.launchable_languages();
        *self.sidebar.runnable_languages.borrow_mut() = languages.clone();
        let found = if languages.is_empty() { Vec::new() } else { find_targets(&self.sidebar.roots(), &languages, &self.editors.entry_points()) };
        *self.run_candidates.borrow_mut() = found;
        self.refresh_run_view();
    }

    pub(super) fn refresh_run_view(&self) {
        let target = self.run_target();
        self.status.set_run_target(target.as_ref().map(|p| p.file_name().unwrap_or_default().to_string_lossy().into_owned()));
        let Some(view) = self.run_view.borrow().clone() else { return };
        view.current.set_text(match &target {
            Some(p) => format!("▶ {}", self.sidebar.display_path(p)),
            None => "Le document courant (aucun fichier choisi). Choisissez un fichier ci-dessous, ou faites un clic droit sur un fichier de l'explorateur.".into(),
        });
        let candidates = self.run_candidates.borrow().clone();
        let languages = self.launchable_languages();
        view.empty.set_text(if languages.is_empty() {
            "Aucun Mod de langage avec débogueur n'est actif. Ouvrez un projet d'un langage pris en charge : son Mod s'active tout seul."
        } else if candidates.is_empty() {
            "Aucun point d'entrée trouvé."
        } else {
            ""
        });
        view.empty.set_visible(languages.is_empty() || candidates.is_empty());
        view.list.set_items(
            candidates
                .iter()
                .map(|p| ListItem {
                    title: p.file_name().unwrap_or_default().to_string_lossy().into_owned(),
                    subtitle: Some(self.sidebar.display_path(p.parent().unwrap_or(p))),
                    icon: Some(if Some(p) == target.as_ref() { StandardIcon::Play } else { super::sidebar::file_icon(p) }),
                    indent: 0,
                    tint: None,
                })
                .collect(),
        );
        view.list.set_current_row(target.as_ref().and_then(|t| candidates.iter().position(|c| c == t)));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::TempDir;

    #[test]
    fn launchable_files_and_saved_choice() {
        let d = TempDir::new();
        std::fs::create_dir_all(d.0.join("src/app")).unwrap();
        std::fs::write(d.0.join("src/app/Main.java"), "class Main { public static void main(String[] a) {} }").unwrap();
        std::fs::write(d.0.join("src/app/Util.java"), "class Util {}").unwrap();
        std::fs::write(d.0.join("src/app/Outil.kt"), "fun main() {}").unwrap();
        let entries = vec![
            ("java".to_string(), regex::Regex::new(r"^\s*([^/*\s].*\s)?void\s+main\s*\(").unwrap()),
            ("kotlin".to_string(), regex::Regex::new(r"^\s*([^/*\s].*\s)?fun\s+main\s*\(").unwrap()),
        ];
        let found = find_targets(&[d.0.clone()], &["java".into(), "kotlin".into()], &entries);
        let names: Vec<_> = found.iter().map(|p| p.file_name().unwrap().to_string_lossy().into_owned()).collect();
        assert!(names.contains(&"Main.java".into()) && names.contains(&"Outil.kt".into()) && !names.contains(&"Util.java".into()), "{names:?}");

        assert_eq!(load_target(&d.0), None);
        save_target(&d.0, Some(&d.0.join("src/app/Main.java"))).unwrap();
        assert_eq!(load_target(&d.0), Some(d.0.join("src/app/Main.java")));
        let text = std::fs::read_to_string(d.0.join(".europaide/launch.json")).unwrap();
        assert!(text.contains("\"src/app/Main.java\""), "{text}");
        save_target(&d.0, None).unwrap();
        assert_eq!(load_target(&d.0), None);
    }
}
