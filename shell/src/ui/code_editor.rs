//! Vue éditeur de code, dessinée sur le `Canvas` de NativeUI au-dessus du
//! tampon de texte du Core (`eu::text::TextBuffer`).
//!
//! Elle gère curseur, sélection, défilement, gouttière des numéros de ligne,
//! annuler/rétablir, presse-papiers et indentation. Les couleurs suivent le
//! thème (sombre ou clair) et l'accent du système. La coloration syntaxique
//! viendra des mods de langage.
//!
//! Le texte est supposé à chasse fixe : une colonne par caractère, tabulations
//! sur des taquets de [`TAB_WIDTH`].

use std::cell::{Cell, RefCell};
use std::rc::{Rc, Weak};

use nativeui::prelude::*;

use crate::core_ffi::{LineEnding, Pos, TextBuffer};

pub const TAB_WIDTH: usize = 4;
const FONT_SIZE: f32 = 14.0;
const SCROLLBAR: f32 = 12.0;
const CARET_BLINK_MS: u64 = 530;
/// Dimensions de repli tant que le backend n'a pas mesuré la police (tests).
const FALLBACK: CanvasMetrics = CanvasMetrics { char_width: 8.4, line_height: 20.0, ascent: 15.0 };

/// Raccourcis avec Ctrl/⌘ que l'éditeur garde pour lui.
const CAPTURED: &[&str] = &[
    "Primary+A", "Primary+C", "Primary+X", "Primary+V", "Primary+Z", "Primary+Shift+Z", "Primary+Y",
    "Primary+Left", "Primary+Right", "Primary+Shift+Left", "Primary+Shift+Right", "Primary+Up", "Primary+Down",
    "Primary+Home", "Primary+End", "Primary+Shift+Home", "Primary+Shift+End", "Primary+Backspace", "Primary+Delete",
    "Primary+Enter", "Primary+Shift+Enter",
];

#[derive(Clone, Copy)]
struct Palette {
    background: Color,
    text: Color,
    gutter_text: Color,
    gutter_current: Color,
    current_line: Color,
    selection: Color,
    selection_inactive: Color,
    caret: Color,
    scrollbar: Color,
    indent_guide: Color,
}

impl Palette {
    fn new(a: CanvasAppearance) -> Self {
        if a.dark {
            Self {
                background: Color::hex("#1e1e1e"),
                text: Color::hex("#d4d4d4"),
                gutter_text: Color::hex("#6e7681"),
                gutter_current: Color::hex("#cccccc"),
                current_line: Color::rgba(255, 255, 255, 10),
                selection: a.accent.with_alpha(90),
                selection_inactive: Color::rgba(255, 255, 255, 30),
                caret: Color::hex("#e8e8e8"),
                scrollbar: Color::rgba(255, 255, 255, 40),
                indent_guide: Color::rgba(255, 255, 255, 18),
            }
        } else {
            Self {
                background: Color::hex("#ffffff"),
                text: Color::hex("#1f1f1f"),
                gutter_text: Color::hex("#8c8c8c"),
                gutter_current: Color::hex("#1f1f1f"),
                current_line: Color::rgba(0, 0, 0, 10),
                selection: a.accent.with_alpha(70),
                selection_inactive: Color::rgba(0, 0, 0, 25),
                caret: Color::hex("#1f1f1f"),
                scrollbar: Color::rgba(0, 0, 0, 45),
                indent_guide: Color::rgba(0, 0, 0, 20),
            }
        }
    }
}

/// Ce que fait le glisser de la souris en cours.
#[derive(Clone, Copy, PartialEq)]
enum Drag {
    None,
    /// Sélection de texte ; `lines` : par lignes entières (gouttière, triple clic).
    Text { lines: bool, origin: Pos },
    /// Poignée de la barre de défilement (décalage du pointeur dans la poignée).
    Scrollbar(f32),
}

/// Classe de caractère pour les déplacements par mot.
#[derive(PartialEq, Clone, Copy)]
enum CharClass {
    Space,
    Word,
    Punct,
}

fn class(c: char) -> CharClass {
    if c.is_whitespace() {
        CharClass::Space
    } else if c.is_alphanumeric() || c == '_' {
        CharClass::Word
    } else {
        CharClass::Punct
    }
}

/// Colonne d'affichage de l'octet `byte` (tabulations développées).
pub fn display_col(line: &str, byte: usize) -> usize {
    let mut col = 0;
    for (i, c) in line.char_indices() {
        if i >= byte {
            break;
        }
        col = if c == '\t' { (col / TAB_WIDTH + 1) * TAB_WIDTH } else { col + 1 };
    }
    col
}

/// Octet le plus proche de la colonne d'affichage `target`.
pub fn byte_at_col(line: &str, target: usize) -> usize {
    let mut col = 0;
    for (i, c) in line.char_indices() {
        let next = if c == '\t' { (col / TAB_WIDTH + 1) * TAB_WIDTH } else { col + 1 };
        if target < next {
            // Plus près du début ou de la fin du caractère ?
            return if target - col <= (next - col) / 2 { i } else { i + c.len_utf8() };
        }
        col = next;
    }
    line.len()
}

