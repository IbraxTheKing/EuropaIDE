//! Barre latérale : sélecteur de vue (icônes, comme le navigateur de Xcode
//! ou la barre d'activité de VS Code) et ses vues — Explorateur, Recherche,
//! Contrôle de code source, Exécution, Mods.

use std::cell::{Cell, RefCell};
use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;

use crate::workspace::{self, FileTree, Row, SearchHit};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum View {
    Explorer,
    Search,
    SourceControl,
    Run,
    Mods,
}

const VIEWS: [(View, StandardIcon, &str); 5] = [
    (View::Explorer, StandardIcon::Document, "Explorateur"),
    (View::Search, StandardIcon::Search, "Recherche"),
    (View::SourceControl, StandardIcon::Branch, "Contrôle de code source"),
    (View::Run, StandardIcon::Bug, "Exécution et débogage"),
    (View::Mods, StandardIcon::Extensions, "Mods"),
];

pub struct Sidebar {
    pub root: VBoxLayout,
    buttons: Vec<PushButton>,
    pages: StackedWidget,
    title: Label,
    visible: Cell<bool>,
    // Explorateur
    tree: RefCell<FileTree>,
    rows: RefCell<Vec<Row>>,
    filter: RefCell<String>,
    explorer: ListWidget,
    // Recherche
    query: LineEdit,
    search_results: ListWidget,
    hits: RefCell<Vec<SearchHit>>,
    search_summary: Label,
    // Contrôle de code source
    branch_label: Label,
    /// Fichier choisi dans l'explorateur ou les résultats de recherche.
    pub file_activated: Signal<PathBuf>,
}

impl Sidebar {
    pub fn new(tree: FileTree) -> Self {
        let root = VBoxLayout::with_spacing(0);
        root.set_minimum_size(180, -1);

        // Sélecteur de vue.
        let bar = HBoxLayout::with_spacing(2);
        bar.set_contents_margins(6, 4, 6, 4);
        let buttons: Vec<PushButton> = VIEWS
            .iter()
            .map(|(_, icon, tip)| {
                let b = PushButton::new("");
                b.set_icon(*icon);
                b.set_style(ButtonStyle::Flat);
                b.set_tool_tip(tip);
                bar.add_widget(&b);
                b
            })
            .collect();
        root.add_widget(&bar);
        root.add_widget(&Separator::new());

        let title = Label::styled("", TextStyle::Heading);
        title.set_contents_margins(12, 8, 12, 4);
        root.add_widget(&title);

        let pages = StackedWidget::new();
        pages.set_vexpand(true);
        root.add_widget(&pages);

        // Explorateur.
        let explorer = ListWidget::new();
        let scroll = ScrollArea::new();
        scroll.set_widget(&explorer);
        scroll.set_vexpand(true);
        pages.add_widget(&scroll);

        // Recherche.
        let search_page = VBoxLayout::with_spacing(8);
        search_page.set_contents_margins(10, 4, 10, 8);
        let query = LineEdit::search();
        query.set_placeholder_text("Rechercher dans les fichiers");
        let search_summary = Label::styled("", TextStyle::Caption);
        search_summary.set_tone(Tone::Dim);
        let search_results = ListWidget::new();
        let results_scroll = ScrollArea::new();
        results_scroll.set_widget(&search_results);
        results_scroll.set_vexpand(true);
        search_page.add_widget(&query);
        search_page.add_widget(&search_summary);
        search_page.add_widget(&results_scroll);
        pages.add_widget(&search_page);

        // Contrôle de code source.
        let scm = VBoxLayout::with_spacing(8);
        scm.set_contents_margins(12, 4, 12, 8);
        let branch_row = HBoxLayout::with_spacing(6);
        branch_row.add_widget(&Icon::sized(StandardIcon::Branch, 16));
        let branch_label = Label::new("");
        branch_row.add_widget(&branch_label);
        scm.add_widget(&branch_row);
        scm.add_widget(&note("Les modifications, l'indexation et les commits arriveront avec le Mod Git (intégration)."));
        scm.add_stretch();
        pages.add_widget(&scm);

        // Exécution et débogage.
        let run = VBoxLayout::with_spacing(8);
        run.set_contents_margins(12, 4, 12, 8);
        run.add_widget(&note("Aucune configuration d'exécution. Les Mods de langage (C++, .NET…) fourniront les cibles à construire, exécuter et déboguer (DAP)."));
        let start = PushButton::with_icon(StandardIcon::Play, "Démarrer le débogage");
        start.set_enabled(false);
        run.add_widget(&start);
        run.add_stretch();
        pages.add_widget(&run);

        // Mods.
        let mods = VBoxLayout::with_spacing(8);
        mods.set_contents_margins(12, 4, 12, 8);
        mods.add_widget(&note("Mods officiels prévus (phase 2) :"));
        let list = ListWidget::new();
        list.set_items(
            [
                ("C/C++", "com.europaide.cpp — clangd, CMake, LLDB"),
                ("SDK .NET", "com.europaide.dotnet.sdk — C#, MSBuild"),
                ("Git", "com.europaide.git — contrôle de code source"),
                ("Docker / Podman", "com.europaide.containers — conteneurs"),
                ("Intelligence", "com.europaide.ai — modèles locaux (ONNX, llama.cpp)"),
            ]
            .iter()
            .map(|(t, s)| ListItem { title: (*t).into(), subtitle: Some((*s).into()), icon: Some(StandardIcon::Extensions), indent: 0 })
            .collect(),
        );
        mods.add_widget(&list);
        mods.add_stretch();
        pages.add_widget(&mods);

        let s = Self {
            root,
            buttons,
            pages,
            title,
            visible: Cell::new(true),
            tree: RefCell::new(tree),
            rows: RefCell::new(Vec::new()),
            filter: RefCell::new(String::new()),
            explorer,
            query,
            search_results,
            hits: RefCell::new(Vec::new()),
            search_summary,
            branch_label,
            file_activated: Signal::new(),
        };
        s.show(View::Explorer);
        s
    }

