//! Panneau du bas : Terminal, Sortie, Références et Débogage à gauche,
//! Problèmes à droite (toujours visibles).
//!
//! Des vues fixes, pas des documents : un sélecteur segmenté (boutons liés
//! GNOME, `SelectorBar` WinUI, `NSSegmentedControl` comme la zone de
//! débogage de Xcode) au-dessus d'une pile de pages.

use std::cell::{Cell, RefCell};
use std::path::PathBuf;
use std::rc::Rc;

use nativeui::prelude::*;

pub const TERMINAL: usize = 0;
const OUTPUT: usize = 1;
const RESULTS: usize = 2;
const DEBUG: usize = 3;
/// Lignes gardées dans la sortie.
const MAX_LINES: usize = 500;

pub struct Panel {
    pub root: Splitter,
    problems_count: Label,
    switcher: SegmentedControl,
    pages: StackedWidget,
    output: Label,
    lines: RefCell<Vec<String>>,
    visible: Cell<bool>,
    problems_empty: VBoxLayout,
    problems_list: ListWidget,
    /// Problème affiché à chaque ligne de la liste : fichier, ligne et
    /// caractère (LSP, à partir de 0).
    problems: RefCell<Vec<(PathBuf, usize, usize)>>,
    /// Problème choisi dans la liste.
    pub problem_activated: Signal<(PathBuf, usize, usize)>,
    /// Page « Références » : résultats de navigation (références, symboles).
    results_title: Label,
    results_list: ListWidget,
    results: RefCell<Vec<(PathBuf, usize, usize)>>,
    pub result_activated: Signal<(PathBuf, usize, usize)>,
    /// Page « Débogage », remplie par l'interface du débogueur.
    pub debug_page: VBoxLayout,
    /// Page « Terminal », remplie par le terminal intégré.
    pub terminal_page: VBoxLayout,
    /// Page du panneau affichée (indice).
    pub page_changed: Signal<usize>,
}

/// Une ligne de la page « Références ».
pub struct ResultItem {
    pub path: PathBuf,
    pub line: usize,
    pub character: usize,
    pub title: String,
    pub detail: String,
}

/// Une ligne de la liste « Problèmes ».
pub struct Problem {
    pub path: PathBuf,
    pub line: usize,
    pub character: usize,
    pub severity: crate::lsp::Severity,
    pub message: String,
    pub source: String,
}

impl Panel {
    /// Panneau décrit dans ui/panel.nuiv.
    pub fn new() -> Self {
        let view = nativeui::View::from_source(nativeui::include_ui!("ui/panel.nuiv")).expect("ui/panel.nuiv");
        let root: Splitter = view.get("panel");
        let problems_count: Label = view.get("problems-count");
        let switcher: SegmentedControl = view.get("panel-switcher");
        let pages: StackedWidget = view.get("panel-pages");
        let output: Label = view.get("output");
        let problems_empty: VBoxLayout = view.get("problems-empty");
        let problems_list: ListWidget = view.get("problems-list");
        let results_title: Label = view.get("results-title");
        let results_list: ListWidget = view.get("results-list");
        let debug_page: VBoxLayout = view.get("debug-page");
        let terminal: VBoxLayout = view.get("terminal-page");
        let p = Self {
            root,
            problems_count,
            switcher,
            pages,
            output,
            lines: RefCell::new(Vec::new()),
            visible: Cell::new(true),
            problems_empty,
            problems_list,
            problems: RefCell::new(Vec::new()),
            problem_activated: Signal::new(),
            results_title,
            results_list,
            results: RefCell::new(Vec::new()),
            result_activated: Signal::new(),
            debug_page,
            terminal_page: terminal,
            page_changed: Signal::new(),
        };
        p.show_output();
        p
    }

    /// Branche le sélecteur ; à appeler une fois le panneau dans un `Rc`.
    pub fn wire(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.switcher.current_index_changed().connect(move |i| {
            if let (Some(me), Some(i)) = (me.upgrade(), *i) {
                me.pages.set_current_index(i);
                me.page_changed.emit(&i);
            }
        });
        let me = Rc::downgrade(self);
        self.results_list.current_row_changed().connect(move |row| {
            if let (Some(me), Some(row)) = (me.upgrade(), *row) {
                let r = me.results.borrow().get(row).cloned();
                if let Some(r) = r {
                    me.result_activated.emit(&r);
                }
            }
        });
        let me = Rc::downgrade(self);
        self.problems_list.current_row_changed().connect(move |row| {
            if let (Some(me), Some(row)) = (me.upgrade(), *row) {
                let p = me.problems.borrow().get(row).cloned();
                if let Some(p) = p {
                    me.problem_activated.emit(&p);
                }
            }
        });
    }