/// Texte d'affichage des colonnes `[from, to)` (tabulations développées) et
/// colonne réelle de son premier caractère.
fn visible_slice(line: &str, from: usize, to: usize) -> (String, usize) {
    let mut out = String::new();
    let mut col = 0;
    let mut start = None;
    for c in line.chars() {
        let next = if c == '\t' { (col / TAB_WIDTH + 1) * TAB_WIDTH } else { col + 1 };
        if next > from && col < to {
            if start.is_none() {
                start = Some(col);
            }
            if c == '\t' {
                out.extend(std::iter::repeat_n(' ', next - col));
            } else {
                out.push(c);
            }
        }
        if col >= to {
            break;
        }
        col = next;
    }
    (out, start.unwrap_or(from))
}

fn leading_whitespace(line: &str) -> &str {
    &line[..line.len() - line.trim_start().len()]
}

struct State {
    buf: TextBuffer,
    cursor: Pos,
    anchor: Pos,
    /// Colonne visée par les déplacements verticaux.
    goal: Option<usize>,
    scroll_x: f32,
    scroll_y: f32,
    metrics: CanvasMetrics,
    palette: Palette,
    size: (f32, f32),
    focused: bool,
    caret_on: bool,
    drag: Drag,
    cursor_shape: CursorShape,
    /// La dernière modification était de la frappe (même pas d'annulation).
    typing: bool,
    /// Largeur de la plus longue ligne (colonnes), recalculée par version.
    widest: (u64, usize),
    last_version: u64,
}

impl State {
    fn m(&self) -> CanvasMetrics {
        if self.metrics.char_width > 0.0 { self.metrics } else { FALLBACK }
    }

    fn gutter_width(&self) -> f32 {
        let digits = self.buf.line_count().max(99).to_string().len();
        (digits as f32 + 2.0) * self.m().char_width + 8.0
    }

    fn text_x(&self) -> f32 {
        self.gutter_width() + 6.0
    }

    fn visible_lines(&self) -> usize {
        ((self.size.1 / self.m().line_height).floor() as usize).max(1)
    }

    fn line_len(&self, l: usize) -> usize {
        self.buf.line(l).len()
    }

    fn last_pos(&self) -> Pos {
        let l = self.buf.line_count() - 1;
        Pos::new(l, self.line_len(l))
    }

    fn selection(&self) -> (Pos, Pos) {
        if self.anchor <= self.cursor { (self.anchor, self.cursor) } else { (self.cursor, self.anchor) }
    }

    fn has_selection(&self) -> bool {
        self.anchor != self.cursor
    }

    fn widest(&mut self) -> usize {
        let v = self.buf.version();
        if self.widest.0 != v || self.widest.1 == 0 {
            let w = (0..self.buf.line_count()).map(|l| display_col(self.buf.line(l), usize::MAX)).max().unwrap_or(0);
            self.widest = (v, w.max(1));
        }
        self.widest.1
    }

    fn max_scroll_y(&self) -> f32 {
        // Comme les IDE : on peut faire défiler jusqu'à la dernière ligne en haut.
        (self.buf.line_count().saturating_sub(1)) as f32 * self.m().line_height
    }

    fn max_scroll_x(&mut self) -> f32 {
        let content = self.widest() as f32 * self.m().char_width + self.text_x() + SCROLLBAR + 40.0;
        (content - self.size.0).max(0.0)
    }

    fn clamp_scroll(&mut self) {
        let mx = self.max_scroll_x();
        self.scroll_x = self.scroll_x.clamp(0.0, mx);
        self.scroll_y = self.scroll_y.clamp(0.0, self.max_scroll_y());
    }

    /// Fait défiler pour garder le curseur visible.
    fn reveal_cursor(&mut self) {
        let m = self.m();
        let y = self.cursor.line as f32 * m.line_height;
        let h = self.size.1;
        if y < self.scroll_y {
            self.scroll_y = y;
        } else if y + m.line_height > self.scroll_y + h {
            self.scroll_y = y + m.line_height - h;
        }
        let x = display_col(self.buf.line(self.cursor.line), self.cursor.column) as f32 * m.char_width;
        let view = self.size.0 - self.text_x() - SCROLLBAR;
        let margin = 4.0 * m.char_width;
        if x < self.scroll_x + margin {
            self.scroll_x = (x - margin).max(0.0);
        } else if view > margin * 2.0 && x > self.scroll_x + view - margin {
            self.scroll_x = x - view + margin;
        }
        self.clamp_scroll();
    }

    /// Position du texte sous le point `(x, y)` du canvas.
    fn hit(&self, x: f32, y: f32) -> Pos {
        let m = self.m();
        let line = ((y + self.scroll_y) / m.line_height).floor();
        if line < 0.0 {
            return Pos::new(0, 0);
        }
        let line = line as usize;
        if line >= self.buf.line_count() {
            return self.last_pos();
        }
        let col = ((x - self.text_x() + self.scroll_x) / m.char_width).max(0.0);
        // Arrondi au bord de caractère le plus proche.
        let text = self.buf.line(line);
        let c = col.floor() as usize;
        let mut b = byte_at_col(text, c);
        if col - c as f32 >= 0.5 && b < text.len() && display_col(text, b) <= c {
            b = next_char(text, b);
        }
        Pos::new(line, b)
    }

    fn set_cursor(&mut self, p: Pos, extend: bool) {
        self.cursor = p;
        if !extend {
            self.anchor = p;
        }
        self.typing = false;
    }