    pub fn root(&self) -> PathBuf {
        self.tree.borrow().root().to_path_buf()
    }

    pub fn branch(&self) -> Option<String> {
        workspace::git_branch(self.tree.borrow().root())
    }

    pub fn show(&self, v: View) {
        let i = VIEWS.iter().position(|(x, _, _)| *x == v).unwrap_or(0);
        for (n, b) in self.buttons.iter().enumerate() {
            b.set_checked(n == i);
        }
        self.pages.set_current_index(i);
        let title = match v {
            View::Explorer => self.tree.borrow().root_name().to_uppercase(),
            other => VIEWS.iter().find(|(x, _, _)| *x == other).map(|(_, _, t)| t.to_uppercase()).unwrap_or_default(),
        };
        self.title.set_text(title);
        if v == View::SourceControl {
            self.branch_label.set_text(self.branch().map(|b| format!("Branche {b}")).unwrap_or_else(|| "Aucun dépôt Git dans ce dossier".into()));
        }
    }

    pub fn is_visible(&self) -> bool {
        self.visible.get()
    }

    pub fn set_visible(&self, v: bool) {
        self.visible.set(v);
        self.root.set_visible(v);
    }

    // ── Explorateur ──

    pub fn refresh_tree(&self) {
        let filter = self.filter.borrow().to_lowercase();
        let rows: Vec<Row> = if filter.is_empty() {
            self.tree.borrow().rows()
        } else {
            // « Aller au fichier » : liste à plat des fichiers dont le chemin
            // contient le texte.
            let root = self.root();
            workspace::all_files(&root, 20_000)
                .into_iter()
                .filter(|p| rel(&root, p).to_lowercase().contains(&filter))
                .take(500)
                .map(|p| Row { name: rel(&root, &p), path: p, depth: 0, is_dir: false, expanded: false })
                .collect()
        };
        self.explorer.set_items(
            rows.iter()
                .map(|r| ListItem {
                    title: r.name.clone(),
                    subtitle: None,
                    icon: Some(match (r.is_dir, r.expanded) {
                        (true, true) => StandardIcon::FolderOpen,
                        (true, false) => StandardIcon::Folder,
                        _ => StandardIcon::Document,
                    }),
                    indent: r.depth,
                })
                .collect(),
        );
        *self.rows.borrow_mut() = rows;
    }

    /// Déplie l'arborescence jusqu'à `path` et le sélectionne.
    pub fn reveal(&self, path: &Path) {
        self.tree.borrow_mut().reveal(path);
        self.refresh_tree();
        let i = self.rows.borrow().iter().position(|r| r.path == path);
        if i.is_some() {
            self.explorer.set_current_row(i);
        }
    }

    pub fn filter(&self, q: &str) {
        *self.filter.borrow_mut() = q.trim().to_string();
        self.show(View::Explorer);
        self.refresh_tree();
    }

    fn activate_row(&self, i: usize) {
        let Some(row) = self.rows.borrow().get(i).cloned() else { return };
        if row.is_dir {
            self.tree.borrow_mut().toggle(&row.path);
            self.refresh_tree();
            // Désélectionne : un nouveau clic sur le dossier le replie.
            self.explorer.set_current_row(None);
        } else {
            self.file_activated.emit(&row.path);
        }
    }

    // ── Recherche ──

    fn run_search(&self, q: &str) {
        let hits = if q.trim().chars().count() < 2 { Vec::new() } else { workspace::search(&self.root(), q, 300) };
        let root = self.root();
        self.search_results.set_items(
            hits.iter()
                .map(|h| ListItem {
                    title: h.text.clone(),
                    subtitle: Some(format!("{}:{}", rel(&root, &h.path), h.line)),
                    icon: None,
                    indent: 0,
                })
                .collect(),
        );
        self.search_summary.set_text(match hits.len() {
            0 if q.trim().is_empty() => String::new(),
            0 => "Aucun résultat".into(),
            300 => "300 résultats ou plus".into(),
            n => format!("{n} résultat(s)"),
        });
        *self.hits.borrow_mut() = hits;
    }
}

/// Branche les signaux internes de la barre latérale.
pub fn wire(s: &Rc<Sidebar>) {
    let me = Rc::downgrade(s);
    s.explorer.current_row_changed().connect(move |i| {
        if let (Some(me), Some(i)) = (me.upgrade(), *i) {
            me.activate_row(i);
        }
    });
    let me = Rc::downgrade(s);
    s.search_results.current_row_changed().connect(move |i| {
        if let (Some(me), Some(i)) = (me.upgrade(), *i) {
            let hit = me.hits.borrow().get(i).cloned();
            if let Some(h) = hit {
                me.file_activated.emit(&h.path);
            }
        }
    });
    for (n, b) in s.buttons.iter().enumerate() {
        let me = Rc::downgrade(s);
        b.clicked().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.show(VIEWS[n].0);
            }
        });
    }
    let me = Rc::downgrade(s);
    s.query.text_changed().connect(move |t| {
        if let Some(me) = me.upgrade() {
            me.run_search(t);
        }
    });
}

fn rel(root: &Path, p: &Path) -> String {
    p.strip_prefix(root).unwrap_or(p).to_string_lossy().replace('\\', "/")
}

fn note(text: &str) -> Label {
    let l = Label::new(text);
    l.set_word_wrap(true);
    l.set_tone(Tone::Dim);
    l
}