    /// Résultats de navigation (références, symboles du fichier…).
    pub fn set_results(&self, title: &str, items: &[ResultItem], root: &std::path::Path) {
        self.results_title.set_text(title);
        self.results_list.set_items(
            items
                .iter()
                .map(|r| {
                    let file = r.path.strip_prefix(root).unwrap_or(&r.path).display().to_string();
                    ListItem {
                        title: r.title.clone(),
                        subtitle: Some(if r.detail.is_empty() {
                            format!("{file}:{}", r.line + 1)
                        } else {
                            format!("{} · {file}:{}", r.detail, r.line + 1)
                        }),
                        icon: Some(StandardIcon::Code),
                        indent: 0,
                        tint: None,
                    }
                })
                .collect(),
        );
        *self.results.borrow_mut() = items.iter().map(|r| (r.path.clone(), r.line, r.character)).collect();
        self.show_results();
    }

    pub fn show_results(&self) {
        self.set_visible(true);
        self.switcher.set_current_index(Some(RESULTS));
        self.pages.set_current_index(RESULTS);
    }

    pub fn show_debug(&self) {
        self.switcher.set_current_index(Some(DEBUG));
        self.pages.set_current_index(DEBUG);
    }


    /// Remplace la liste des problèmes (triée par fichier puis position).
    pub fn set_problems(&self, problems: &[Problem], root: &std::path::Path) {
        let items = problems
            .iter()
            .map(|p| {
                let file = p.path.strip_prefix(root).unwrap_or(&p.path).display().to_string();
                let source = if p.source.is_empty() { String::new() } else { format!(" · {}", p.source) };
                ListItem {
                    title: p.message.lines().next().unwrap_or_default().to_string(),
                    subtitle: Some(format!("{file}:{}:{}{source}", p.line + 1, p.character + 1)),
                    icon: Some(match p.severity {
                        crate::lsp::Severity::Error => StandardIcon::Error,
                        crate::lsp::Severity::Warning => StandardIcon::Warning,
                        _ => StandardIcon::Info,
                    }),
                    indent: 0,
                    tint: None,
                }
            })
            .collect();
        *self.problems.borrow_mut() = problems.iter().map(|p| (p.path.clone(), p.line, p.character)).collect();
        self.problems_list.set_items(items);
        let errors = problems.iter().filter(|p| p.severity == crate::lsp::Severity::Error).count();
        self.problems_count.set_text(match (problems.len(), errors) {
            (0, _) => String::new(),
            (n, 0) => format!("{n}"),
            (n, e) => format!("{n} · {e} erreur{}", if e > 1 { "s" } else { "" }),
        });
        self.problems_empty.set_visible(problems.is_empty());
        self.problems_list.set_visible(!problems.is_empty());
    }

    #[allow(dead_code)] // tests
    pub fn problem_count(&self) -> usize {
        self.problems.borrow().len()
    }

    /// Les problèmes sont toujours visibles à droite du panneau.
    pub fn show_problems(&self) {
        self.set_visible(true);
    }

    pub fn log(&self, line: &str) {
        let mut lines = self.lines.borrow_mut();
        lines.push(line.to_string());
        let n = lines.len();
        if n > MAX_LINES {
            lines.drain(..n - MAX_LINES);
        }
        self.output.set_text(lines.join("\n"));
    }

    pub fn show_terminal(&self) {
        self.switcher.set_current_index(Some(TERMINAL));
        self.pages.set_current_index(TERMINAL);
        self.page_changed.emit(&TERMINAL);
    }

    pub fn show_output(&self) {
        self.switcher.set_current_index(Some(OUTPUT));
        self.pages.set_current_index(OUTPUT);
    }

    pub fn is_visible(&self) -> bool {
        self.visible.get()
    }

    pub fn set_visible(&self, v: bool) {
        self.visible.set(v);
        self.root.set_visible(v);
    }
}