    fn goal_col(&mut self) -> usize {
        let g = self.goal.unwrap_or_else(|| display_col(self.buf.line(self.cursor.line), self.cursor.column));
        self.goal = Some(g);
        g
    }

    // ── Déplacements ──

    fn left(&self, p: Pos, word: bool) -> Pos {
        if p.column == 0 {
            return if p.line == 0 { p } else { Pos::new(p.line - 1, self.line_len(p.line - 1)) };
        }
        let text = self.buf.line(p.line);
        if !word {
            return Pos::new(p.line, prev_char(text, p.column));
        }
        let before: Vec<(usize, char)> = text[..p.column].char_indices().collect();
        let mut i = before.len();
        while i > 0 && class(before[i - 1].1) == CharClass::Space {
            i -= 1;
        }
        if i > 0 {
            let k = class(before[i - 1].1);
            while i > 0 && class(before[i - 1].1) == k {
                i -= 1;
            }
        }
        Pos::new(p.line, before.get(i).map(|x| x.0).unwrap_or(0))
    }

    fn right(&self, p: Pos, word: bool) -> Pos {
        let text = self.buf.line(p.line);
        if p.column >= text.len() {
            return if p.line + 1 >= self.buf.line_count() { p } else { Pos::new(p.line + 1, 0) };
        }
        if !word {
            return Pos::new(p.line, next_char(text, p.column));
        }
        let mut it = text[p.column..].char_indices().peekable();
        while matches!(it.peek(), Some((_, c)) if class(*c) == CharClass::Space) {
            it.next();
        }
        if let Some(&(_, c)) = it.peek() {
            let k = class(c);
            while matches!(it.peek(), Some((_, c)) if class(*c) == k) {
                it.next();
            }
        }
        Pos::new(p.line, it.peek().map(|(i, _)| p.column + i).unwrap_or(text.len()))
    }

    fn vertical(&mut self, delta: isize) -> Pos {
        let goal = self.goal_col();
        let last = self.buf.line_count() as isize - 1;
        let target = self.cursor.line as isize + delta;
        if target < 0 {
            return Pos::new(0, 0);
        }
        if target > last {
            return self.last_pos();
        }
        let l = target as usize;
        Pos::new(l, byte_at_col(self.buf.line(l), goal))
    }

    fn word_at(&self, p: Pos) -> (Pos, Pos) {
        let text = self.buf.line(p.line);
        let chars: Vec<(usize, char)> = text.char_indices().collect();
        let i = chars.iter().position(|(b, _)| *b >= p.column).unwrap_or(chars.len());
        let probe = if i < chars.len() { i } else if i > 0 { i - 1 } else { return (p, p) };
        let k = class(chars[probe].1);
        let mut s = probe;
        while s > 0 && class(chars[s - 1].1) == k {
            s -= 1;
        }
        let mut e = probe;
        while e < chars.len() && class(chars[e].1) == k {
            e += 1;
        }
        let end = chars.get(e).map(|x| x.0).unwrap_or(text.len());
        (Pos::new(p.line, chars[s].0), Pos::new(p.line, end))
    }

    fn line_span(&self, line: usize) -> (Pos, Pos) {
        if line + 1 < self.buf.line_count() {
            (Pos::new(line, 0), Pos::new(line + 1, 0))
        } else {
            (Pos::new(line, 0), Pos::new(line, self.line_len(line)))
        }
    }

    // ── Modifications ──

    /// Remplace la sélection par `text`.
    fn insert(&mut self, text: &str, typing: bool) {
        let continues = typing && self.typing && !self.has_selection();
        // Un nouveau mot après une espace commence un nouveau pas d'annulation.
        let breaks_word = text.chars().all(char::is_whitespace);
        if !continues || breaks_word {
            self.buf.undo_boundary();
        }
        let (a, b) = self.selection();
        let end = self.buf.replace(a, b, text);
        self.cursor = end;
        self.anchor = end;
        self.goal = None;
        self.typing = typing;
    }

    fn delete_range(&mut self, a: Pos, b: Pos) {
        if a == b {
            return;
        }
        self.buf.undo_boundary();
        self.buf.replace(a, b, "");
        let p = a.min(b);
        self.cursor = p;
        self.anchor = p;
        self.goal = None;
        self.typing = false;
    }

    fn newline(&mut self) {
        let line = self.buf.line(self.cursor.line).to_string();
        let mut indent = leading_whitespace(&line).to_string();
        if indent.len() > self.cursor.column {
            indent.truncate(self.cursor.column);
        }
        let before = line[..self.cursor.column.min(line.len())].trim_end();
        let after = line[self.cursor.column.min(line.len())..].trim_start();
        let opens = before.ends_with(['{', '(', '[', ':']);
        let unit = if indent.contains('\t') { "\t".to_string() } else { " ".repeat(TAB_WIDTH) };
        let mut text = format!("\n{indent}");
        if opens {
            text.push_str(&unit);
        }
        let closes = opens && after.starts_with(['}', ')', ']']);
        self.buf.undo_boundary();
        let (a, b) = self.selection();
        let caret = self.buf.replace(a, b, &text);
        if closes {
            self.buf.replace(caret, caret, &format!("\n{indent}"));
        }
        self.cursor = caret;
        self.anchor = caret;
        self.goal = None;
        self.typing = false;
    }

