//! Volet « Structure » : symboles du document courant (classes, méthodes,
//! champs…), demandés au serveur de langage (`textDocument/documentSymbol`)
//! quand le document change ou qu'un autre onglet est choisi.

use std::cell::RefCell;
use std::path::PathBuf;
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::json;

use super::panel::ResultItem;
use super::Workbench;

/// Délai entre la dernière modification et la nouvelle demande (ms).
const DELAY_MS: u64 = 700;

pub(super) struct Structure {
    list: ListWidget,
    file: Label,
    empty: Label,
    /// Position de chaque ligne de la liste (fichier, ligne et caractère LSP).
    items: RefCell<Vec<(PathBuf, usize, usize)>>,
    timer: Timer,
}

impl Structure {
    pub(super) fn new(view: &nativeui::View) -> Self {
        let list: ListWidget = view.get("structure-list");
        list.set_compact(true);
        Self { list, file: view.get("structure-file"), empty: view.get("structure-empty"), items: RefCell::new(Vec::new()), timer: Timer::with_interval(DELAY_MS) }
    }

    fn show(&self, items: &[ResultItem]) {
        self.list.set_items(items.iter().map(row).collect());
        *self.items.borrow_mut() = items.iter().map(|r| (r.path.clone(), r.line, r.character)).collect();
        self.list.set_visible(!items.is_empty());
        self.empty.set_visible(items.is_empty());
    }
}

/// Ligne de la liste : retrait d'après la profondeur, icône d'après le genre.
fn row(r: &ResultItem) -> ListItem {
    let depth = (r.title.len() - r.title.trim_start().len()) / 4;
    let kind = r.detail.split(" · ").next().unwrap_or_default();
    let icon = match kind {
        "classe" | "interface" | "énumération" | "structure" | "module" | "paquet" | "espace de noms" => StandardIcon::FileCode,
        "méthode" | "fonction" | "constructeur" => StandardIcon::Code,
        _ => StandardIcon::Tag,
    };
    ListItem { title: r.title.trim_start().to_string(), subtitle: None, icon: Some(icon), indent: depth as u32, tint: None }
}

impl Workbench {
    pub(super) fn wire_structure(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.structure.timer.timeout().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.refresh_structure();
            }
        });
        let me = Rc::downgrade(self);
        self.editors.changed.connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.schedule_structure();
            }
        });
        let me = Rc::downgrade(self);
        self.editors.text_changed.connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.schedule_structure();
            }
        });
        let me = Rc::downgrade(self);
        self.structure.list.current_row_changed().connect(move |row| {
            let (Some(me), Some(row)) = (me.upgrade(), *row) else { return };
            let target = me.structure.items.borrow().get(row).cloned();
            if let Some((p, line, character)) = target {
                me.goto_lsp(&p, line, character);
            }
        });
    }

    pub(super) fn structure_is_empty(&self) -> bool {
        self.structure.items.borrow().is_empty()
    }

    /// Redemande la structure un peu plus tard (frappe en cours, serveur
    /// qui démarre).
    pub(super) fn schedule_structure(&self) {
        self.structure.timer.start();
    }

    fn refresh_structure(&self) {
        self.structure.timer.stop();
        let Some(path) = self.editors.current_path() else {
            self.structure.file.set_text("");
            self.structure.show(&[]);
            return;
        };
        self.structure.file.set_text(path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default());
        let p = path.clone();
        self.lsp_request(&path, "textDocument/documentSymbol", json!({}), move |wb, r| {
            // Réponse pour un onglet qui n'est plus le courant : ignorée.
            if wb.editors.current_path().as_deref() != Some(p.as_path()) {
                return;
            }
            match r {
                Ok(v) => {
                    let mut items = Vec::new();
                    super::navigation::collect_symbols(&v, &p, 0, &mut items);
                    wb.structure.show(&items);
                }
                Err(_) => wb.structure.show(&[]),
            }
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rows_are_indented_with_kind_icons() {
        let item = |title: &str, detail: &str| ResultItem { path: PathBuf::from("/a/A.java"), line: 0, character: 0, title: title.into(), detail: detail.into() };
        let class = row(&item("A", "classe"));
        assert_eq!((class.indent, class.icon), (0, Some(StandardIcon::FileCode)));
        let method = row(&item("    run()", "méthode · void"));
        assert_eq!((method.title.as_str(), method.indent, method.icon), ("run()", 1, Some(StandardIcon::Code)));
        assert_eq!(row(&item("        x", "champ")).icon, Some(StandardIcon::Tag));
    }
}
