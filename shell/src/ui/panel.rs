//! Panneau du bas : Problèmes, Sortie, Terminal.
//!
//! Des vues fixes, pas des documents : un sélecteur segmenté (boutons liés
//! GNOME, `SelectorBar` WinUI, `NSSegmentedControl` comme la zone de
//! débogage de Xcode) au-dessus d'une pile de pages.

use std::cell::{Cell, RefCell};
use std::rc::Rc;

use nativeui::prelude::*;

const OUTPUT: usize = 1;
/// Lignes gardées dans la sortie.
const MAX_LINES: usize = 500;

pub struct Panel {
    pub root: VBoxLayout,
    switcher: SegmentedControl,
    pages: StackedWidget,
    output: Label,
    lines: RefCell<Vec<String>>,
    visible: Cell<bool>,
}

impl Panel {
    pub fn new() -> Self {
        let root = VBoxLayout::with_spacing(0);
        root.set_minimum_size(-1, 80);
        let switcher = SegmentedControl::new(&["Problèmes", "Sortie", "Terminal"]);
        let bar = HBoxLayout::new();
        bar.set_contents_margins(8, 4, 8, 4);
        bar.add_widget(&switcher);
        bar.add_stretch();
        root.add_widget(&bar);
        root.add_widget(&Separator::new());
        let pages = StackedWidget::new();
        pages.set_vexpand(true);
        root.add_widget(&pages);

        let problems = page(&[
            Label::new("Aucun problème détecté dans l'espace de travail."),
            dim("Les diagnostics viendront des serveurs de langage (LSP) lancés par les Mods."),
        ]);
        let output = Label::styled("", TextStyle::Monospace);
        output.set_word_wrap(true);
        output.set_alignment(Align::Start, Align::Start);
        let out_scroll = ScrollArea::new();
        let out_box = VBoxLayout::new();
        out_box.set_contents_margins(12, 8, 12, 8);
        out_box.add_widget(&output);
        out_scroll.set_widget(&out_box);
        let terminal = page(&[
            Label::new("Le terminal intégré arrivera avec la surface de dessin de NativeUI."),
            dim("Il s'appuiera sur le pseudo-terminal de l'OS (ConPTY sous Windows, PTY sous Linux et macOS)."),
        ]);

        pages.add_widget(&problems);
        pages.add_widget(&out_scroll);
        pages.add_widget(&terminal);
        let p = Self { root, switcher, pages, output, lines: RefCell::new(Vec::new()), visible: Cell::new(true) };
        p.show_output();
        p
    }

    /// Branche le sélecteur ; à appeler une fois le panneau dans un `Rc`.
    pub fn wire(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.switcher.current_index_changed().connect(move |i| {
            if let (Some(me), Some(i)) = (me.upgrade(), *i) {
                me.pages.set_current_index(i);
            }
        });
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

fn page(labels: &[Label]) -> VBoxLayout {
    let b = VBoxLayout::with_spacing(6);
    b.set_contents_margins(12, 10, 12, 10);
    for l in labels {
        l.set_word_wrap(true);
        b.add_widget(l);
    }
    b.add_stretch();
    b
}

fn dim(t: &str) -> Label {
    let l = Label::new(t);
    l.set_tone(Tone::Dim);
    l
}