    /// Lignes couvertes par la sélection (sans la dernière si la sélection
    /// s'arrête en colonne 0).
    fn selected_lines(&self) -> std::ops::RangeInclusive<usize> {
        let (a, b) = self.selection();
        let last = if b.column == 0 && b.line > a.line { b.line - 1 } else { b.line };
        a.line..=last
    }

    fn indent(&mut self, outdent: bool) {
        if !outdent && !(self.has_selection() && self.anchor.line != self.cursor.line) {
            let col = display_col(self.buf.line(self.cursor.line), self.cursor.column);
            let n = TAB_WIDTH - col % TAB_WIDTH;
            self.insert(&" ".repeat(n), false);
            self.buf.undo_boundary();
            return;
        }
        self.buf.undo_boundary();
        let lines = self.selected_lines();
        let (mut ca, mut cc) = (self.anchor, self.cursor);
        for l in lines {
            let text = self.buf.line(l);
            let delta: isize = if outdent {
                let ws = leading_whitespace(text);
                let n = if ws.starts_with('\t') { 1 } else { ws.len().min(TAB_WIDTH) };
                if n == 0 {
                    continue;
                }
                self.buf.replace(Pos::new(l, 0), Pos::new(l, n), "");
                -(n as isize)
            } else {
                if text.is_empty() {
                    continue;
                }
                self.buf.replace(Pos::new(l, 0), Pos::new(l, 0), &" ".repeat(TAB_WIDTH));
                TAB_WIDTH as isize
            };
            for p in [&mut ca, &mut cc] {
                if p.line == l {
                    p.column = (p.column as isize + delta).max(0) as usize;
                }
            }
        }
        self.buf.undo_boundary();
        self.anchor = ca;
        self.cursor = cc;
        self.typing = false;
    }

    fn undo(&mut self, redo: bool) {
        let p = if redo { self.buf.redo() } else { self.buf.undo() };
        if let Some(p) = p {
            self.cursor = p;
            self.anchor = p;
            self.goal = None;
            self.typing = false;
        }
    }
}

fn prev_char(s: &str, i: usize) -> usize {
    s[..i].char_indices().next_back().map(|(b, _)| b).unwrap_or(0)
}

fn next_char(s: &str, i: usize) -> usize {
    s[i..].chars().next().map(|c| i + c.len_utf8()).unwrap_or(s.len())
}

/// Éditeur de code (une instance par document).
pub struct CodeEditor {
    pub canvas: Canvas,
    st: RefCell<State>,
    blink: Timer,
    /// Le texte a changé (frappe, collage, annulation…).
    pub edited: Signal<()>,
    /// Le curseur a bougé : ligne et colonne (à partir de 1).
    pub cursor_moved: Signal<(usize, usize)>,
    weak: RefCell<Weak<CodeEditor>>,
    redraw_pending: Cell<bool>,
}

impl CodeEditor {
    pub fn new(text: &str) -> Rc<Self> {
        let canvas = Canvas::new();
        canvas.set_hexpand(true);
        canvas.set_vexpand(true);
        canvas.set_font(CanvasFont { family: FontFamily::Monospace, size: FONT_SIZE });
        canvas.set_cursor(CursorShape::Text);
        canvas.capture_shortcuts(CAPTURED);
        let buf = TextBuffer::new(text);
        let version = buf.version();
        let me = Rc::new(Self {
            canvas,
            st: RefCell::new(State {
                buf,
                cursor: Pos::default(),
                anchor: Pos::default(),
                goal: None,
                scroll_x: 0.0,
                scroll_y: 0.0,
                metrics: CanvasMetrics::default(),
                palette: Palette::new(CanvasAppearance::default()),
                size: (0.0, 0.0),
                focused: false,
                caret_on: true,
                drag: Drag::None,
                cursor_shape: CursorShape::Text,
                typing: false,
                widest: (u64::MAX, 0),
                last_version: version,
            }),
            blink: Timer::with_interval(CARET_BLINK_MS),
            edited: Signal::new(),
            cursor_moved: Signal::new(),
            weak: RefCell::new(Weak::new()),
            redraw_pending: Cell::new(false),
        });
        *me.weak.borrow_mut() = Rc::downgrade(&me);
        me.wire();
        me.redraw();
        me
    }

    fn wire(self: &Rc<Self>) {
        let c = &self.canvas;
        let w = Rc::downgrade(self);
        c.resized().connect(move |&(width, height)| {
            if let Some(me) = w.upgrade() {
                me.st.borrow_mut().size = (width, height);
                me.st.borrow_mut().clamp_scroll();
                me.redraw();
            }
        });
        let w = Rc::downgrade(self);
        c.metrics_changed().connect(move |m| {
            if let Some(me) = w.upgrade() {
                me.st.borrow_mut().metrics = *m;
                me.redraw();
            }
        });
        let w = Rc::downgrade(self);
        c.appearance_changed().connect(move |a| {
            if let Some(me) = w.upgrade() {
                me.st.borrow_mut().palette = Palette::new(*a);
                me.redraw();
            }
        });
        let w = Rc::downgrade(self);
        c.focus_changed().connect(move |&f| {
            if let Some(me) = w.upgrade() {
                me.st.borrow_mut().focused = f;
                me.st.borrow_mut().drag = Drag::None;
                if f {
                    me.restart_blink();
                } else {
                    me.blink.stop();
                }
                me.redraw();
            }
        });
        let w = Rc::downgrade(self);
        self.blink.timeout().connect(move |_| {
            if let Some(me) = w.upgrade() {
                let on = !me.st.borrow().caret_on;
                me.st.borrow_mut().caret_on = on;
                me.redraw();
            }
        });
        let w = Rc::downgrade(self);
        c.key_pressed().connect(move |k| {
            if let Some(me) = w.upgrade() {
                me.on_key(*k);
            }
        });
        let w = Rc::downgrade(self);
        c.text_input().connect(move |t| {
            if let Some(me) = w.upgrade() {
                me.on_text(t);
            }
        });
        let w = Rc::downgrade(self);
        c.pointer().connect(move |p| {
            if let Some(me) = w.upgrade() {
                me.on_pointer(*p);
            }
        });
        let w = Rc::downgrade(self);
        c.scrolled().connect(move |&(dx, dy)| {
            if let Some(me) = w.upgrade() {
                let mut st = me.st.borrow_mut();
                st.scroll_x += dx;
                st.scroll_y += dy;
                st.clamp_scroll();
                drop(st);
                me.redraw();
            }
        });
    }

    // ── API pour les onglets ──

    pub fn contents(&self) -> String {
        self.st.borrow().buf.contents()
    }

    pub fn modified(&self) -> bool {
        self.st.borrow().buf.modified()
    }

    pub fn mark_saved(&self) {
        let mut st = self.st.borrow_mut();
        st.buf.mark_saved();
        // La frappe suivante commence un nouveau pas d'annulation.
        st.buf.undo_boundary();
        st.typing = false;
    }

    pub fn line_count(&self) -> usize {
        self.st.borrow().buf.line_count()
    }

    pub fn line_ending(&self) -> LineEnding {
        self.st.borrow().buf.line_ending()
    }

    /// Ligne et colonne du curseur, à partir de 1 (colonne d'affichage).
    pub fn cursor(&self) -> (usize, usize) {
        let st = self.st.borrow();
        (st.cursor.line + 1, display_col(st.buf.line(st.cursor.line), st.cursor.column) + 1)
    }

    pub fn focus(&self) {
        self.canvas.set_focus();
    }

    /// Texte sélectionné (vide sans sélection).
    #[allow(dead_code)] // tests ; recherche et commandes à venir
    pub fn selected_text(&self) -> String {
        let st = self.st.borrow();
        let (a, b) = st.selection();
        st.buf.range(a, b)
    }

    // ── Entrées ──

    fn on_text(&self, text: &str) {
        let text: String = text.chars().filter(|c| !c.is_control() || *c == '\t').collect();
        if text.is_empty() {
            return;
        }
        self.st.borrow_mut().insert(&text, true);
        self.after_change(true);
    }

    fn on_key(&self, k: KeyEvent) {
        let Modifiers { primary, shift, alt: _ } = k.modifiers;
        let mut st = self.st.borrow_mut();
        let mut reveal = true;
        let keep_goal = matches!(k.key, Key::Up | Key::Down | Key::PageUp | Key::PageDown);
        match k.key {
            Key::Left | Key::Right => {
                let right = k.key == Key::Right;
                if st.has_selection() && !shift && !primary {
                    let (a, b) = st.selection();
                    st.set_cursor(if right { b } else { a }, false);
                } else {
                    let p = if right { st.right(st.cursor, primary) } else { st.left(st.cursor, primary) };
                    st.set_cursor(p, shift);
                }
            }
            Key::Up | Key::Down if primary => {
                // Ctrl+↑/↓ : fait défiler d'une ligne sans bouger le curseur.
                let lh = st.m().line_height;
                st.scroll_y += if k.key == Key::Up { -lh } else { lh };
                st.clamp_scroll();
                reveal = false;
            }
            Key::Up | Key::Down => {
                let p = st.vertical(if k.key == Key::Up { -1 } else { 1 });
                st.set_cursor(p, shift);
            }
            Key::PageUp | Key::PageDown => {
                let n = st.visible_lines().saturating_sub(1).max(1) as isize;
                let d = if k.key == Key::PageUp { -n } else { n };
                let p = st.vertical(d);
                st.scroll_y += d as f32 * st.m().line_height;
                st.set_cursor(p, shift);
            }
            Key::Home if primary => st.set_cursor(Pos::new(0, 0), shift),
            Key::End if primary => {
                let p = st.last_pos();
                st.set_cursor(p, shift);
            }
            Key::Home => {
                // Début « intelligent » : premier caractère non blanc, puis colonne 0.
                let first = leading_whitespace(st.buf.line(st.cursor.line)).len();
                let col = if st.cursor.column == first { 0 } else { first };
                let p = Pos::new(st.cursor.line, col);
                st.set_cursor(p, shift);
            }
            Key::End => {
                let p = Pos::new(st.cursor.line, st.line_len(st.cursor.line));
                st.set_cursor(p, shift);
            }
            Key::Backspace => {
                if st.has_selection() {
                    let (a, b) = st.selection();
                    st.delete_range(a, b);
                } else {
                    let p = st.left(st.cursor, primary);
                    let c = st.cursor;
                    st.delete_range(p, c);
                }
            }
            Key::Delete => {
                if st.has_selection() {
                    let (a, b) = st.selection();
                    st.delete_range(a, b);
                } else {
                    let p = st.right(st.cursor, primary);
                    let c = st.cursor;
                    st.delete_range(c, p);
                }
            }
            Key::Enter if primary => {
                // Ctrl+Entrée : nouvelle ligne sous la ligne courante (Maj : au-dessus).
                let l = st.cursor.line;
                let p = if shift { Pos::new(l, 0) } else { Pos::new(l, st.line_len(l)) };
                st.set_cursor(p, false);
                if shift {
                    let indent = leading_whitespace(st.buf.line(l)).to_string();
                    st.insert(&format!("{indent}\n"), false);
                    let p = Pos::new(l, indent.len());
                    st.set_cursor(p, false);
                } else {
                    st.newline();
                }
            }
            Key::Enter => st.newline(),
            Key::Tab => st.indent(shift),
            Key::Escape => {
                let c = st.cursor;
                st.set_cursor(c, false);
            }
            Key::Char('a') if primary => {
                st.anchor = Pos::new(0, 0);
                st.cursor = st.last_pos();
                reveal = false;
            }
            Key::Char('c') | Key::Char('x') if primary => {
                let cut = k.key == Key::Char('x');
                // Sans sélection : toute la ligne, comme les IDE.
                let (a, b) = if st.has_selection() { st.selection() } else { st.line_span(st.cursor.line) };
                let mut text = st.buf.range(a, b);
                if !st.has_selection() && !text.ends_with('\n') {
                    text.push('\n');
                }
                nativeui::clipboard::set_text(&text);
                if cut {
                    st.delete_range(a, b);
                } else {
                    reveal = false;
                }
            }
            Key::Char('v') if primary => {
                drop(st);
                let w = self.weak.borrow().clone();
                nativeui::clipboard::request_text(move |text| {
                    let (Some(me), Some(text)) = (w.upgrade(), text) else { return };
                    me.st.borrow_mut().insert(&text, false);
                    me.st.borrow_mut().buf.undo_boundary();
                    me.after_change(true);
                });
                return;
            }
            Key::Char('z') if primary => st.undo(shift),
            Key::Char('y') if primary => st.undo(true),
            _ => return,
        }
        if !keep_goal {
            st.goal = None;
        }
        drop(st);
        self.after_change(reveal);
    }

    fn on_pointer(&self, p: PointerEvent) {
        let mut st = self.st.borrow_mut();
        let in_gutter = p.x < st.gutter_width();
        let in_scrollbar = p.x >= st.size.0 - SCROLLBAR && st.max_scroll_y() > 0.0;
        match p.phase {
            PointerPhase::Down if p.button == MouseButton::Primary => {
                if in_scrollbar {
                    let (top, height) = thumb(&st);
                    let grab = if p.y >= top && p.y <= top + height {
                        p.y - top
                    } else {
                        // Clic hors de la poignée : elle saute sous le pointeur.
                        height / 2.0
                    };
                    st.drag = Drag::Scrollbar(grab);
                    scroll_to_thumb(&mut st, p.y - grab);
                    drop(st);
                    self.redraw();
                    return;
                }
                let pos = st.hit(p.x, p.y);
                if in_gutter || p.clicks >= 3 {
                    let (a, b) = st.line_span(pos.line);
                    let a = if p.modifiers.shift { st.anchor.min(a) } else { a };
                    st.anchor = a;
                    st.cursor = b;
                    st.drag = Drag::Text { lines: true, origin: Pos::new(pos.line, 0) };
                } else if p.clicks == 2 {
                    let (a, b) = st.word_at(pos);
                    st.anchor = a;
                    st.cursor = b;
                    st.drag = Drag::None;
                } else {
                    st.set_cursor(pos, p.modifiers.shift);
                    st.drag = Drag::Text { lines: false, origin: st.anchor };
                }
                st.goal = None;
                st.typing = false;
                drop(st);
                self.after_change(false);
            }
            PointerPhase::Move => {
                match st.drag {
                    Drag::Scrollbar(grab) if p.button == MouseButton::Primary => {
                        scroll_to_thumb(&mut st, p.y - grab);
                        drop(st);
                        self.redraw();
                    }
                    Drag::Text { lines, origin } if p.button == MouseButton::Primary => {
                        let pos = st.hit(p.x, p.y);
                        if lines {
                            let (a, b) = st.line_span(pos.line);
                            if pos.line >= origin.line {
                                st.anchor = Pos::new(origin.line, 0);
                                st.cursor = b;
                            } else {
                                st.anchor = st.line_span(origin.line).1;
                                st.cursor = a;
                            }
                        } else {
                            st.cursor = pos;
                        }
                        drop(st);
                        self.after_change(true);
                    }
                    _ => {
                        st.drag = if p.button == MouseButton::None { Drag::None } else { st.drag };
                        let shape = if in_gutter || in_scrollbar { CursorShape::Default } else { CursorShape::Text };
                        if shape != st.cursor_shape {
                            st.cursor_shape = shape;
                            self.canvas.set_cursor(shape);
                        }
                    }
                }
            }
            PointerPhase::Up => st.drag = Drag::None,
            _ => {}
        }
    }

    // ── Rendu ──

    fn restart_blink(&self) {
        self.st.borrow_mut().caret_on = true;
        if self.st.borrow().focused {
            self.blink.start();
        }
    }

    /// Après une commande : défilement, notifications, redessin.
    fn after_change(&self, reveal: bool) {
        let changed = {
            let mut st = self.st.borrow_mut();
            if reveal {
                st.reveal_cursor();
            }
            st.clamp_scroll();
            let v = st.buf.version();
            let changed = v != st.last_version;
            st.last_version = v;
            changed
        };
        self.restart_blink();
        self.redraw();
        if changed {
            self.edited.emit(&());
        }
        let c = self.cursor();
        self.cursor_moved.emit(&c);
    }

    /// Reconstruit la liste de dessin de la zone visible.
    pub fn redraw(&self) {
        if self.redraw_pending.replace(true) {
            return;
        }
        let ops = self.render();
        self.redraw_pending.set(false);
        self.canvas.draw(ops);
        let st = self.st.borrow();
        let m = st.m();
        let x = st.text_x() + display_col(st.buf.line(st.cursor.line), st.cursor.column) as f32 * m.char_width - st.scroll_x;
        let y = st.cursor.line as f32 * m.line_height - st.scroll_y;
        self.canvas.set_caret_rect(x, y, 2.0, m.line_height);
    }

    fn render(&self) -> Vec<DrawOp> {
        let st = self.st.borrow();
        let m = st.m();
        let pal = st.palette;
        let (w, h) = st.size;
        let (w, h) = if w > 0.0 { (w, h) } else { (800.0, 600.0) };
        let mut ops = Vec::with_capacity(256);
        ops.push(DrawOp::Rect { x: 0.0, y: 0.0, width: w, height: h, color: pal.background });

        let gutter = st.gutter_width();
        let text_x = st.text_x();
        let lh = m.line_height;
        let first = (st.scroll_y / lh).floor().max(0.0) as usize;
        let last = ((st.scroll_y + h) / lh).ceil() as usize;
        let last = last.min(st.buf.line_count());
        let col_from = (st.scroll_x / m.char_width).floor() as usize;
        let col_to = col_from + ((w - text_x) / m.char_width).ceil() as usize + 2;
        let (sa, sb) = st.selection();
        let has_sel = st.has_selection();

        for l in first..last {
            let y = l as f32 * lh - st.scroll_y;
            let text = st.buf.line(l);

            // Ligne courante (sans sélection).
            if l == st.cursor.line && !has_sel {
                ops.push(DrawOp::Rect { x: gutter, y, width: w - gutter, height: lh, color: pal.current_line });
            }

            // Sélection sur cette ligne.
            if has_sel && l >= sa.line && l <= sb.line {
                let c0 = if l == sa.line { display_col(text, sa.column) } else { 0 };
                let c1 = if l == sb.line { display_col(text, sb.column) } else { display_col(text, usize::MAX) + 1 };
                if c1 > c0 {
                    let x0 = text_x + c0 as f32 * m.char_width - st.scroll_x;
                    let x1 = text_x + c1 as f32 * m.char_width - st.scroll_x;
                    let x0 = x0.max(gutter);
                    if x1 > x0 {
                        let color = if st.focused { pal.selection } else { pal.selection_inactive };
                        ops.push(DrawOp::Rect { x: x0, y, width: x1 - x0, height: lh, color });
                    }
                }
            }

            // Guides d'indentation.
            let indent = display_col(text, leading_whitespace(text).len());
            let mut g = TAB_WIDTH;
            while g < indent {
                let x = text_x + g as f32 * m.char_width - st.scroll_x;
                if x > gutter {
                    ops.push(DrawOp::Rect { x, y, width: 1.0, height: lh, color: pal.indent_guide });
                }
                g += TAB_WIDTH;
            }

            // Texte visible.
            let (slice, start) = visible_slice(text, col_from, col_to);
            if !slice.trim_end().is_empty() {
                let x = text_x + start as f32 * m.char_width - st.scroll_x;
                ops.push(DrawOp::Text { x, y, text: slice, color: pal.text, bold: false, italic: false });
            }
        }

        // Gouttière (par-dessus le texte défilé horizontalement).
        ops.push(DrawOp::Rect { x: 0.0, y: 0.0, width: gutter, height: h, color: pal.background });
        for l in first..last {
            let y = l as f32 * lh - st.scroll_y;
            let n = (l + 1).to_string();
            let x = gutter - (n.len() as f32 + 1.0) * m.char_width;
            let color = if l == st.cursor.line { pal.gutter_current } else { pal.gutter_text };
            ops.push(DrawOp::Text { x, y, text: n, color, bold: false, italic: false });
        }

        // Curseur.
        if st.focused && st.caret_on {
            let y = st.cursor.line as f32 * lh - st.scroll_y;
            let x = text_x + display_col(st.buf.line(st.cursor.line), st.cursor.column) as f32 * m.char_width - st.scroll_x;
            if x >= gutter && y + lh > 0.0 && y < h {
                ops.push(DrawOp::Rect { x: x.round() - 1.0, y, width: 2.0, height: lh, color: pal.caret });
            }
        }

        // Barre de défilement verticale (poignée seule, comme les barres
        // superposées de l'OS).
        if st.max_scroll_y() > 0.0 {
            let (top, height) = thumb(&st);
            ops.push(DrawOp::Rect { x: w - SCROLLBAR + 3.0, y: top, width: SCROLLBAR - 6.0, height, color: pal.scrollbar });
        }
        ops
    }
}

/// Position et hauteur de la poignée de défilement.
fn thumb(st: &State) -> (f32, f32) {
    let h = if st.size.1 > 0.0 { st.size.1 } else { 600.0 };
    let total = st.max_scroll_y() + h;
    let height = (h * h / total).clamp(24.0_f32.min(h), h);
    let top = if st.max_scroll_y() > 0.0 { st.scroll_y / st.max_scroll_y() * (h - height) } else { 0.0 };
    (top, height)
}

fn scroll_to_thumb(st: &mut State, top: f32) {
    let h = if st.size.1 > 0.0 { st.size.1 } else { 600.0 };
    let (_, height) = thumb(st);
    let range = (h - height).max(1.0);
    st.scroll_y = (top / range).clamp(0.0, 1.0) * st.max_scroll_y();
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::headless_app;
    use nativeui_platform::{KeyEvent as K, UiEvent};

    fn key(k: Key) -> K {
        K { key: k, modifiers: Modifiers::default() }
    }
    fn ctrl(k: Key) -> K {
        K { key: k, modifiers: Modifiers { primary: true, ..Default::default() } }
    }
    fn shift(k: Key) -> K {
        K { key: k, modifiers: Modifiers { shift: true, ..Default::default() } }
    }

    #[test]
    fn columns_expand_tabs() {
        assert_eq!(display_col("\tab", 1), 4);
        assert_eq!(display_col("a\tb", 2), 4);
        assert_eq!(byte_at_col("\tab", 4), 1);
        assert_eq!(byte_at_col("\tab", 1), 0);
        assert_eq!(byte_at_col("\tab", 3), 1);
        assert_eq!(byte_at_col("é", 1), 2);
        assert_eq!(visible_slice("\tx", 2, 10), ("    x".to_string(), 0));
        assert_eq!(visible_slice("abcdef", 2, 4), ("cd".to_string(), 2));
    }

    #[test]
    fn typing_moving_and_undo() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("fn main() {\n}\n");
        let id = ed.canvas.widget_id();
        let edits = Rc::new(Cell::new(0));
        let e2 = edits.clone();
        ed.edited.connect(move |_| e2.set(e2.get() + 1));

        // Fin de la première ligne, Entrée : indentation ajoutée après « { ».
        b.fire(UiEvent::KeyPressed(id, key(Key::End)));
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        b.fire(UiEvent::TextInput(id, "let x".into()));
        b.fire(UiEvent::TextInput(id, " = 1;".into()));
        assert_eq!(ed.contents(), "fn main() {\n    let x = 1;\n}\n");
        assert_eq!(ed.cursor(), (2, 15));
        assert!(ed.modified());
        assert!(edits.get() >= 3);

        // Ctrl+Retour arrière supprime le mot précédent.
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Backspace)));
        assert_eq!(ed.contents(), "fn main() {\n    let x = 1\n}\n");

        // Annuler revient pas à pas jusqu'au texte d'origine.
        for _ in 0..6 {
            b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('z'))));
        }
        assert_eq!(ed.contents(), "fn main() {\n}\n");
        assert!(!ed.modified());
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('y'))));
        assert!(ed.modified());
    }

    #[test]
    fn selection_clipboard_and_indent() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("alpha beta\ngamma\n");
        let id = ed.canvas.widget_id();

        b.fire(UiEvent::KeyPressed(id, shift(Key::End)));
        assert_eq!(ed.selected_text(), "alpha beta");
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('x'))));
        assert_eq!(ed.contents(), "\ngamma\n");
        b.fire(UiEvent::KeyPressed(id, key(Key::Down)));
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('v'))));
        assert_eq!(ed.contents(), "\nalpha betagamma\n");

        // Tab sur plusieurs lignes : indentation ; Maj+Tab : retrait.
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('a'))));
        b.fire(UiEvent::KeyPressed(id, key(Key::Tab)));
        assert_eq!(ed.contents(), "\n    alpha betagamma\n");
        b.fire(UiEvent::KeyPressed(id, shift(Key::Tab)));
        assert_eq!(ed.contents(), "\nalpha betagamma\n");
    }

    #[test]
    fn mouse_selects_words_and_lines() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("hello world\nsecond\n");
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::CanvasResized(id, 600.0, 400.0));
        let (tx, cw, lh) = {
            let st = ed.st.borrow();
            (st.text_x(), st.m().char_width, st.m().line_height)
        };
        let at = |col: f32, line: f32, clicks: u8, phase: PointerPhase| PointerEvent {
            phase,
            x: tx + col * cw + 1.0,
            y: line * lh + 2.0,
            button: MouseButton::Primary,
            clicks,
            modifiers: Modifiers::default(),
        };
        b.fire(UiEvent::Pointer(id, at(7.0, 0.0, 2, PointerPhase::Down)));
        assert_eq!(ed.selected_text(), "world");
        b.fire(UiEvent::Pointer(id, at(1.0, 1.0, 3, PointerPhase::Down)));
        assert_eq!(ed.selected_text(), "second\n");
        // Glisser du début de la ligne 1 à la colonne 5.
        b.fire(UiEvent::Pointer(id, at(0.0, 0.0, 1, PointerPhase::Down)));
        b.fire(UiEvent::Pointer(id, at(5.0, 0.0, 0, PointerPhase::Move)));
        b.fire(UiEvent::Pointer(id, at(5.0, 0.0, 0, PointerPhase::Up)));
        assert_eq!(ed.selected_text(), "hello");
        assert!(!ed.canvas.ops().is_empty());
    }
}
