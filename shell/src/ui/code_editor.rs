//! Vue éditeur de code, dessinée sur le `Canvas` de NativeUI au-dessus du
//! tampon de texte du Core (`eu::text::TextBuffer`).
//!
//! Elle gère curseur, sélection, défilement, gouttière des numéros de ligne,
//! annuler/rétablir, presse-papiers et indentation. Les couleurs suivent le
//! thème (sombre ou clair) et l'accent du système. La coloration syntaxique
//! vient des grammaires des Mods de langage ([`crate::highlight`]) ; les
//! diagnostics (soulignés) et la complétion, de leurs serveurs de langage.
//!
//! Le texte est supposé à chasse fixe : une colonne par caractère, tabulations
//! sur des taquets de [`TAB_WIDTH`].

use std::cell::{Cell, RefCell};
use std::rc::{Rc, Weak};

use nativeui::prelude::*;

use super::find::{self, FindOptions};
use crate::core_ffi::{LineEnding, Pos, TextBuffer};
use crate::highlight::{Grammar, Highlighter, Span, Token};
use crate::lsp::{self, CompletionItem, Severity};

pub const TAB_WIDTH: usize = 4;

/// Commandes d'édition des menus (barre de menus, menu contextuel).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum EditCommand {
    Undo,
    Redo,
    Cut,
    Copy,
    Paste,
    SelectAll,
}
const SCROLLBAR: f32 = 12.0;
const CARET_BLINK_MS: u64 = 530;
/// Dimensions de repli tant que le backend n'a pas mesuré la police (tests).
const FALLBACK: CanvasMetrics = CanvasMetrics { char_width: 8.4, line_height: 20.0, ascent: 15.0 };

/// Raccourcis avec Ctrl/⌘ que l'éditeur garde pour lui.
/// Reconnaît une ligne qui déclare un point d'entrée (icône ▶).
pub type RunMarker = Rc<dyn Fn(&str) -> bool>;

const CAPTURED: &[&str] = &[
    "Primary+A", "Primary+C", "Primary+X", "Primary+V", "Primary+Z", "Primary+Shift+Z", "Primary+Y",
    "Primary+Left", "Primary+Right", "Primary+Shift+Left", "Primary+Shift+Right", "Primary+Up", "Primary+Down",
    "Primary+Home", "Primary+End", "Primary+Shift+Home", "Primary+Shift+End", "Primary+Backspace", "Primary+Delete",
    "Primary+Enter", "Primary+Shift+Enter", "Primary+Space",
    // Options de la barre de recherche (casse, mot entier, expression régulière).
    "Alt+C", "Alt+W", "Alt+R",
];
/// Lignes visibles de la liste de complétion.
const COMPLETION_ROWS: usize = 10;
/// Attente avant d'afficher la documentation sous le pointeur.
const HOVER_DELAY_MS: u64 = 550;
const HOVER_MAX_LINES: usize = 14;
/// Pause de frappe avant de demander une proposition à l'IA.
const INLINE_DELAY_MS: u64 = 280;
/// Paires fermées automatiquement à la frappe.
const PAIRS: &[(char, char)] = &[('(', ')'), ('[', ']'), ('{', '}'), ('"', '"'), ('\'', '\'')];

#[derive(Clone, Copy)]
struct Palette {
    background: Color,
    text: Color,
    gutter_text: Color,
    gutter_current: Color,
    /// Icône ▶ des lignes lançables.
    run: Color,
    current_line: Color,
    selection: Color,
    selection_inactive: Color,
    caret: Color,
    scrollbar: Color,
    indent_guide: Color,
    /// Couleurs des classes de la grammaire, dans l'ordre de [`token_index`].
    tokens: [Color; 13],
    error: Color,
    warning: Color,
    info: Color,
    popup: Color,
    popup_border: Color,
    popup_selected: Color,
    dim: Color,
    occurrence: Color,
    brace: Color,
    /// Occurrences de la recherche ; occurrence courante (cadre).
    find_match: Color,
    find_current: Color,
}

fn token_index(t: Token) -> usize {
    match t {
        Token::Comment => 0,
        Token::String => 1,
        Token::Number => 2,
        Token::Keyword => 3,
        Token::Constant => 4,
        Token::Tag => 5,
        Token::Attribute => 6,
        Token::Property => 7,
        Token::Type => 8,
        Token::Function => 9,
        Token::Variable => 10,
        Token::Operator => 11,
        Token::Punctuation => 12,
    }
}

fn hexes(h: [&str; 13]) -> [Color; 13] {
    h.map(Color::hex)
}

/// Propriétés `--editor-*` et `--syntax-*` de la feuille de style, dans
/// l'ordre de [`token_index`] pour la coloration.
const SYNTAX_VARS: [&str; 13] = [
    "--syntax-comment",
    "--syntax-string",
    "--syntax-number",
    "--syntax-keyword",
    "--syntax-constant",
    "--syntax-tag",
    "--syntax-attribute",
    "--syntax-property",
    "--syntax-type",
    "--syntax-function",
    "--syntax-variable",
    "--syntax-operator",
    "--syntax-punctuation",
];

impl Palette {
    /// Couleurs de la feuille de style (ui/europaide.nuis, thème de
    /// l'utilisateur) ; celles qu'elle ne donne pas restent par défaut.
    fn styled(a: CanvasAppearance, w: &impl WidgetExt) -> Self {
        let mut p = Self::new(a);
        let set = |field: &mut Color, name: &str| {
            if let Some(c) = w.style_color(name) {
                *field = c;
            }
        };
        set(&mut p.background, "--editor-background");
        set(&mut p.text, "--editor-text");
        set(&mut p.gutter_text, "--editor-gutter-text");
        set(&mut p.gutter_current, "--editor-gutter-current");
        set(&mut p.run, "--editor-run");
        set(&mut p.current_line, "--editor-current-line");
        set(&mut p.selection, "--editor-selection");
        set(&mut p.selection_inactive, "--editor-selection-inactive");
        set(&mut p.caret, "--editor-caret");
        set(&mut p.scrollbar, "--editor-scrollbar");
        set(&mut p.indent_guide, "--editor-indent-guide");
        set(&mut p.error, "--editor-error");
        set(&mut p.warning, "--editor-warning");
        set(&mut p.info, "--editor-info");
        set(&mut p.popup, "--editor-popup");
        set(&mut p.popup_border, "--editor-popup-border");
        set(&mut p.popup_selected, "--editor-popup-selected");
        set(&mut p.dim, "--editor-dim");
        set(&mut p.occurrence, "--editor-occurrence");
        set(&mut p.brace, "--editor-brace");
        set(&mut p.find_match, "--editor-find-match");
        set(&mut p.find_current, "--editor-find-current");
        for (i, name) in SYNTAX_VARS.iter().enumerate() {
            set(&mut p.tokens[i], name);
        }
        p
    }

    /// Couleurs par défaut, sans feuille de style.
    fn new(a: CanvasAppearance) -> Self {
        if a.dark {
            Self {
                background: Color::hex("#1e1e1e"),
                text: Color::hex("#d4d4d4"),
                gutter_text: Color::hex("#6e7681"),
                gutter_current: Color::hex("#cccccc"),
                run: Color::hex("#57a64a"),
                current_line: Color::rgba(255, 255, 255, 10),
                selection: a.accent.with_alpha(90),
                selection_inactive: Color::rgba(255, 255, 255, 30),
                caret: Color::hex("#e8e8e8"),
                scrollbar: Color::rgba(255, 255, 255, 40),
                indent_guide: Color::rgba(255, 255, 255, 18),
                tokens: hexes([
                    "#6a9955", "#ce9178", "#b5cea8", "#c586c0", "#569cd6", "#569cd6", "#9cdcfe", "#9cdcfe", "#d7ba7d",
                    "#dcdcaa", "#9cdcfe", "#d4d4d4", "#808080",
                ]),
                error: Color::hex("#f14c4c"),
                warning: Color::hex("#cca700"),
                info: Color::hex("#3794ff"),
                popup: Color::hex("#252526"),
                popup_border: Color::hex("#454545"),
                popup_selected: a.accent.with_alpha(110),
                dim: Color::hex("#8b949e"),
                occurrence: Color::rgba(255, 255, 255, 22),
                brace: Color::rgba(90, 160, 255, 70),
                find_match: Color::rgba(234, 92, 0, 85),
                find_current: Color::hex("#f0a040"),
            }
        } else {
            Self {
                background: Color::hex("#ffffff"),
                text: Color::hex("#1f1f1f"),
                gutter_text: Color::hex("#8c8c8c"),
                gutter_current: Color::hex("#1f1f1f"),
                run: Color::hex("#3a8f2c"),
                current_line: Color::rgba(0, 0, 0, 10),
                selection: a.accent.with_alpha(70),
                selection_inactive: Color::rgba(0, 0, 0, 25),
                caret: Color::hex("#1f1f1f"),
                scrollbar: Color::rgba(0, 0, 0, 45),
                indent_guide: Color::rgba(0, 0, 0, 20),
                tokens: hexes([
                    "#008000", "#a31515", "#098658", "#af00db", "#0000ff", "#800000", "#e50000", "#0451a5", "#267f99",
                    "#795e26", "#001080", "#000000", "#6e7781",
                ]),
                error: Color::hex("#e51400"),
                warning: Color::hex("#bf8803"),
                info: Color::hex("#1a85ff"),
                popup: Color::hex("#f8f8f8"),
                popup_border: Color::hex("#c8c8c8"),
                popup_selected: a.accent.with_alpha(70),
                dim: Color::hex("#6e7781"),
                occurrence: Color::rgba(0, 0, 0, 18),
                brace: Color::rgba(40, 110, 230, 55),
                find_match: Color::rgba(255, 150, 50, 95),
                find_current: Color::hex("#c86400"),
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
    /// Première ligne modifiée depuis le dernier rendu (coloration).
    dirty_from: usize,
    /// Diagnostics du serveur de langage, triés.
    marks: Vec<Mark>,
    completion: Option<Completion>,
    /// Points d'arrêt (lignes, à partir de 0) et ligne où le débogueur est arrêté.
    breakpoints: Vec<usize>,
    exec_line: Option<usize>,
    /// Reconnaît les lignes lançables (`main`) : icône ▶ dans la gouttière.
    run_marker: Option<RunMarker>,
    hover: Option<Hover>,
    /// Position du pointeur au-dessus du texte (survol en attente).
    hover_probe: Option<Pos>,
    /// Proposition de l'IA au curseur (texte fantôme, Tab pour accepter).
    ghost: Option<Ghost>,
    /// Curseurs supplémentaires (le principal est `anchor`/`cursor`).
    extra: Vec<Sel>,
    /// Barre de recherche ouverte.
    find: Option<FindBar>,
    /// Options et motif de la dernière recherche (F3 barre fermée).
    last_find: Option<(String, FindOptions)>,
    /// Blocs pliés : (ligne d'en-tête, restée visible ; dernière ligne
    /// cachée), triés par en-tête.
    folds: Vec<(usize, usize)>,
    /// Lignes cachées par les plis : intervalles fusionnés, triés.
    hidden: Vec<(usize, usize)>,
}

/// Texte proposé par l'IA, affiché en gris au curseur sans être inséré.
#[derive(Clone, Debug, PartialEq)]
pub struct Ghost {
    pub at: Pos,
    pub text: String,
}

impl Ghost {
    /// Lignes ajoutées sous la ligne du curseur.
    fn extra_lines(&self) -> usize {
        self.text.matches('\n').count()
    }
}

/// Diagnostic placé dans le texte (positions en octets).
#[derive(Clone, Debug, PartialEq)]
pub struct Mark {
    pub start: Pos,
    pub end: Pos,
    pub severity: Severity,
    pub message: String,
}

/// Liste de complétion ouverte.
struct Completion {
    items: Vec<CompletionItem>,
    /// Indices des éléments retenus par le filtre, dans l'ordre affiché.
    shown: Vec<usize>,
    selected: usize,
    /// Première ligne visible de la liste.
    top: usize,
    /// Début du mot complété.
    start: Pos,
    /// Liste de choix (actions rapides) : pas de filtrage ni d'insertion,
    /// le choix est signalé par `choice_made`.
    choice: bool,
    /// Choix multiple (cases à cocher, Espace) : signalé par `choices_checked`.
    checked: Option<Vec<bool>>,
    /// Liste incomplète (`isIncomplete`) : la frappe redemande au serveur.
    incomplete: bool,
}

impl Completion {
    /// Liste visible : quand plus rien ne correspond, elle reste ouverte mais
    /// cachée tant que le curseur est dans le mot (Retour arrière la ramène).
    fn visible(&self) -> bool {
        !self.shown.is_empty()
    }
}

thread_local! {
    /// Éléments choisis récemment (le plus récent d'abord), tous éditeurs
    /// confondus : ils remontent en tête de liste.
    static RECENT: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
}

fn note_recent(label: &str) {
    RECENT.with(|r| {
        let mut r = r.borrow_mut();
        r.retain(|l| l != label);
        r.insert(0, label.to_string());
        r.truncate(64);
    });
}

fn recent_rank(label: &str) -> usize {
    RECENT.with(|r| r.borrow().iter().position(|l| l == label).unwrap_or(usize::MAX))
}

/// Mot du fichier proposé par la complétion (genre LSP « Text »).
const LOCAL_WORD_KIND: u64 = 1;

/// Mots du texte (identifiants d'au moins 3 caractères), les plus proches de
/// `around` d'abord, sans doublon.
fn buffer_words(buf: &TextBuffer, around: usize, skip: &str) -> Vec<String> {
    let n = buf.line_count();
    let mut seen = std::collections::HashSet::new();
    let mut out = Vec::new();
    let mut lines = Vec::with_capacity(n.min(4001));
    lines.push(around.min(n.saturating_sub(1)));
    for d in 1..=2000 {
        if around >= d {
            lines.push(around - d);
        }
        if around + d < n {
            lines.push(around + d);
        }
    }
    for l in lines {
        if l >= n {
            continue;
        }
        let line = buf.line(l);
        let mut word = String::new();
        for ch in line.chars().chain(std::iter::once(' ')) {
            if ch.is_alphanumeric() || ch == '_' || ch == '$' {
                word.push(ch);
                continue;
            }
            if word.chars().count() >= 3 && !word.starts_with(|c: char| c.is_ascii_digit()) && word != skip && seen.insert(word.clone()) {
                out.push(std::mem::take(&mut word));
                if out.len() >= 2000 {
                    return out;
                }
            }
            word.clear();
        }
    }
    out
}

fn local_word(w: String) -> CompletionItem {
    CompletionItem { filter: w.clone(), sort: String::new(), insert: w.clone(), label: w, detail: String::new(), kind: LOCAL_WORD_KIND, snippet: false, edit: None }
}

/// Repère du genre d'un élément de complétion (colonne de gauche).
fn kind_marker(kind: u64) -> &'static str {
    match kind {
        2..=4 => "ƒ",
        5 | 10 => "◇",
        6 => "v",
        7 | 22 => "C",
        8 => "I",
        9 | 19 => "▤",
        13 | 20 => "E",
        14 => "k",
        15 => "⌁",
        21 => "π",
        1 => "≡",
        _ => " ",
    }
}

/// Place de la liste ouverte, en pixels du canvas.
#[derive(Clone, Copy, Debug)]
struct PopupGeometry {
    x: f32,
    y: f32,
    width: f32,
    height: f32,
    rows: usize,
    label_w: usize,
    detail_w: usize,
}

/// Documentation affichée au survol (lignes), ancrée à une position.
struct Hover {
    at: Pos,
    lines: Vec<String>,
}

/// Sélection d'un curseur : ancre et position du curseur (égales sans
/// sélection).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Sel {
    anchor: Pos,
    cursor: Pos,
}

impl Sel {
    fn caret(p: Pos) -> Self {
        Self { anchor: p, cursor: p }
    }
    fn start(&self) -> Pos {
        self.anchor.min(self.cursor)
    }
    fn end(&self) -> Pos {
        self.anchor.max(self.cursor)
    }
    fn is_empty(&self) -> bool {
        self.anchor == self.cursor
    }
}

/// Position `p` après le remplacement de `[a, b)` par un texte qui finit en
/// `end` (`p` après `b`, ou dans la plage : ramenée à `end`).
fn shift_pos(p: Pos, a: Pos, b: Pos, end: Pos) -> Pos {
    if p < b {
        return if p <= a { p } else { end };
    }
    if p.line == b.line {
        Pos::new(end.line, end.column + (p.column - b.column))
    } else {
        Pos::new(p.line + end.line - b.line, p.column)
    }
}

/// Champ de saisie de la barre de recherche (une ligne).
#[derive(Clone, Default, Debug)]
struct Field {
    text: String,
    /// Position du curseur (octets).
    caret: usize,
    /// Tout le texte est sélectionné : la frappe le remplace.
    all: bool,
}

impl Field {
    fn set(&mut self, t: &str) {
        self.text = t.to_string();
        self.caret = self.text.len();
        self.all = true;
    }
    fn insert(&mut self, t: &str) {
        let t: String = t.chars().map(|c| if c == '\n' || c == '\r' { ' ' } else { c }).collect();
        if self.all {
            self.text.clear();
            self.caret = 0;
            self.all = false;
        }
        self.text.insert_str(self.caret, &t);
        self.caret += t.len();
    }
    /// Touche d'édition ; `true` si le texte a changé.
    fn key(&mut self, key: Key, word: bool) -> bool {
        let before = self.text.clone();
        let all = std::mem::take(&mut self.all);
        match key {
            Key::Backspace | Key::Delete if all => self.text.clear(),
            Key::Backspace if word => {
                let start = self.text[..self.caret].trim_end().rfind(|c: char| !is_word_char(c)).map_or(0, |i| i + 1);
                self.text.replace_range(start..self.caret, "");
                self.caret = start;
            }
            Key::Backspace if self.caret > 0 => {
                let p = prev_char(&self.text, self.caret);
                self.text.replace_range(p..self.caret, "");
                self.caret = p;
            }
            Key::Delete if self.caret < self.text.len() => {
                let n = next_char(&self.text, self.caret);
                self.text.replace_range(self.caret..n, "");
            }
            Key::Left if all => self.caret = 0,
            Key::Left if self.caret > 0 => self.caret = prev_char(&self.text, self.caret),
            Key::Right if self.caret < self.text.len() => self.caret = next_char(&self.text, self.caret),
            Key::Home => self.caret = 0,
            Key::End => self.caret = self.text.len(),
            _ => {}
        }
        self.caret = self.caret.min(self.text.len());
        self.text != before
    }
}

/// Où va la frappe quand la barre de recherche est ouverte.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FindFocus {
    /// Le texte du document.
    Text,
    Query,
    Replace,
}

/// Barre de recherche et de remplacement, en haut à droite de l'éditeur.
struct FindBar {
    query: Field,
    with: Field,
    replace: bool,
    focus: FindFocus,
    options: FindOptions,
    /// Occurrences, recalculées quand le texte, le motif ou les options changent.
    matches: Vec<(Pos, Pos)>,
    computed: Option<(u64, String, FindOptions)>,
    error: Option<String>,
    /// Message après « Tout remplacer ».
    note: Option<String>,
    /// Position du curseur à l'ouverture : la recherche à la frappe part de là.
    origin: Pos,
}

/// Éléments cliquables de la barre de recherche.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum FindPart {
    Query,
    Replace,
    Case,
    Word,
    Regex,
    Prev,
    Next,
    Close,
    ToggleReplace,
    ReplaceOne,
    ReplaceAll,
}

/// Place de la barre de recherche et de ses éléments (pixels du canvas).
struct FindGeometry {
    x: f32,
    y: f32,
    width: f32,
    height: f32,
    parts: Vec<(FindPart, f32, f32, f32, f32)>,
}

impl FindGeometry {
    fn part_at(&self, x: f32, y: f32) -> Option<FindPart> {
        self.parts.iter().find(|(_, px, py, pw, ph)| x >= *px && x < px + pw && y >= *py && y < py + ph).map(|p| p.0)
    }
    fn rect(&self, part: FindPart) -> (f32, f32, f32, f32) {
        self.parts.iter().find(|p| p.0 == part).map_or((0.0, 0.0, 0.0, 0.0), |p| (p.1, p.2, p.3, p.4))
    }
}

/// Largeur de la colonne des triangles de pliage (à droite des numéros).
const FOLD_COLUMN: f32 = 14.0;

/// Indentation d'une ligne en colonnes (`None` : ligne vide).
fn indent_of(line: &str) -> Option<usize> {
    let ws = leading_whitespace(line);
    (ws.len() < line.len()).then(|| display_col(line, ws.len()))
}

/// Largeur de la colonne des points d'arrêt, à gauche des numéros de ligne.
const BREAKPOINT_COLUMN: f32 = 16.0;
/// Colonne des icônes ▶ (à droite des numéros de ligne).
const RUN_COLUMN: f32 = 16.0;

impl State {
    fn m(&self) -> CanvasMetrics {
        if self.metrics.char_width > 0.0 { self.metrics } else { FALLBACK }
    }

    fn gutter_width(&self) -> f32 {
        let digits = self.buf.line_count().max(99).to_string().len();
        BREAKPOINT_COLUMN + (digits as f32 + 2.0) * self.m().char_width + 8.0 + self.run_column() + FOLD_COLUMN
    }

    /// Bord gauche de la colonne des triangles de pliage.
    fn fold_x(&self) -> f32 {
        self.gutter_width() - FOLD_COLUMN
    }

    fn run_column(&self) -> f32 {
        if self.run_marker.is_some() { RUN_COLUMN } else { 0.0 }
    }

    fn run_x(&self) -> f32 {
        self.fold_x() - self.run_column()
    }

    fn is_run_line(&self, line: usize) -> bool {
        line < self.buf.line_count() && self.run_marker.as_ref().is_some_and(|f| f(self.buf.line(line)))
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
        // Après une modification, `edit` a déjà tenu compte des lignes
        // touchées ; on ne reparcourt le fichier qu'après annuler/rétablir.
        if (self.widest.0 != v && self.buf.line_count() < 20_000) || self.widest.1 == 0 {
            let w = (0..self.buf.line_count()).map(|l| display_col(self.buf.line(l), usize::MAX)).max().unwrap_or(0);
            self.widest = (v, w.max(1));
        }
        self.widest.1
    }

    fn max_scroll_y(&self) -> f32 {
        // Comme les IDE : on peut faire défiler jusqu'à la dernière ligne en haut.
        (self.row_count().saturating_sub(1)) as f32 * self.m().line_height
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
        let y = self.line_y(self.cursor.line);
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
        let row = ((y + self.scroll_y) / m.line_height).floor();
        if row < 0.0 {
            return Pos::new(0, 0);
        }
        let row = row as usize;
        if row >= self.row_count() {
            return self.last_pos();
        }
        let line = self.line_of_row(row);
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
            if p.line == 0 {
                return p;
            }
            let l = self.visible_line_before(p.line);
            return Pos::new(l, self.line_len(l));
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
            return match self.visible_line_after(p.line) {
                Some(l) => Pos::new(l, 0),
                None => p,
            };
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
        self.vertical_from(self.cursor, goal, delta)
    }

    /// Position `delta` lignes visibles plus haut ou plus bas, à la colonne
    /// d'affichage `goal`.
    fn vertical_from(&self, p: Pos, goal: usize, delta: isize) -> Pos {
        let last = self.row_count() as isize - 1;
        let target = self.row_of_line(p.line) as isize + delta;
        if target < 0 {
            return Pos::new(0, 0);
        }
        if target > last {
            return self.last_pos();
        }
        let l = self.line_of_row(target as usize);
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

    /// Refiltre la complétion avec le mot tapé ; la ferme si le curseur a
    /// quitté le mot ou si plus rien ne correspond.
    fn filter_completion(&mut self) {
        let cur = self.cursor;
        let Some(c) = self.completion.as_ref() else { return };
        if c.choice {
            return;
        }
        let start = c.start;
        if cur.line != start.line || cur.column < start.column || self.has_selection() {
            self.completion = None;
            return;
        }
        let query = self.buf.line(cur.line)[start.column..cur.column].to_string();
        if query.chars().any(|ch| !is_word_char(ch)) {
            self.completion = None;
            return;
        }
        let c = self.completion.as_mut().unwrap();
        // Le même élément reste sélectionné pendant la frappe s'il est encore là.
        let was = c.shown.get(c.selected).map(|&i| c.items[i].label.clone());
        let mut scored: Vec<(u32, usize, bool, usize)> = c
            .items
            .iter()
            .enumerate()
            .filter_map(|(i, it)| {
                let s = lsp::fuzzy_score(&query, &it.filter)?;
                // Les mots du fichier passent après les propositions du serveur
                // de même qualité ; les choix récents avant tout le reste.
                Some((s, if query.is_empty() { usize::MAX } else { recent_rank(&it.label) }, it.kind == LOCAL_WORD_KIND, i))
            })
            .collect();
        scored.sort_unstable();
        c.shown = scored.into_iter().map(|(.., i)| i).collect();
        // Un seul élément, identique à ce qui est déjà tapé : rien à proposer.
        if let [only] = c.shown[..] {
            let it = &c.items[only];
            if it.filter == query && (it.insert.is_empty() || it.insert == query) {
                c.shown.clear();
            }
        }
        c.selected = was.and_then(|l| c.shown.iter().position(|&i| c.items[i].label == l).filter(|&p| p < COMPLETION_ROWS)).unwrap_or(0);
        c.top = 0;
    }

    /// Place de la liste de complétion ou de choix : sous le mot, au-dessus
    /// s'il n'y a pas la place (dessin et clics).
    fn popup_geometry(&self) -> Option<PopupGeometry> {
        let c = self.completion.as_ref().filter(|c| c.visible())?;
        let m = self.m();
        let lh = m.line_height;
        let (w, h) = if self.size.0 > 0.0 { self.size } else { (800.0, 600.0) };
        let rows = c.shown.len().min(COMPLETION_ROWS);
        let labels = c.shown.iter().map(|&i| &c.items[i]);
        let extra = if c.checked.is_some() || !c.choice { 2 } else { 0 };
        let label_w = labels.clone().map(|it| it.label.chars().count() + extra).max().unwrap_or(0).clamp(12, 60);
        let detail_w = labels.map(|it| it.detail.chars().count()).max().unwrap_or(0).min(32);
        let cols = label_w + if detail_w > 0 { detail_w + 3 } else { 1 } + 1;
        let pw = cols as f32 * m.char_width;
        let ph = rows as f32 * lh + 4.0;
        let line_text = self.buf.line(c.start.line);
        let mut px = self.text_x() + display_col(line_text, c.start.column) as f32 * m.char_width - self.scroll_x - m.char_width;
        px = px.min(w - pw - SCROLLBAR).max(self.gutter_width());
        let below = self.line_y(c.start.line) + lh - self.scroll_y;
        let py = if below + ph > h && below - lh - ph >= 0.0 { below - lh - ph } else { below };
        Some(PopupGeometry { x: px, y: py, width: pw, height: ph, rows, label_w, detail_w })
    }

    /// Ligne de la liste (indice dans `shown`) sous le point (x, y), ou
    /// `Some(None)` si le point est dans la liste mais hors des lignes.
    fn popup_row_at(&self, x: f32, y: f32) -> Option<Option<usize>> {
        let g = self.popup_geometry()?;
        let c = self.completion.as_ref()?;
        if x < g.x || x > g.x + g.width || y < g.y || y > g.y + g.height {
            return None;
        }
        let r = ((y - g.y - 2.0) / self.m().line_height).floor();
        Some((r >= 0.0 && (r as usize) < g.rows).then(|| c.top + r as usize).filter(|&i| i < c.shown.len()))
    }

    /// Fait défiler la liste ouverte de `lines` lignes.
    fn scroll_popup(&mut self, lines: i64) {
        if let Some(c) = self.completion.as_mut() {
            let max = c.shown.len().saturating_sub(COMPLETION_ROWS) as i64;
            c.top = (c.top as i64 + lines).clamp(0, max) as usize;
            c.selected = c.selected.clamp(c.top, (c.top + COMPLETION_ROWS - 1).min(c.shown.len().saturating_sub(1)));
        }
    }

    // ── Modifications ──

    /// Toute modification du tampon passe par ici (invalide la coloration).
    fn edit(&mut self, a: Pos, b: Pos, text: &str) -> Pos {
        let (a, b) = (a.min(b), a.max(b));
        self.dirty_from = self.dirty_from.min(a.line);
        let end = self.buf.replace(a, b, text);
        // Largeur maximale : seules les lignes touchées peuvent l'agrandir
        // (pas de parcours de tout le fichier à chaque frappe).
        let v = self.buf.version();
        if self.widest.1 > 0 {
            let w = (a.line..=end.line.min(self.buf.line_count() - 1)).map(|l| display_col(self.buf.line(l), usize::MAX)).max().unwrap_or(0);
            self.widest = (v, self.widest.1.max(w));
        }
        for s in &mut self.extra {
            s.anchor = shift_pos(s.anchor, a, b, end);
            s.cursor = shift_pos(s.cursor, a, b, end);
        }
        if !self.folds.is_empty() {
            self.shift_folds(a, b, end);
        }
        end
    }

    /// Remplace la sélection par `text`.
    fn insert(&mut self, text: &str, typing: bool) {
        let continues = typing && self.typing && !self.has_selection();
        // Un nouveau mot après une espace commence un nouveau pas d'annulation.
        let breaks_word = text.chars().all(char::is_whitespace);
        if !continues || breaks_word {
            self.buf.undo_boundary();
        }
        let (a, b) = self.selection();
        let end = self.edit(a, b, text);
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
        self.edit(a, b, "");
        let p = a.min(b);
        self.cursor = p;
        self.anchor = p;
        self.goal = None;
        self.typing = false;
    }

    /// Frappe d'un texte, avec les paires automatiques : une ouvrante
    /// insère sa fermante (ou entoure la sélection), une fermante déjà
    /// présente est sautée.
    fn type_text(&mut self, text: &str) {
        let mut chars = text.chars();
        let (Some(ch), None) = (chars.next(), chars.next()) else {
            return self.insert(text, true);
        };
        let line = self.buf.line(self.cursor.line).to_string();
        let col = self.cursor.column.min(line.len());
        let next = line[col..].chars().next();
        let prev = line[..col].chars().next_back();
        if !self.has_selection() && next == Some(ch) && PAIRS.iter().any(|&(_, c)| c == ch) {
            // Fermante (ou guillemet fermant) déjà là : on la saute.
            let p = Pos::new(self.cursor.line, col + ch.len_utf8());
            self.set_cursor(p, false);
            self.typing = false;
            return;
        }
        let Some(&(open, close)) = PAIRS.iter().find(|&&(o, _)| o == ch) else {
            return self.insert(text, true);
        };
        if self.has_selection() && self.anchor.line == self.cursor.line {
            let (a, b) = self.selection();
            let inner = self.buf.line(a.line)[a.column..b.column].to_string();
            self.buf.undo_boundary();
            self.edit(a, b, &format!("{open}{inner}{close}"));
            self.anchor = Pos::new(a.line, a.column + open.len_utf8());
            self.cursor = Pos::new(a.line, a.column + open.len_utf8() + inner.len());
            self.typing = false;
            return;
        }
        let free_after = next.is_none_or(|n| n.is_whitespace() || ")]};,".contains(n));
        let quote = open == close;
        let ok = free_after && (!quote || prev.is_none_or(|p| !p.is_alphanumeric() && p != open && p != '\\'));
        if !ok {
            return self.insert(text, true);
        }
        self.insert(&format!("{open}{close}"), true);
        let c = self.cursor;
        self.set_cursor(Pos::new(c.line, c.column - close.len_utf8()), false);
        self.typing = true;
    }

    /// Curseur entre une ouvrante et sa fermante (`(|)`, `"|"`).
    fn inside_empty_pair(&self) -> bool {
        let line = self.buf.line(self.cursor.line);
        let col = self.cursor.column.min(line.len());
        let (prev, next) = (line[..col].chars().next_back(), line[col..].chars().next());
        PAIRS.iter().any(|&(o, c)| prev == Some(o) && next == Some(c))
    }

    /// Accolade, parenthèse ou crochet au curseur (ou juste avant) et sa
    /// correspondante.
    fn matching_brace(&self) -> Option<(Pos, Pos)> {
        let line = self.buf.line(self.cursor.line);
        let col = self.cursor.column.min(line.len());
        let candidates = [line[col..].chars().next().map(|c| (col, c)), line[..col].char_indices().next_back()];
        for (at, ch) in candidates.into_iter().flatten() {
            let (forward, open, close) = match ch {
                '(' | '[' | '{' => (true, ch, PAIRS.iter().find(|p| p.0 == ch)?.1),
                ')' | ']' | '}' => (false, PAIRS.iter().find(|p| p.1 == ch)?.0, ch),
                _ => continue,
            };
            let start = Pos::new(self.cursor.line, at);
            let mut depth = 0i32;
            let n = self.buf.line_count();
            let lines: Box<dyn Iterator<Item = usize>> = if forward { Box::new(start.line..n.min(start.line + 2000)) } else { Box::new((start.line.saturating_sub(2000)..=start.line).rev()) };
            for l in lines {
                let text = self.buf.line(l);
                let chars: Vec<(usize, char)> = text.char_indices().collect();
                let iter: Box<dyn Iterator<Item = &(usize, char)>> = if forward { Box::new(chars.iter()) } else { Box::new(chars.iter().rev()) };
                for &(i, c) in iter {
                    if l == start.line && ((forward && i < at) || (!forward && i > at)) {
                        continue;
                    }
                    if c == open {
                        depth += if forward { 1 } else { -1 };
                    } else if c == close {
                        depth += if forward { -1 } else { 1 };
                    }
                    if depth == 0 {
                        return Some((start, Pos::new(l, i)));
                    }
                }
            }
            return None;
        }
        None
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
        let caret = self.edit(a, b, &text);
        if closes {
            self.edit(caret, caret, &format!("\n{indent}"));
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
                self.edit(Pos::new(l, 0), Pos::new(l, n), "");
                -(n as isize)
            } else {
                if text.is_empty() {
                    continue;
                }
                self.edit(Pos::new(l, 0), Pos::new(l, 0), &" ".repeat(TAB_WIDTH));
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
        self.dirty_from = 0;
        self.extra.clear();
        self.validate_folds();
        if let Some(p) = p {
            self.cursor = p;
            self.anchor = p;
            self.goal = None;
            self.typing = false;
        }
    }
}

// ── Plis : lignes visibles ──
impl State {
    /// Nombre de lignes affichées (lignes du texte moins les lignes pliées).
    fn row_count(&self) -> usize {
        self.buf.line_count() - self.hidden.iter().map(|(a, b)| b - a + 1).sum::<usize>()
    }

    /// Rang d'affichage d'une ligne (une ligne cachée prend celui de son
    /// en-tête).
    fn row_of_line(&self, l: usize) -> usize {
        let mut row = l;
        for &(a, b) in &self.hidden {
            if a > l {
                break;
            }
            if l <= b {
                return row - (l - a) - 1;
            }
            row -= b - a + 1;
        }
        row
    }

    fn line_of_row(&self, r: usize) -> usize {
        let mut l = r;
        for &(a, b) in &self.hidden {
            if a > l {
                break;
            }
            l += b - a + 1;
        }
        l.min(self.buf.line_count() - 1)
    }

    /// Haut de la ligne `l` dans le document affiché (pixels, sans défilement).
    fn line_y(&self, l: usize) -> f32 {
        self.row_of_line(l) as f32 * self.m().line_height
    }

    fn is_hidden(&self, l: usize) -> bool {
        self.hidden.iter().any(|&(a, b)| a <= l && l <= b)
    }

    /// Ligne visible suivante (`None` en fin de document).
    fn visible_line_after(&self, l: usize) -> Option<usize> {
        let mut n = l + 1;
        for &(a, b) in &self.hidden {
            if a <= n && n <= b {
                n = b + 1;
            }
        }
        (n < self.buf.line_count()).then_some(n)
    }

    fn visible_line_before(&self, l: usize) -> usize {
        let mut n = l.saturating_sub(1);
        for &(a, b) in self.hidden.iter().rev() {
            if a <= n && n <= b {
                n = a.saturating_sub(1);
            }
        }
        n
    }

    /// La ligne `l` ouvre un bloc : la ligne non vide suivante est plus
    /// indentée (tous les langages, sans grammaire).
    fn is_foldable(&self, l: usize) -> bool {
        let Some(base) = indent_of(self.buf.line(l)) else { return false };
        let n = self.buf.line_count();
        (l + 1..n.min(l + 200)).find_map(|j| indent_of(self.buf.line(j))).is_some_and(|i| i > base)
    }

    /// Dernière ligne du bloc ouvert par `l` : lignes plus indentées qui
    /// suivent (les lignes vides finales restent visibles).
    fn fold_end(&self, l: usize) -> Option<usize> {
        if !self.is_foldable(l) {
            return None;
        }
        let base = indent_of(self.buf.line(l))?;
        let mut end = l;
        for j in l + 1..self.buf.line_count() {
            match indent_of(self.buf.line(j)) {
                None => continue,
                Some(i) if i > base => end = j,
                Some(_) => break,
            }
        }
        (end > l).then_some(end)
    }

    fn refresh_hidden(&mut self) {
        self.folds.sort_unstable();
        self.folds.dedup_by_key(|f| f.0);
        let mut out: Vec<(usize, usize)> = Vec::new();
        for &(h, e) in &self.folds {
            let (a, b) = (h + 1, e);
            match out.last_mut() {
                Some(last) if a <= last.1 + 1 => last.1 = last.1.max(b),
                _ => out.push((a, b)),
            }
        }
        // Un pli caché dans un autre ne compte pas pour lui-même : la
        // fusion des intervalles s'en charge.
        self.hidden = out;
    }

    /// Plie le bloc ouvert par la ligne `l` ; `false` s'il n'y en a pas.
    fn fold_line(&mut self, l: usize) -> bool {
        let Some(end) = self.fold_end(l) else { return false };
        self.folds.retain(|f| f.0 != l);
        self.folds.push((l, end));
        self.refresh_hidden();
        self.after_fold();
        true
    }

    /// Les curseurs ne restent pas dans des lignes cachées.
    fn after_fold(&mut self) {
        let fix = |st: &State, p: Pos| if st.is_hidden(p.line) { let h = st.header_of(p.line); Pos::new(h, st.line_len(h)) } else { p };
        let (c, a) = (fix(self, self.cursor), fix(self, self.anchor));
        self.cursor = c;
        self.anchor = a;
        let extra: Vec<Sel> = self.extra.iter().map(|s| Sel { anchor: fix(self, s.anchor), cursor: fix(self, s.cursor) }).collect();
        self.extra = extra;
        self.merge_sels();
        self.clamp_scroll();
    }

    /// En-tête visible du pli qui cache la ligne `l`.
    fn header_of(&self, l: usize) -> usize {
        self.folds.iter().filter(|f| f.0 < l && l <= f.1).map(|f| f.0).min().unwrap_or(l)
    }

    /// Bloc qui contient la ligne `l` (le plus proche) : sa ligne d'en-tête.
    fn enclosing_block(&self, l: usize) -> Option<usize> {
        if self.is_foldable(l) && !self.folds.iter().any(|f| f.0 == l) {
            return Some(l);
        }
        let mut base = indent_of(self.buf.line(l)).or_else(|| (l + 1..self.buf.line_count()).find_map(|j| indent_of(self.buf.line(j))))?;
        for h in (0..l).rev() {
            if let Some(i) = indent_of(self.buf.line(h)) {
                if i < base {
                    if self.fold_end(h).is_some_and(|e| e >= l) && !self.folds.iter().any(|f| f.0 == h) {
                        return Some(h);
                    }
                    base = i;
                }
            }
        }
        None
    }

    /// Déplie les blocs qui cachent la ligne `l`.
    fn unfold_around(&mut self, l: usize) {
        if !self.is_hidden(l) {
            return;
        }
        self.folds.retain(|f| !(f.0 < l && l <= f.1));
        self.refresh_hidden();
    }

    /// Les plis suivent une modification de `[a, b)` (texte qui finit en
    /// `end`) ; ceux qu'elle traverse disparaissent.
    fn shift_folds(&mut self, a: Pos, b: Pos, end: Pos) {
        let delta = end.line as isize - b.line as isize;
        let mut kept = Vec::with_capacity(self.folds.len());
        for &(h, e) in &self.folds {
            if e < a.line {
                kept.push((h, e));
            } else if h > b.line || (b.line == h && b.column == 0) {
                // Modification avant l'en-tête : le pli se décale.
                kept.push(((h as isize + delta) as usize, (e as isize + delta) as usize));
            } else if h == b.line && delta == 0 && a.line == h {
                // Modification de l'en-tête, sur une seule ligne.
                kept.push((h, e));
            } else if h < a.line && b.line <= e {
                // Modification dans le bloc plié (remplacer tout…).
                kept.push((h, (e as isize + delta) as usize));
            }
        }
        self.folds = kept;
        self.validate_folds();
    }

    /// Recale chaque pli sur son bloc (après annuler…), retire ceux qui
    /// n'en ouvrent plus.
    fn validate_folds(&mut self) {
        if self.folds.is_empty() {
            return;
        }
        let folds = std::mem::take(&mut self.folds);
        self.folds = folds.into_iter().filter_map(|(h, _)| (h < self.buf.line_count()).then(|| self.fold_end(h).map(|e| (h, e))).flatten()).collect();
        self.refresh_hidden();
    }
}

// ── Curseurs multiples ──
impl State {
    /// Tous les curseurs, dans l'ordre du texte, et l'indice du principal.
    fn sels(&self) -> (Vec<Sel>, usize) {
        let mut v: Vec<(Sel, bool)> = self.extra.iter().map(|s| (*s, false)).collect();
        v.push((Sel { anchor: self.anchor, cursor: self.cursor }, true));
        v.sort_by_key(|(s, _)| s.start());
        let primary = v.iter().position(|(_, p)| *p).unwrap_or(0);
        (v.into_iter().map(|(s, _)| s).collect(), primary)
    }

    fn set_sels(&mut self, v: Vec<Sel>, primary: usize) {
        let primary = primary.min(v.len().saturating_sub(1));
        let p = v[primary];
        self.anchor = p.anchor;
        self.cursor = p.cursor;
        self.extra = v.into_iter().enumerate().filter(|(i, _)| *i != primary).map(|(_, s)| s).collect();
        self.merge_sels();
    }

    /// Fusionne les curseurs qui se chevauchent ou se confondent.
    fn merge_sels(&mut self) {
        if self.extra.is_empty() {
            return;
        }
        let primary = Sel { anchor: self.anchor, cursor: self.cursor };
        let (v, _) = self.sels();
        let mut out: Vec<Sel> = Vec::with_capacity(v.len());
        let mut keep_primary = primary;
        for s in v {
            if let Some(last) = out.last_mut() {
                let overlap = s.start() < last.end() || s.start() == last.start() || (s.is_empty() && last.is_empty() && s.start() == last.end());
                if overlap {
                    let merged = Sel { anchor: last.start().min(s.start()), cursor: last.end().max(s.end()) };
                    if *last == keep_primary || s == keep_primary {
                        keep_primary = merged;
                    }
                    *last = merged;
                    continue;
                }
            }
            out.push(s);
        }
        let primary = out.iter().position(|s| *s == keep_primary).unwrap_or(out.len() - 1);
        let p = out[primary];
        self.anchor = p.anchor;
        self.cursor = p.cursor;
        self.extra = out.into_iter().enumerate().filter(|(i, _)| *i != primary).map(|(_, s)| s).collect();
    }

    /// Une modification par curseur, en un seul pas d'annulation. `f` donne
    /// la plage à remplacer et le texte ; chaque curseur finit après son texte.
    fn edit_each(&mut self, f: impl Fn(&State, Sel) -> (Pos, Pos, String)) {
        self.edit_each_as(false, f);
    }

    /// `typing` : frappe, regroupée par mots dans l'historique comme avec
    /// un seul curseur.
    fn edit_each_as(&mut self, typing: bool, f: impl Fn(&State, Sel) -> (Pos, Pos, String)) {
        let (v, primary) = self.sels();
        let mut edits: Vec<(Pos, Pos, String)> = v.iter().map(|s| f(self, *s)).collect();
        let continues = typing && self.typing && v.iter().all(Sel::is_empty) && !edits.iter().all(|e| e.2.chars().all(char::is_whitespace));
        if !continues {
            self.buf.undo_boundary();
        }
        self.extra.clear();
        let mut carets = Vec::with_capacity(edits.len());
        for i in 0..edits.len() {
            let (a, b, text) = edits[i].clone();
            let (a, b) = (a.min(b), a.max(b));
            let end = self.edit(a, b, &text);
            for c in &mut carets {
                *c = shift_pos(*c, a, b, end);
            }
            for e in edits.iter_mut().skip(i + 1) {
                e.0 = shift_pos(e.0, a, b, end);
                e.1 = shift_pos(e.1, a, b, end);
            }
            carets.push(end);
        }
        if !typing {
            self.buf.undo_boundary();
        }
        self.set_sels(carets.into_iter().map(Sel::caret).collect(), primary);
        self.goal = None;
        self.typing = typing;
    }

    /// Déplace chaque curseur (`shift` : étend sa sélection).
    fn move_each(&mut self, shift: bool, f: impl Fn(&State, Sel) -> Pos) {
        let (v, primary) = self.sels();
        let moved: Vec<Sel> = v.iter().map(|s| {
            let p = f(self, *s);
            if shift { Sel { anchor: s.anchor, cursor: p } } else { Sel::caret(p) }
        }).collect();
        self.set_sels(moved, primary);
        self.goal = None;
        self.typing = false;
    }

    /// Ajoute un curseur (devient le principal) ; s'il existe déjà, il est retiré.
    fn add_sel(&mut self, s: Sel) {
        let (mut v, _) = self.sels();
        if let Some(i) = v.iter().position(|x| x.start() == s.start() && x.end() == s.end()) {
            if v.len() > 1 {
                v.remove(i);
                let n = v.len() - 1;
                self.set_sels(v, n);
            }
            return;
        }
        v.push(s);
        let n = v.len() - 1;
        self.set_sels(v, n);
    }

    /// Texte de la sélection principale, ou mot sous le curseur (avec sa plage).
    fn selection_or_word(&self) -> Option<(String, Pos, Pos)> {
        let (a, b) = self.selection();
        if a != b {
            return Some((self.buf.range(a, b), a, b));
        }
        let (a, b) = self.word_at(self.cursor);
        (a.line == b.line && a != b && self.buf.line(a.line)[a.column..b.column].chars().all(is_word_char)).then(|| (self.buf.line(a.line)[a.column..b.column].to_string(), a, b))
    }
}

// ── Recherche ──
impl State {
    /// Recalcule les occurrences si le texte, le motif ou les options ont changé.
    fn refresh_matches(&mut self) {
        let v = self.buf.version();
        let Some(f) = self.find.as_mut() else { return };
        let key = (v, f.query.text.clone(), f.options);
        if f.computed.as_ref() == Some(&key) {
            return;
        }
        f.computed = Some(key);
        f.note = None;
        match find::compile(&f.query.text, f.options) {
            Ok(Some(re)) => {
                f.error = None;
                let buf = &self.buf;
                f.matches = find::find_all(&re, buf.line_count(), |i| buf.line(i));
            }
            Ok(None) => {
                f.error = None;
                f.matches.clear();
            }
            Err(e) => {
                f.error = Some(e);
                f.matches.clear();
            }
        }
    }

    /// Motif et options de la barre (ou de la dernière recherche).
    fn find_query(&self) -> Option<(String, FindOptions)> {
        match &self.find {
            Some(f) if !f.query.text.is_empty() => Some((f.query.text.clone(), f.options)),
            Some(_) => None,
            None => self.last_find.clone(),
        }
    }

    /// Occurrences du motif courant (barre fermée : dernière recherche).
    fn current_matches(&mut self) -> Vec<(Pos, Pos)> {
        if self.find.is_some() {
            self.refresh_matches();
            return self.find.as_ref().map(|f| f.matches.clone()).unwrap_or_default();
        }
        let Some((q, o)) = self.last_find.clone() else { return Vec::new() };
        match find::compile(&q, o) {
            Ok(Some(re)) => find::find_all(&re, self.buf.line_count(), |i| self.buf.line(i)),
            _ => Vec::new(),
        }
    }

    /// Indice de l'occurrence sélectionnée (sélection principale identique).
    fn current_match(&self) -> Option<usize> {
        let f = self.find.as_ref()?;
        let (a, b) = self.selection();
        f.matches.iter().position(|m| m.0 == a && m.1 == b)
    }

    /// Place de la barre de recherche, en haut à droite du texte.
    fn find_geometry(&self) -> Option<FindGeometry> {
        let f = self.find.as_ref()?;
        let m = self.m();
        let (cw, lh) = (m.char_width, m.line_height);
        let w = if self.size.0 > 0.0 { self.size.0 } else { 800.0 };
        let rh = lh + 8.0;
        let pad = 4.0;
        let btn = |label_cols: f32| label_cols * cw + 10.0;
        // Colonnes fixes : bascule, options, compteur, ↑ ↓ ×.
        let fixed = btn(1.0) + btn(2.0) + btn(3.0) + btn(2.0) + 15.0 * cw + 3.0 * btn(1.0) + pad * 9.0;
        let avail = (w - self.gutter_width() - SCROLLBAR - 24.0).max(fixed + 8.0 * cw);
        let field_w = (28.0 * cw).min(avail - fixed).max(8.0 * cw);
        let width = fixed + field_w;
        let x = (w - SCROLLBAR - width - 12.0).max(0.0);
        let y = 0.0;
        let height = rh + if f.replace { rh } else { 0.0 } + pad;
        let mut parts = Vec::new();
        let mut cx = x + pad;
        let put = |parts: &mut Vec<(FindPart, f32, f32, f32, f32)>, cx: &mut f32, part: FindPart, row: f32, width: f32| {
            parts.push((part, *cx, y + pad / 2.0 + row * rh + 3.0, width, lh + 2.0));
            *cx += width + pad;
        };
        put(&mut parts, &mut cx, FindPart::ToggleReplace, 0.0, btn(1.0));
        let field_x = cx;
        put(&mut parts, &mut cx, FindPart::Query, 0.0, field_w);
        put(&mut parts, &mut cx, FindPart::Case, 0.0, btn(2.0));
        put(&mut parts, &mut cx, FindPart::Word, 0.0, btn(3.0));
        put(&mut parts, &mut cx, FindPart::Regex, 0.0, btn(2.0));
        cx += 15.0 * cw + pad;
        put(&mut parts, &mut cx, FindPart::Prev, 0.0, btn(1.0));
        put(&mut parts, &mut cx, FindPart::Next, 0.0, btn(1.0));
        put(&mut parts, &mut cx, FindPart::Close, 0.0, btn(1.0));
        if f.replace {
            let mut cx = field_x;
            put(&mut parts, &mut cx, FindPart::Replace, 1.0, field_w);
            put(&mut parts, &mut cx, FindPart::ReplaceOne, 1.0, btn(9.0));
            put(&mut parts, &mut cx, FindPart::ReplaceAll, 1.0, btn(4.0));
        }
        Some(FindGeometry { x, y, width, height, parts })
    }

    /// Sélectionne l'occurrence `m` (dépliée et rendue visible par l'appelant).
    fn select_match(&mut self, m: (Pos, Pos)) {
        self.extra.clear();
        self.unfold_around(m.0.line);
        self.anchor = m.0;
        self.cursor = m.1;
        self.goal = None;
        self.typing = false;
    }
}

fn is_word_char(c: char) -> bool {
    c.is_alphanumeric() || matches!(c, '_' | '-' | '$' | '@')
}

/// Ramène `i` sur une frontière de caractère.
fn floor_char(s: &str, mut i: usize) -> usize {
    while i > 0 && !s.is_char_boundary(i) {
        i -= 1;
    }
    i
}

/// Morceaux d'affichage des colonnes `[from, to)` d'une ligne colorée :
/// (colonne, texte, classe). Les tabulations sont développées.
fn colored_runs(line: &str, spans: &[Span], from: usize, to: usize) -> Vec<(usize, String, Option<Token>)> {
    let mut out: Vec<(usize, String, Option<Token>)> = Vec::new();
    let mut col = 0;
    let mut si = 0;
    for (i, c) in line.char_indices() {
        if col >= to {
            break;
        }
        while si < spans.len() && spans[si].end <= i {
            si += 1;
        }
        let token = spans.get(si).filter(|s| s.start <= i).map(|s| s.token);
        let next = if c == '\t' { (col / TAB_WIDTH + 1) * TAB_WIDTH } else { col + 1 };
        if next > from {
            let piece: String = if c == '\t' { " ".repeat(next - col) } else { c.to_string() };
            match out.last_mut() {
                Some(last) if last.2 == token => last.1.push_str(&piece),
                _ => out.push((col, piece, token)),
            }
        }
        col = next;
    }
    out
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
    /// Complétion demandée : caractère déclencheur, ou `None` (Ctrl+Espace,
    /// frappe d'un mot).
    pub completion_requested: Signal<Option<char>>,
    /// Clic dans la colonne des points d'arrêt (ligne, à partir de 0).
    pub breakpoint_toggled: Signal<usize>,
    /// Clic sur l'icône ▶ d'une ligne lançable (ligne, à partir de 0).
    pub run_requested: Signal<usize>,
    /// Ctrl+clic sur un symbole : aller à sa définition.
    pub definition_requested: Signal<Pos>,
    /// Élément choisi dans une liste ouverte par `show_choices`.
    pub choice_made: Signal<usize>,
    /// Touche que l'éditeur ne traite pas (F5, F9, F12…) : le canvas la
    /// garde quand il a le focus, l'interface la passe aux actions.
    pub unhandled_key: Signal<KeyEvent>,
    /// Le pointeur s'est arrêté sur une position du texte (documentation).
    pub hover_requested: Signal<Pos>,
    /// Ctrl+Espace : menu « Générer » (constructeur, accesseurs…).
    pub generate_requested: Signal<()>,
    /// Choix multiple validé : indices cochés.
    pub choices_checked: Signal<Vec<usize>>,
    /// Pause de frappe : l'IA peut proposer une suite au curseur.
    pub inline_requested: Signal<()>,
    inline_timer: Timer,
    inline_enabled: Cell<bool>,
    hover_timer: Timer,
    weak: RefCell<Weak<CodeEditor>>,
    redraw_pending: Cell<bool>,
    /// Numéro de la dernière demande de complétion (réponses périmées ignorées).
    completion_ticket: Cell<u64>,
    hl: RefCell<Option<Highlighter>>,
    trigger_chars: RefCell<Vec<char>>,
}

impl CodeEditor {
    pub fn new(text: &str) -> Rc<Self> {
        let canvas = Canvas::new();
        canvas.set_hexpand(true);
        canvas.set_vexpand(true);
        // Police et couleurs : règle `Canvas.code-editor` de ui/europaide.nuis.
        canvas.add_class("code-editor");
        canvas.set_cursor(CursorShape::Text);
        canvas.capture_shortcuts(CAPTURED);
        let buf = TextBuffer::new(text);
        let version = buf.version();
        let palette = Palette::styled(CanvasAppearance::default(), &canvas);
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
                palette,
                size: (0.0, 0.0),
                focused: false,
                caret_on: true,
                drag: Drag::None,
                cursor_shape: CursorShape::Text,
                typing: false,
                widest: (u64::MAX, 0),
                last_version: version,
                dirty_from: 0,
                marks: Vec::new(),
                completion: None,
                breakpoints: Vec::new(),
                exec_line: None,
                run_marker: None,
                hover: None,
                hover_probe: None,
                ghost: None,
                extra: Vec::new(),
                find: None,
                last_find: None,
                folds: Vec::new(),
                hidden: Vec::new(),
            }),
            hover_timer: Timer::with_interval(HOVER_DELAY_MS),
            inline_requested: Signal::new(),
            inline_timer: Timer::with_interval(INLINE_DELAY_MS),
            inline_enabled: Cell::new(false),
            blink: Timer::with_interval(CARET_BLINK_MS),
            edited: Signal::new(),
            cursor_moved: Signal::new(),
            completion_requested: Signal::new(),
            breakpoint_toggled: Signal::new(),
            run_requested: Signal::new(),
            definition_requested: Signal::new(),
            choice_made: Signal::new(),
            unhandled_key: Signal::new(),
            hover_requested: Signal::new(),
            generate_requested: Signal::new(),
            choices_checked: Signal::new(),
            weak: RefCell::new(Weak::new()),
            redraw_pending: Cell::new(false),
            completion_ticket: Cell::new(0),
            hl: RefCell::new(None),
            trigger_chars: RefCell::new(Vec::new()),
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
                me.st.borrow_mut().palette = Palette::styled(*a, &me.canvas);
                me.redraw();
            }
        });
        // Feuille de style rechargée ou thème changé : nouvelles couleurs.
        let w = Rc::downgrade(self);
        let conn = nativeui::markup::style_changed().connect(move |_| {
            if let Some(me) = w.upgrade() {
                let a = me.canvas.appearance();
                me.st.borrow_mut().palette = Palette::styled(a, &me.canvas);
                me.redraw();
            }
        });
        c.own(conn);
        let w = Rc::downgrade(self);
        c.focus_changed().connect(move |&f| {
            if let Some(me) = w.upgrade() {
                me.st.borrow_mut().focused = f;
                me.st.borrow_mut().drag = Drag::None;
                if !f {
                    me.st.borrow_mut().completion = None;
                    me.st.borrow_mut().ghost = None;
                    me.inline_timer.stop();
                }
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
        self.inline_timer.timeout().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.inline_timer.stop();
                let ready = {
                    let st = me.st.borrow();
                    st.focused && !st.has_selection() && st.ghost.is_none()
                };
                if ready {
                    me.inline_requested.emit(&());
                }
            }
        });
        let w = Rc::downgrade(self);
        self.hover_timer.timeout().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.hover_timer.stop();
                let probe = me.st.borrow().hover_probe;
                if let Some(p) = probe {
                    me.hover_requested.emit(&p);
                }
            }
        });
        let w = Rc::downgrade(self);
        c.scrolled().connect(move |&(dx, dy)| {
            if let Some(me) = w.upgrade() {
                let mut st = me.st.borrow_mut();
                st.hover = None;
                // La molette fait défiler la liste ouverte plutôt que le texte.
                if st.completion.as_ref().is_some_and(|c| c.shown.len() > COMPLETION_ROWS) && dy != 0.0 {
                    let lh = st.m().line_height.max(1.0);
                    let lines = (dy / lh).round() as i64;
                    st.scroll_popup(if lines == 0 { dy.signum() as i64 } else { lines });
                    drop(st);
                    me.redraw();
                    return;
                }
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

    /// Version du texte (augmente à chaque modification).
    pub fn version(&self) -> u64 {
        self.st.borrow().buf.version()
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

    // ── Langage : coloration, diagnostics, complétion ──

    /// Grammaire de coloration (`None` : texte brut).
    pub fn set_grammar(&self, g: Option<Rc<Grammar>>) {
        *self.hl.borrow_mut() = g.map(Highlighter::new);
        self.redraw();
    }

    /// Caractères qui ouvrent la complétion (fournis par le serveur).
    pub fn set_trigger_chars(&self, chars: Vec<char>) {
        *self.trigger_chars.borrow_mut() = chars;
    }

    /// Texte de la ligne `l` (`None` au-delà de la fin).
    pub fn line_text(&self, l: usize) -> Option<String> {
        let st = self.st.borrow();
        (l < st.buf.line_count()).then(|| st.buf.line(l).to_string())
    }

    /// Position du curseur (octets).
    pub fn cursor_pos(&self) -> Pos {
        self.st.borrow().cursor
    }

    /// Début du mot sous le curseur (lettres, chiffres, `_`, `-`, `$`, `@`).
    pub fn word_start(&self) -> Pos {
        let st = self.st.borrow();
        let c = st.cursor;
        let line = st.buf.line(c.line);
        let start = line[..c.column]
            .char_indices()
            .rev()
            .take_while(|(_, ch)| is_word_char(*ch))
            .last()
            .map_or(c.column, |(i, _)| i);
        Pos::new(c.line, start)
    }

    pub fn set_marks(&self, marks: Vec<Mark>) {
        let mut st = self.st.borrow_mut();
        if st.marks == marks {
            return;
        }
        st.marks = marks;
        drop(st);
        self.redraw();
    }

    /// Diagnostic le plus grave sous le curseur.
    pub fn mark_at_cursor(&self) -> Option<Mark> {
        let st = self.st.borrow();
        let c = st.cursor;
        st.marks.iter().filter(|m| m.start <= c && c <= m.end.max(m.start)).min_by_key(|m| m.severity).cloned()
    }

    /// Place le curseur en `p`, le rend visible et donne le focus.
    pub fn goto(&self, p: Pos) {
        {
            let mut st = self.st.borrow_mut();
            let l = p.line.min(st.buf.line_count().saturating_sub(1));
            let col = p.column.min(st.line_len(l));
            let col = floor_char(st.buf.line(l), col);
            st.set_cursor(Pos::new(l, col), false);
            st.goal = None;
            // Centre la ligne si elle est hors de vue.
            let lh = st.m().line_height;
            let y = l as f32 * lh;
            let h = if st.size.1 > 0.0 { st.size.1 } else { 600.0 };
            if y < st.scroll_y || y + lh > st.scroll_y + h {
                st.scroll_y = y - h / 2.0;
            }
        }
        self.after_change(true);
        self.focus();
    }

    /// Applique des modifications (formatage…) en un seul pas d'annulation.
    /// Les plages ne doivent pas se chevaucher.
    pub fn apply_edits(&self, mut edits: Vec<(Pos, Pos, String)>) {
        if edits.is_empty() {
            return;
        }
        edits.sort_by(|a, b| b.0.cmp(&a.0));
        {
            let mut st = self.st.borrow_mut();
            let cursor = st.cursor;
            st.buf.undo_boundary();
            for (a, b, t) in &edits {
                st.edit(*a, *b, t);
            }
            st.buf.undo_boundary();
            let l = cursor.line.min(st.buf.line_count().saturating_sub(1));
            let col = floor_char(st.buf.line(l), cursor.column.min(st.line_len(l)));
            st.set_cursor(Pos::new(l, col), false);
            st.typing = false;
            st.completion = None;
        }
        self.after_change(true);
    }

    /// Ouvre la liste de complétion ; `start` : début du mot complété.
    #[cfg(test)]
    pub fn show_completion(&self, items: Vec<CompletionItem>, start: Pos) {
        self.show_completion_list(items, start, false);
    }

    /// Ouvre (ou remplace) la liste avec les propositions du serveur,
    /// complétées par les mots du fichier ; `incomplete` : la frappe
    /// redemandera au serveur.
    pub fn show_completion_list(&self, mut items: Vec<CompletionItem>, start: Pos, incomplete: bool) {
        {
            let mut st = self.st.borrow_mut();
            let c = st.cursor;
            if start.line != c.line || start.column > c.column {
                st.completion = None;
                return;
            }
            let typed = st.buf.line(c.line)[start.column..c.column].to_string();
            let known: std::collections::HashSet<String> = items.iter().map(|i| i.filter.clone()).collect();
            let at_word = {
                let (a, b) = st.word_at(c);
                st.buf.line(c.line)[a.column..b.column].to_string()
            };
            for w in buffer_words(&st.buf, c.line, &at_word) {
                if !known.contains(&w) && w != typed {
                    items.push(local_word(w));
                }
            }
            if items.is_empty() {
                st.completion = None;
                return;
            }
            st.completion = Some(Completion { items, shown: Vec::new(), selected: 0, top: 0, start, choice: false, checked: None, incomplete });
            st.filter_completion();
        }
        self.redraw();
    }

    /// Le curseur est dans un commentaire (pas de complétion automatique).
    fn in_comment(&self) -> bool {
        let st = self.st.borrow();
        let c = st.cursor;
        let Some(h) = self.hl.borrow_mut().as_mut().map(|h| h.line(c.line, |i| st.buf.line(i))) else { return false };
        let at = c.column.saturating_sub(1);
        h.iter().any(|sp| sp.token == Token::Comment && sp.start <= at && at < sp.end)
    }

    /// Nouvelle demande de complétion : les réponses aux demandes
    /// précédentes, arrivées en retard, seront ignorées.
    pub fn next_completion_ticket(&self) -> u64 {
        let t = self.completion_ticket.get() + 1;
        self.completion_ticket.set(t);
        t
    }

    pub fn is_current_completion(&self, ticket: u64) -> bool {
        self.completion_ticket.get() == ticket
    }

    /// Mots du fichier commençant comme le mot tapé, affichés tout de suite
    /// en attendant le serveur de langage (et seuls s'il n'y en a pas).
    fn show_local_words(&self) {
        let start = self.word_start();
        if self.cursor_pos().column == start.column {
            return;
        }
        self.show_completion_list(Vec::new(), start, true);
    }

    /// Liste de choix sous le curseur (actions rapides, imports…) ; le choix
    /// arrive par `choice_made` (indice dans `labels`).
    pub fn show_choices(&self, labels: Vec<(String, String)>) {
        {
            let mut st = self.st.borrow_mut();
            if labels.is_empty() {
                st.completion = None;
                return;
            }
            let items: Vec<CompletionItem> = labels
                .into_iter()
                .map(|(label, detail)| CompletionItem {
                    filter: label.clone(),
                    sort: String::new(),
                    insert: String::new(),
                    label,
                    detail,
                    kind: 0,
                    snippet: false,
                    edit: None,
                })
                .collect();
            let shown = (0..items.len()).collect();
            let start = st.cursor;
            st.completion = Some(Completion { items, shown, selected: 0, top: 0, start, choice: true, checked: None, incomplete: false });
        }
        self.redraw();
    }

    /// Liste à cocher sous le curseur (Espace coche, Entrée valide) ; les
    /// indices cochés arrivent par `choices_checked`.
    pub fn show_checklist(&self, labels: Vec<(String, String)>, checked: Vec<bool>) {
        self.show_choices(labels);
        if let Some(c) = self.st.borrow_mut().completion.as_mut() {
            c.checked = Some(checked);
        }
        self.redraw();
    }

    /// Documentation au survol de `at` (texte brut ou Markdown simple).
    pub fn show_hover(&self, at: Pos, text: &str) {
        let lines: Vec<String> = text.lines().map(|l| l.trim_end().to_string()).filter(|l| !l.starts_with("```")).take(HOVER_MAX_LINES).collect();
        let mut st = self.st.borrow_mut();
        // Le pointeur est parti entre-temps.
        if lines.is_empty() || st.hover_probe != Some(at) || st.completion.as_ref().is_some_and(Completion::visible) {
            return;
        }
        st.hover = Some(Hover { at, lines });
        drop(st);
        self.redraw();
    }

    /// Reconnaissance des lignes lançables (icône ▶ dans la gouttière).
    pub fn set_run_marker(&self, marker: Option<RunMarker>) {
        self.st.borrow_mut().run_marker = marker;
        self.redraw();
    }

    /// Points d'arrêt affichés dans la gouttière.
    pub fn set_breakpoints(&self, lines: Vec<usize>) {
        let mut st = self.st.borrow_mut();
        if st.breakpoints == lines {
            return;
        }
        st.breakpoints = lines;
        drop(st);
        self.redraw();
    }

    /// Ligne où le programme débogué est arrêté (surlignée).
    pub fn set_exec_line(&self, line: Option<usize>) {
        let mut st = self.st.borrow_mut();
        if st.exec_line == line {
            return;
        }
        st.exec_line = line;
        drop(st);
        self.redraw();
    }

    /// Sélection (ancre, curseur), dans l'ordre du texte.
    pub fn selection(&self) -> (Pos, Pos) {
        let st = self.st.borrow();
        (st.anchor.min(st.cursor), st.anchor.max(st.cursor))
    }

    /// Mot (identifiant) sous le curseur.
    pub fn word_at_cursor(&self) -> String {
        let st = self.st.borrow();
        let (a, b) = st.word_at(st.cursor);
        if a.line != b.line {
            return String::new();
        }
        st.buf.line(a.line)[a.column..b.column].to_string()
    }

    /// Clic droit en (x, y) : le curseur s'y place (sauf dans la sélection),
    /// pour que le menu contextuel agisse sur ce qui est sous le pointeur.
    pub fn place_cursor_for_menu(&self, x: f32, y: f32) {
        {
            let mut st = self.st.borrow_mut();
            if x < st.gutter_width() {
                return;
            }
            let p = st.hit(x, y);
            let (a, b) = st.selection();
            if st.has_selection() && a <= p && p <= b {
                return;
            }
            st.ghost = None;
            st.set_cursor(p, false);
        }
        self.after_change(false);
    }

    /// Active les propositions de l'IA (signal `inline_requested`).
    pub fn set_inline_enabled(&self, on: bool) {
        self.inline_enabled.set(on);
        if !on {
            self.inline_timer.stop();
            self.clear_ghost();
        }
    }

    /// Affiche une proposition au curseur, si le curseur est toujours à
    /// `at` (sans sélection ni liste de complétion).
    pub fn set_ghost(&self, at: Pos, text: &str) {
        {
            let mut st = self.st.borrow_mut();
            if text.is_empty() || st.cursor != at || st.has_selection() || !st.focused {
                return;
            }
            st.ghost = Some(Ghost { at, text: text.to_string() });
        }
        self.redraw();
    }

    #[cfg(test)]
    pub fn ghost(&self) -> Option<Ghost> {
        self.st.borrow().ghost.clone()
    }

    pub fn clear_ghost(&self) {
        if self.st.borrow_mut().ghost.take().is_some() {
            self.redraw();
        }
    }

    /// Relance l'attente avant une proposition de l'IA.
    fn schedule_inline(&self) {
        if self.inline_enabled.get() {
            self.inline_timer.stop();
            self.inline_timer.start();
        }
    }

    /// Insère la proposition (entière, ou son premier mot).
    fn accept_ghost(&self, word: bool) -> bool {
        let Some(g) = self.st.borrow_mut().ghost.take() else { return false };
        let take = if word {
            // Espaces de tête puis un mot (ou un signe), comme Ctrl+→.
            let t = &g.text;
            let mut end = t.len() - t.trim_start_matches([' ', '\t']).len();
            let rest = &t[end..];
            let first = rest.chars().next();
            match first {
                Some('\n') => end += 1,
                Some(c) if is_word_char(c) => end += rest.find(|c: char| !is_word_char(c)).unwrap_or(rest.len()),
                Some(c) => end += c.len_utf8(),
                None => {}
            }
            end
        } else {
            g.text.len()
        };
        let (taken, rest) = g.text.split_at(take);
        {
            let mut st = self.st.borrow_mut();
            st.buf.undo_boundary();
            st.insert(taken, false);
            st.buf.undo_boundary();
            if !rest.is_empty() {
                let at = st.cursor;
                st.ghost = Some(Ghost { at, text: rest.to_string() });
            }
        }
        self.after_change(true);
        true
    }

    pub fn completion_open(&self) -> bool {
        self.st.borrow().completion.as_ref().is_some_and(Completion::visible)
    }

    /// Libellés affichés par la complétion (tests).
    #[cfg(test)]
    pub fn completion_labels(&self) -> Vec<String> {
        let st = self.st.borrow();
        st.completion.as_ref().map(|c| c.shown.iter().map(|&i| c.items[i].label.clone()).collect()).unwrap_or_default()
    }

    /// Insère l'élément choisi.
    fn accept_completion(&self) {
        let mut st = self.st.borrow_mut();
        let Some(c) = st.completion.take() else { return };
        let Some(&i) = c.shown.get(c.selected) else { return };
        if let Some(checked) = &c.checked {
            let picked: Vec<usize> = checked.iter().enumerate().filter(|(_, on)| **on).map(|(i, _)| i).collect();
            drop(st);
            self.redraw();
            self.choices_checked.emit(&picked);
            return;
        }
        if c.choice {
            drop(st);
            self.redraw();
            self.choice_made.emit(&i);
            return;
        }
        let item = &c.items[i];
        note_recent(&item.label);
        let cursor = st.cursor;
        let line = st.buf.line(cursor.line).to_string();
        let (mut a, mut b) = (c.start, cursor);
        if let Some(e) = &item.edit {
            if e.start.0 == cursor.line && e.end.0 == cursor.line {
                a = Pos::new(cursor.line, lsp::utf16_to_byte(&line, e.start.1).min(cursor.column));
                b = Pos::new(cursor.line, lsp::utf16_to_byte(&line, e.end.1).max(cursor.column));
            }
        }
        let (text, caret) = if item.snippet { lsp::expand_snippet(&item.insert) } else { (item.insert.clone(), item.insert.len()) };
        st.buf.undo_boundary();
        st.edit(a, b, &text);
        st.buf.undo_boundary();
        // Curseur à l'emplacement du premier champ du snippet.
        let before = &text[..caret];
        let p = match before.rfind('\n') {
            Some(nl) => Pos::new(a.line + before.matches('\n').count(), before.len() - nl - 1),
            None => Pos::new(a.line, a.column + before.len()),
        };
        st.set_cursor(p, false);
        st.typing = false;
        st.goal = None;
        drop(st);
        self.after_change(true);
    }

    // ── Entrées ──

    fn on_text(&self, text: &str) {
        let text: String = text.chars().filter(|c| !c.is_control() || *c == '\t').collect();
        if text.is_empty() {
            return;
        }
        self.st.borrow_mut().hover = None;
        if self.find_has_focus() {
            return self.find_insert(&text);
        }
        if !self.st.borrow().extra.is_empty() {
            {
                let mut st = self.st.borrow_mut();
                st.completion = None;
                st.ghost = None;
            }
            return self.type_multi(&text);
        }
        // Liste à cocher : Espace coche ou décoche.
        if text == " " {
            let mut st = self.st.borrow_mut();
            if let Some(c) = st.completion.as_mut() {
                if let (Some(checked), Some(&i)) = (c.checked.as_mut(), c.shown.get(c.selected)) {
                    checked[i] = !checked[i];
                    drop(st);
                    self.redraw();
                    return;
                }
            }
        }
        if self.st.borrow().completion.as_ref().is_some_and(|c| c.choice) {
            self.st.borrow_mut().completion = None;
        }
        // Frappe qui suit la proposition : elle reste, raccourcie.
        let ghost = self.st.borrow_mut().ghost.take();
        self.st.borrow_mut().type_text(&text);
        if let Some(g) = ghost {
            let mut st = self.st.borrow_mut();
            let at = st.cursor;
            if let Some(rest) = g.text.strip_prefix(text.as_str()) {
                if !rest.is_empty() && at.line == g.at.line && at.column == g.at.column + text.len() {
                    st.ghost = Some(Ghost { at, text: rest.to_string() });
                }
            }
        }
        self.after_change(true);
        if self.st.borrow().ghost.is_none() {
            self.schedule_inline();
        }
        // Complétion : caractère déclencheur, ou début d'un mot.
        let last = text.chars().last().unwrap();
        if self.trigger_chars.borrow().contains(&last) {
            self.completion_requested.emit(&Some(last));
        } else if text.chars().count() == 1 && is_word_char(last) {
            let start = self.word_start();
            let alive = self.st.borrow().completion.as_ref().map(|c| (c.start == start, c.incomplete));
            match alive {
                // Liste du serveur pour ce mot : on filtre, sans redemander.
                Some((true, false)) => {}
                // Liste incomplète : on redemande (le filtre local l'affiche
                // déjà en attendant).
                Some((true, true)) => self.completion_requested.emit(&None),
                _ if self.cursor_pos().column - start.column == last.len_utf8() && !self.in_comment() => {
                    self.show_local_words();
                    self.completion_requested.emit(&None);
                }
                _ => {}
            }
        }
    }

    /// Commande d'édition des menus (Couper, Copier, Coller, Tout
    /// sélectionner, Annuler, Rétablir) : même effet que son raccourci.
    pub fn run_edit_command(&self, c: EditCommand) {
        let (key, shift) = match c {
            EditCommand::Cut => ('x', false),
            EditCommand::Copy => ('c', false),
            EditCommand::Paste => ('v', false),
            EditCommand::SelectAll => ('a', false),
            EditCommand::Undo => ('z', false),
            EditCommand::Redo => ('z', true),
        };
        self.focus();
        self.on_key(KeyEvent { key: Key::Char(key), modifiers: Modifiers { primary: true, shift, ..Default::default() } });
    }

    fn on_key(&self, k: KeyEvent) {
        let Modifiers { primary, shift, alt: _ } = k.modifiers;
        if self.st.borrow_mut().hover.take().is_some() {
            self.redraw();
        }
        if self.find_has_focus() {
            return self.on_find_key(k);
        }
        // Proposition de l'IA : Tab l'accepte, Ctrl+→ un mot, Échap l'écarte,
        // toute autre touche la fait disparaître.
        // Avec la liste de complétion ouverte, Tab, Entrée et Échap vont à la
        // liste ; Ctrl+→ prend toujours un mot de la proposition.
        let popup = self.completion_open();
        if self.st.borrow().ghost.is_some() && popup {
            if k.key == Key::Right && primary && !shift {
                self.st.borrow_mut().completion = None;
                self.accept_ghost(true);
                return;
            }
        } else if self.st.borrow().ghost.is_some() {
            match k.key {
                Key::Tab if !shift && !primary => {
                    self.accept_ghost(false);
                    return;
                }
                Key::Right if primary && !shift => {
                    self.accept_ghost(true);
                    return;
                }
                Key::Escape => {
                    self.clear_ghost();
                    return;
                }
                _ => {
                    self.st.borrow_mut().ghost = None;
                    self.redraw();
                }
            }
        }
        self.inline_timer.stop();
        // Ctrl+Entrée : complétion ; Ctrl+Espace : générer du code.
        if k.key == Key::Enter && primary && !shift {
            self.st.borrow_mut().completion = None;
            self.show_local_words();
            self.completion_requested.emit(&None);
            return;
        }
        if k.key == Key::Space && primary {
            self.st.borrow_mut().completion = None;
            self.redraw();
            self.generate_requested.emit(&());
            return;
        }
        if self.completion_open() && !primary {
            let mut st = self.st.borrow_mut();
            let c = st.completion.as_mut().unwrap();
            let n = c.shown.len();
            let page = COMPLETION_ROWS - 1;
            match k.key {
                Key::Up => c.selected = if c.selected == 0 { n - 1 } else { c.selected - 1 },
                Key::Down => c.selected = (c.selected + 1) % n,
                Key::PageUp => c.selected = c.selected.saturating_sub(page),
                Key::PageDown => c.selected = (c.selected + page).min(n - 1),
                Key::Escape => st.completion = None,
                Key::Enter | Key::Tab => {
                    drop(st);
                    self.accept_completion();
                    return;
                }
                _ if c.choice => {
                    // Une autre touche ferme la liste de choix.
                    st.completion = None;
                    drop(st);
                    self.redraw();
                    return self.on_key_inner(k);
                }
                _ => {
                    drop(st);
                    return self.on_key_inner(k);
                }
            }
            if let Some(c) = st.completion.as_mut() {
                if c.selected < c.top {
                    c.top = c.selected;
                } else if c.selected >= c.top + COMPLETION_ROWS {
                    c.top = c.selected + 1 - COMPLETION_ROWS;
                }
            }
            drop(st);
            self.redraw();
            return;
        }
        self.on_key_inner(k);
    }

    fn on_key_inner(&self, k: KeyEvent) {
        let Modifiers { primary, shift, alt: _ } = k.modifiers;
        if !self.st.borrow().extra.is_empty() && self.multi_key(k) {
            return;
        }
        // Échap sans sélection ni liste : ferme la barre de recherche.
        if k.key == Key::Escape && self.find_open() && !self.st.borrow().has_selection() {
            return self.close_find();
        }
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
                } else if !primary && st.inside_empty_pair() {
                    let c = st.cursor;
                    st.delete_range(Pos::new(c.line, c.column - 1), Pos::new(c.line, c.column + 1));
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
            Key::Enter if primary || shift => {
                // Maj+Entrée : nouvelle ligne sous la ligne courante
                // (Ctrl+Maj+Entrée : au-dessus), comme IntelliJ.
                let above = primary;
                let l = st.cursor.line;
                let p = if above { Pos::new(l, 0) } else { Pos::new(l, st.line_len(l)) };
                st.set_cursor(p, false);
                if above {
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
            _ => {
                drop(st);
                self.unhandled_key.emit(&k);
                return;
            }
        }
        if !keep_goal {
            st.goal = None;
        }
        drop(st);
        self.after_change(reveal);
        // Nouvelle ligne : l'IA peut proposer la suivante.
        if k.key == Key::Enter && !primary && !shift {
            self.schedule_inline();
        }
    }

    fn on_pointer(&self, p: PointerEvent) {
        if self.on_find_pointer(p) {
            if p.phase == PointerPhase::Move && self.st.borrow().cursor_shape != CursorShape::Default {
                self.st.borrow_mut().cursor_shape = CursorShape::Default;
                self.canvas.set_cursor(CursorShape::Default);
            }
            return;
        }
        let mut st = self.st.borrow_mut();
        // Liste ouverte : survol = sélection, clic = choix (ou case cochée).
        if let Some(row) = st.popup_row_at(p.x, p.y) {
            match p.phase {
                PointerPhase::Move if p.button == MouseButton::None => {
                    if let (Some(r), Some(c)) = (row, st.completion.as_mut()) {
                        if c.selected != r {
                            c.selected = r;
                            drop(st);
                            self.redraw();
                        }
                    }
                }
                PointerPhase::Down if p.button == MouseButton::Primary => {
                    let Some(r) = row else { return };
                    let c = st.completion.as_mut().unwrap();
                    c.selected = r;
                    let i = c.shown[r];
                    if let Some(checked) = c.checked.as_mut() {
                        // Liste à cocher : le clic coche, un double-clic valide.
                        if p.clicks >= 2 {
                            checked[i] = true;
                            drop(st);
                            self.accept_completion();
                        } else {
                            checked[i] = !checked[i];
                            drop(st);
                            self.redraw();
                        }
                    } else {
                        drop(st);
                        self.accept_completion();
                    }
                }
                _ => {}
            }
            return;
        }
        if p.phase == PointerPhase::Down {
            if let Some(f) = st.find.as_mut() {
                f.focus = FindFocus::Text;
            }
            st.completion = None;
            st.ghost = None;
            self.inline_timer.stop();
            st.hover = None;
            st.hover_probe = None;
            self.hover_timer.stop();
        }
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
                let row = ((p.y + st.scroll_y) / st.m().line_height).floor().max(0.0) as usize;
                let row_line = (row < st.row_count()).then(|| st.line_of_row(row));
                if p.x < BREAKPOINT_COLUMN {
                    if let Some(line) = row_line {
                        drop(st);
                        self.breakpoint_toggled.emit(&line);
                    }
                    return;
                }
                if in_gutter && p.x >= st.fold_x() {
                    if let Some(line) = row_line {
                        drop(st);
                        self.toggle_fold(line);
                    }
                    return;
                }
                if in_gutter && p.x >= st.run_x() {
                    if let Some(line) = row_line.filter(|&l| st.is_run_line(l)) {
                        drop(st);
                        self.run_requested.emit(&line);
                        return;
                    }
                }
                // Clic sur « … » d'un bloc plié : il se déplie.
                if let Some(line) = row_line.filter(|l| st.folds.iter().any(|f| f.0 == *l)) {
                    let text = st.buf.line(line);
                    let x0 = st.text_x() + (display_col(text, usize::MAX) + 1) as f32 * st.m().char_width - st.scroll_x;
                    if p.x >= x0 && p.x <= x0 + 3.0 * st.m().char_width {
                        drop(st);
                        self.toggle_fold(line);
                        return;
                    }
                }
                // Alt+clic : ajoute (ou retire) un curseur.
                if p.modifiers.alt && !in_gutter && p.clicks == 1 {
                    st.add_sel(Sel::caret(pos));
                    st.drag = Drag::None;
                    drop(st);
                    self.after_change(false);
                    return;
                }
                st.extra.clear();
                if p.modifiers.primary && !in_gutter && p.clicks == 1 {
                    st.set_cursor(pos, false);
                    st.drag = Drag::None;
                    drop(st);
                    self.after_change(false);
                    self.definition_requested.emit(&pos);
                    return;
                }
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
                if p.button == MouseButton::None && !in_gutter && !in_scrollbar {
                    let pos = st.hit(p.x, p.y);
                    let over_text = pos.column < st.line_len(pos.line) && ((p.y + st.scroll_y) / st.m().line_height) < st.row_count() as f32;
                    let (a, b) = st.word_at(pos);
                    let probe = over_text.then_some(a).filter(|a| *a != b);
                    if probe != st.hover_probe {
                        st.hover_probe = probe;
                        let had = st.hover.as_ref().is_some_and(|h| Some(h.at) != probe);
                        if had {
                            st.hover = None;
                        }
                        self.hover_timer.stop();
                        if probe.is_some() {
                            self.hover_timer.start();
                        }
                        if had {
                            drop(st);
                            self.redraw();
                            return;
                        }
                    }
                }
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
            if st.ghost.as_ref().is_some_and(|g| g.at != st.cursor || st.has_selection()) {
                st.ghost = None;
            }
            if st.completion.is_some() {
                st.filter_completion();
            }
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
        let dirty = std::mem::replace(&mut self.st.borrow_mut().dirty_from, usize::MAX);
        if dirty != usize::MAX {
            if let Some(h) = self.hl.borrow_mut().as_mut() {
                h.invalidate_from(dirty);
            }
        }
        let ops = self.render();
        self.redraw_pending.set(false);
        self.canvas.draw(ops);
        let st = self.st.borrow();
        let m = st.m();
        let x = st.text_x() + display_col(st.buf.line(st.cursor.line), st.cursor.column) as f32 * m.char_width - st.scroll_x;
        let y = st.line_y(st.cursor.line) - st.scroll_y;
        self.canvas.set_caret_rect(x, y, 2.0, m.line_height);
    }

    fn render(&self) -> Vec<DrawOp> {
        self.st.borrow_mut().refresh_matches();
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
        let first_row = (st.scroll_y / lh).floor().max(0.0) as usize;
        let last_row = (((st.scroll_y + h) / lh).ceil() as usize).min(st.row_count());
        let visible: Vec<usize> = (first_row..last_row).map(|r| st.line_of_row(r)).collect();
        let col_from = (st.scroll_x / m.char_width).floor() as usize;
        let col_to = col_from + ((w - text_x) / m.char_width).ceil() as usize + 2;
        let (all_sels, _) = st.sels();
        let has_sel = st.has_selection();
        let multi = !st.extra.is_empty();
        // Occurrences de la recherche (barre ouverte), triées.
        let (find_matches, find_current): (&[(Pos, Pos)], Option<(Pos, Pos)>) = match &st.find {
            Some(f) => (&f.matches, st.current_match().map(|i| f.matches[i])),
            None => (&[], None),
        };
        // Proposition de l'IA : ses lignes suivantes s'intercalent sous le curseur.
        let ghost = st.ghost.as_ref().filter(|g| g.at == st.cursor);
        let (ghost_line, ghost_shift) = ghost.map_or((usize::MAX, 0.0), |g| (g.at.line, g.extra_lines() as f32 * lh));
        let row_y = |l: usize| st.line_y(l) - st.scroll_y + if l > ghost_line { ghost_shift } else { 0.0 };
        let mut hl = self.hl.borrow_mut();
        let braces = if st.focused { st.matching_brace() } else { None };
        // Autres occurrences du mot sous le curseur (comme IntelliJ).
        let word = if has_sel {
            None
        } else {
            let (a, b) = st.word_at(st.cursor);
            let w = &st.buf.line(a.line)[a.column..b.column];
            (a.line == b.line && w.chars().count() >= 2 && w.chars().all(is_word_char) && !w.chars().all(|c| c.is_ascii_digit())).then(|| w.to_string())
        };

        for &l in &visible {
            let y = row_y(l);
            let text = st.buf.line(l);

            // Ligne où le débogueur est arrêté.
            if st.exec_line == Some(l) {
                ops.push(DrawOp::Rect { x: gutter, y, width: w - gutter, height: lh, color: pal.warning.with_alpha(60) });
            }
            // Ligne courante (sans sélection).
            if l == st.cursor.line && !has_sel && !multi {
                ops.push(DrawOp::Rect { x: gutter, y, width: w - gutter, height: lh, color: pal.current_line });
            }

            // Sélections sur cette ligne (une par curseur).
            for s in all_sels.iter().filter(|s| !s.is_empty() && s.start().line <= l && l <= s.end().line) {
                let (sa, sb) = (s.start(), s.end());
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

            // Occurrences de la recherche ; l'occurrence courante encadrée.
            let from = find_matches.partition_point(|m| m.0.line < l);
            for &(a, b) in find_matches[from..].iter().take_while(|m| m.0.line == l) {
                let x0 = (text_x + display_col(text, a.column) as f32 * m.char_width - st.scroll_x).max(gutter);
                let x1 = text_x + display_col(text, b.column) as f32 * m.char_width - st.scroll_x;
                if x1 > x0 {
                    ops.push(DrawOp::Rect { x: x0, y, width: x1 - x0, height: lh, color: pal.find_match });
                    if find_current == Some((a, b)) {
                        for (rx, ry, rw, rh) in [(x0, y, x1 - x0, 1.5), (x0, y + lh - 1.5, x1 - x0, 1.5), (x0, y, 1.5, lh), (x1 - 1.5, y, 1.5, lh)] {
                            ops.push(DrawOp::Rect { x: rx, y: ry, width: rw, height: rh, color: pal.find_current });
                        }
                    }
                }
            }

            // Occurrences du mot et accolades assorties.
            if let Some(word) = &word {
                for (i, _) in text.match_indices(word.as_str()) {
                    let before = text[..i].chars().next_back();
                    let after = text[i + word.len()..].chars().next();
                    if before.is_some_and(is_word_char) || after.is_some_and(is_word_char) {
                        continue;
                    }
                    let x = text_x + display_col(text, i) as f32 * m.char_width - st.scroll_x;
                    let wd = word.chars().count() as f32 * m.char_width;
                    if x + wd > gutter {
                        ops.push(DrawOp::Rect { x: x.max(gutter), y, width: wd, height: lh, color: pal.occurrence });
                    }
                }
            }
            if let Some((a, b)) = braces {
                for p in [a, b].into_iter().filter(|p| p.line == l) {
                    let x = text_x + display_col(text, p.column) as f32 * m.char_width - st.scroll_x;
                    if x >= gutter {
                        ops.push(DrawOp::Rect { x, y, width: m.char_width, height: lh, color: pal.brace });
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

            // Texte visible, coloré par la grammaire du langage.
            match hl.as_mut() {
                Some(h) => {
                    let spans = h.line(l, |i| st.buf.line(i));
                    for (col, piece, token) in colored_runs(text, &spans, col_from, col_to) {
                        if piece.trim_end().is_empty() {
                            continue;
                        }
                        let x = text_x + col as f32 * m.char_width - st.scroll_x;
                        let color = token.map_or(pal.text, |t| pal.tokens[token_index(t)]);
                        ops.push(DrawOp::Text { x, y, text: piece, color, bold: false, italic: false });
                    }
                }
                None => {
                    let (slice, start) = visible_slice(text, col_from, col_to);
                    if !slice.trim_end().is_empty() {
                        let x = text_x + start as f32 * m.char_width - st.scroll_x;
                        ops.push(DrawOp::Text { x, y, text: slice, color: pal.text, bold: false, italic: false });
                    }
                }
            }

            // Bloc plié : « … » après la fin de la ligne.
            if st.folds.iter().any(|f| f.0 == l) {
                let x = text_x + (display_col(text, usize::MAX) + 1) as f32 * m.char_width - st.scroll_x;
                if x > gutter {
                    ops.push(DrawOp::Rect { x, y: y + 2.0, width: 3.0 * m.char_width, height: lh - 4.0, color: pal.occurrence });
                    ops.push(DrawOp::Text { x: x + m.char_width, y, text: "…".into(), color: pal.dim, bold: false, italic: false });
                }
            }

            // Diagnostics : soulignés ondulés.
            for mk in st.marks.iter().filter(|mk| mk.start.line <= l && l <= mk.end.line && mk.severity != Severity::Hint) {
                let c0 = if l == mk.start.line { display_col(text, mk.start.column) } else { 0 };
                let mut c1 = if l == mk.end.line { display_col(text, mk.end.column) } else { display_col(text, usize::MAX) };
                if c1 <= c0 {
                    c1 = c0 + 1;
                }
                let color = match mk.severity {
                    Severity::Error => pal.error,
                    Severity::Warning => pal.warning,
                    _ => pal.info,
                };
                let x0 = (text_x + c0 as f32 * m.char_width - st.scroll_x).max(gutter);
                let x1 = text_x + c1 as f32 * m.char_width - st.scroll_x;
                let base = y + lh - 3.0;
                let mut x = x0;
                let mut k = 0;
                while x < x1 {
                    let dy = [0.0, 1.0, 2.0, 1.0][k % 4];
                    ops.push(DrawOp::Rect { x, y: base - dy, width: 2.0, height: 1.0, color });
                    x += 2.0;
                    k += 1;
                }
            }
        }

        // Proposition de l'IA, en gris italique.
        if let Some(g) = ghost {
            let line = st.buf.line(g.at.line);
            let y = st.line_y(g.at.line) - st.scroll_y;
            let cx = text_x + display_col(line, g.at.column) as f32 * m.char_width - st.scroll_x;
            let mut parts = g.text.split('\n');
            let first_part = parts.next().unwrap_or_default().replace('\t', &" ".repeat(TAB_WIDTH));
            let rest = &line[g.at.column.min(line.len())..];
            if !rest.trim().is_empty() {
                // Fin de la ligne (« ) », « ; »…) repoussée après la proposition.
                ops.push(DrawOp::Rect { x: cx.max(gutter), y, width: w - cx.max(gutter), height: lh, color: pal.background });
                ops.push(DrawOp::Rect { x: cx.max(gutter), y, width: w - cx.max(gutter), height: lh, color: pal.current_line });
                let rx = cx + first_part.chars().count() as f32 * m.char_width;
                ops.push(DrawOp::Text { x: rx, y, text: rest.replace('\t', &" ".repeat(TAB_WIDTH)), color: pal.text, bold: false, italic: false });
            }
            if !first_part.is_empty() {
                ops.push(DrawOp::Text { x: cx, y, text: first_part, color: pal.dim, bold: false, italic: true });
            }
            for (i, part) in parts.enumerate() {
                let t = part.replace('\t', &" ".repeat(TAB_WIDTH));
                if !t.trim().is_empty() {
                    let gy = y + (i + 1) as f32 * lh;
                    ops.push(DrawOp::Text { x: text_x - st.scroll_x, y: gy, text: t, color: pal.dim, bold: false, italic: true });
                }
            }
        }

        // Gouttière (par-dessus le texte défilé horizontalement).
        ops.push(DrawOp::Rect { x: 0.0, y: 0.0, width: gutter, height: h, color: pal.background });
        for &l in &visible {
            let y = row_y(l);
            let n = (l + 1).to_string();
            let x = st.run_x() - (n.len() as f32 + 1.0) * m.char_width;
            // Triangle de pliage : ▸ bloc plié, ▾ bloc pliable.
            let folded = st.folds.iter().any(|f| f.0 == l);
            if folded || st.is_foldable(l) {
                let color = if folded { pal.gutter_current } else { pal.gutter_text.with_alpha(150) };
                triangle(&mut ops, st.fold_x() + 3.0, y + lh / 2.0, 7.0, !folded, color);
            }
            let color = if l == st.cursor.line { pal.gutter_current } else { pal.gutter_text };
            if st.is_run_line(l) {
                // Triangle vert ▶ (bandes verticales de hauteur décroissante).
                let (x0, cy) = (st.run_x() + 3.0, y + lh / 2.0);
                for k in 0..8 {
                    let kf = k as f32;
                    let half = 5.0 - kf * 5.0 / 8.0;
                    ops.push(DrawOp::Rect { x: x0 + kf, y: cy - half, width: 1.0, height: 2.0 * half, color: pal.run });
                }
            }
            ops.push(DrawOp::Text { x, y, text: n, color, bold: false, italic: false });
            // Point d'arrêt : disque rouge (trois rectangles), flèche si arrêté.
            let cy = y + lh / 2.0;
            if st.breakpoints.contains(&l) {
                let (cx, r) = (BREAKPOINT_COLUMN / 2.0 + 1.0, 4.5);
                ops.push(DrawOp::Rect { x: cx - r, y: cy - r + 1.5, width: 2.0 * r, height: 2.0 * r - 3.0, color: pal.error });
                ops.push(DrawOp::Rect { x: cx - r + 1.5, y: cy - r, width: 2.0 * r - 3.0, height: 2.0 * r, color: pal.error });
            }
            if st.exec_line == Some(l) {
                for k in 0..5 {
                    let kf = k as f32;
                    ops.push(DrawOp::Rect { x: 4.0 + kf * 1.6, y: cy - 5.0 + kf, width: 1.6, height: 10.0 - 2.0 * kf, color: pal.warning });
                }
            }
        }

        // Curseurs (pas quand la frappe va à la barre de recherche).
        let find_typing = st.find.as_ref().is_some_and(|f| f.focus != FindFocus::Text);
        if st.focused && st.caret_on && !find_typing {
            for s in &all_sels {
                let p = s.cursor;
                if st.is_hidden(p.line) {
                    continue;
                }
                let y = st.line_y(p.line) - st.scroll_y;
                let x = text_x + display_col(st.buf.line(p.line), p.column) as f32 * m.char_width - st.scroll_x;
                if x >= gutter && y + lh > 0.0 && y < h {
                    ops.push(DrawOp::Rect { x: x.round() - 1.0, y, width: 2.0, height: lh, color: pal.caret });
                }
            }
        }

        // Barre de défilement verticale (poignée seule, comme les barres
        // superposées de l'OS).
        if st.max_scroll_y() > 0.0 {
            let (top, height) = thumb(&st);
            ops.push(DrawOp::Rect { x: w - SCROLLBAR + 3.0, y: top, width: SCROLLBAR - 6.0, height, color: pal.scrollbar });
        }

        self.render_find(&st, &mut ops);

        // Liste de complétion, sous le mot (au-dessus s'il n'y a pas la place).
        if let (Some(c), Some(g)) = (&st.completion, st.popup_geometry()) {
            let PopupGeometry { x: px, y: py, width: pw, height: ph, rows, label_w, detail_w } = g;
            ops.push(DrawOp::Rect { x: px - 1.0, y: py - 1.0, width: pw + 2.0, height: ph + 2.0, color: pal.popup_border });
            ops.push(DrawOp::Rect { x: px, y: py, width: pw, height: ph, color: pal.popup });
            if c.shown.len() > rows {
                // Indicateur de position dans la liste.
                let track = ph - 4.0;
                let th = (track * rows as f32 / c.shown.len() as f32).max(8.0);
                let ty = py + 2.0 + (track - th) * c.top as f32 / (c.shown.len() - rows) as f32;
                ops.push(DrawOp::Rect { x: px + pw - 4.0, y: ty, width: 3.0, height: th, color: pal.scrollbar });
            }
            for (r, &i) in c.shown.iter().skip(c.top).take(rows).enumerate() {
                let it = &c.items[i];
                let ry = py + 2.0 + r as f32 * lh;
                if c.top + r == c.selected {
                    ops.push(DrawOp::Rect { x: px, y: ry, width: pw, height: lh, color: pal.popup_selected });
                }
                let mut lx = px + m.char_width * 0.5;
                if c.checked.is_none() && !c.choice {
                    // Genre de l'élément (méthode, champ, classe, mot du fichier…).
                    ops.push(DrawOp::Text { x: lx, y: ry, text: kind_marker(it.kind).into(), color: pal.dim, bold: false, italic: false });
                    lx += m.char_width * 2.0;
                }
                let label: String = match &c.checked {
                    Some(ch) => format!("{} {}", if ch[i] { "☑" } else { "☐" }, it.label),
                    None => it.label.clone(),
                }
                .chars()
                .take(label_w)
                .collect();
                ops.push(DrawOp::Text { x: lx, y: ry, text: label, color: pal.text, bold: false, italic: false });
                if detail_w > 0 && !it.detail.is_empty() {
                    let d: String = it.detail.chars().take(detail_w).collect();
                    let dx = px + pw - (d.chars().count() as f32 + 0.5) * m.char_width;
                    ops.push(DrawOp::Text { x: dx, y: ry, text: d, color: pal.dim, bold: false, italic: false });
                }
            }
        }

        // Documentation au survol, au-dessus du mot (en dessous s'il n'y a
        // pas la place).
        if let Some(hv) = &st.hover {
            let cols = hv.lines.iter().map(|l| l.chars().count()).max().unwrap_or(0).clamp(10, 90);
            let pw = (cols as f32 + 2.0) * m.char_width;
            let ph = hv.lines.len() as f32 * lh + 8.0;
            let line_text = st.buf.line(hv.at.line);
            let mut px = text_x + display_col(line_text, hv.at.column) as f32 * m.char_width - st.scroll_x - m.char_width;
            px = px.min(w - pw - SCROLLBAR).max(gutter);
            let top = st.line_y(hv.at.line) - st.scroll_y;
            let py = if top - ph - 2.0 >= 0.0 { top - ph - 2.0 } else { top + lh + 2.0 };
            ops.push(DrawOp::Rect { x: px - 1.0, y: py - 1.0, width: pw + 2.0, height: ph + 2.0, color: pal.popup_border });
            ops.push(DrawOp::Rect { x: px, y: py, width: pw, height: ph, color: pal.popup });
            for (i, l) in hv.lines.iter().enumerate() {
                let t: String = l.chars().take(cols).collect();
                let (bold, color) = if i == 0 { (true, pal.text) } else { (false, pal.dim) };
                ops.push(DrawOp::Text { x: px + m.char_width, y: py + 4.0 + i as f32 * lh, text: t, color, bold, italic: false });
            }
        }
        ops
    }
}

/// Option de la barre de recherche.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FindOption {
    Case,
    Word,
    Regex,
}

// ── Recherche et remplacement ──
impl CodeEditor {
    /// Ouvre la barre de recherche (Ctrl+F) ou de remplacement (Ctrl+H),
    /// avec le texte sélectionné ou le mot sous le curseur.
    pub fn open_find(&self, replace: bool) {
        {
            let mut st = self.st.borrow_mut();
            st.completion = None;
            st.ghost = None;
            st.hover = None;
            let seed = match st.selection_or_word() {
                Some((t, a, b)) if a.line == b.line => Some(t),
                _ => None,
            };
            let origin = st.selection().0;
            let last = st.last_find.clone();
            let f = st.find.get_or_insert_with(|| FindBar {
                query: Field::default(),
                with: Field::default(),
                replace: false,
                focus: FindFocus::Query,
                options: last.as_ref().map(|l| l.1).unwrap_or_default(),
                matches: Vec::new(),
                computed: None,
                error: None,
                note: None,
                origin,
            });
            f.origin = origin;
            match seed {
                Some(t) => f.query.set(&t),
                None if f.query.text.is_empty() => {
                    if let Some((q, _)) = last {
                        f.query.set(&q);
                    }
                }
                None => f.query.all = true,
            }
            f.replace = f.replace || replace;
            f.focus = if replace && !f.query.text.is_empty() { FindFocus::Replace } else { FindFocus::Query };
            if f.focus == FindFocus::Replace {
                f.with.all = true;
                f.with.caret = f.with.text.len();
            }
        }
        self.focus();
        self.find_changed();
    }

    /// Ferme la barre ; F3 continue avec le même motif.
    pub fn close_find(&self) {
        {
            let mut st = self.st.borrow_mut();
            let Some(f) = st.find.take() else { return };
            if !f.query.text.is_empty() {
                st.last_find = Some((f.query.text, f.options));
            }
        }
        self.redraw();
    }

    pub fn find_open(&self) -> bool {
        self.st.borrow().find.is_some()
    }

    #[cfg(test)]
    pub fn find_focus(&self) -> Option<FindFocus> {
        self.st.borrow().find.as_ref().map(|f| f.focus)
    }

    /// Motif de la barre (tests, commandes).
    #[cfg(test)]
    pub fn set_find_query(&self, q: &str) {
        if let Some(f) = self.st.borrow_mut().find.as_mut() {
            f.query.set(q);
        }
        self.find_changed();
    }

    /// Nombre d'occurrences et rang de l'occurrence sélectionnée (barre ouverte).
    #[cfg(test)]
    pub fn find_status(&self) -> Option<(usize, Option<usize>)> {
        let mut st = self.st.borrow_mut();
        st.refresh_matches();
        let cur = st.current_match();
        st.find.as_ref().map(|f| (f.matches.len(), cur))
    }

    pub fn toggle_find_option(&self, o: FindOption) {
        {
            let mut st = self.st.borrow_mut();
            let Some(f) = st.find.as_mut() else { return };
            let opts = &mut f.options;
            match o {
                FindOption::Case => opts.case_sensitive = !opts.case_sensitive,
                FindOption::Word => opts.whole_word = !opts.whole_word,
                FindOption::Regex => opts.regex = !opts.regex,
            }
        }
        self.find_changed();
    }

    /// Le motif a changé : sélectionne la première occurrence à partir de
    /// l'endroit où la recherche a commencé.
    fn find_changed(&self) {
        {
            let mut st = self.st.borrow_mut();
            st.refresh_matches();
            let Some(f) = st.find.as_ref() else { return };
            let origin = f.origin;
            if let Some(i) = find::next_from(&f.matches, origin) {
                let m = f.matches[i];
                st.select_match(m);
                st.reveal_cursor();
            } else {
                let o = origin;
                st.extra.clear();
                st.set_cursor(o, false);
            }
        }
        self.restart_blink();
        self.redraw();
        let c = self.cursor();
        self.cursor_moved.emit(&c);
    }

    /// Occurrence suivante (F3, Entrée) ou précédente (Maj+F3, Maj+Entrée).
    /// Sans motif, ouvre la barre de recherche.
    pub fn find_next(&self, back: bool) {
        let found = {
            let mut st = self.st.borrow_mut();
            if st.find_query().is_none() {
                None
            } else {
                let matches = st.current_matches();
                let (a, b) = st.selection();
                let i = if back { find::prev_from(&matches, a) } else { find::next_from(&matches, if a == b { b } else { Pos::new(a.line, a.column + 1).min(b) }) };
                Some(i.map(|i| matches[i]))
            }
        };
        match found {
            None => self.open_find(false),
            Some(None) => self.redraw(),
            Some(Some(m)) => {
                self.st.borrow_mut().select_match(m);
                self.after_change(true);
            }
        }
    }

    /// Remplace l'occurrence sélectionnée puis passe à la suivante.
    pub fn replace_one(&self) {
        let done = {
            let mut st = self.st.borrow_mut();
            st.refresh_matches();
            let (Some(i), Some(f)) = (st.current_match(), st.find.as_ref()) else {
                drop(st);
                return self.find_next(false);
            };
            let (a, b) = f.matches[i];
            let with = f.with.text.clone();
            let (q, o) = (f.query.text.clone(), f.options);
            let Ok(Some(re)) = find::compile(&q, o) else { return };
            let found = st.buf.range(a, b);
            let text = find::replacement(&re, o, &found, &with);
            st.buf.undo_boundary();
            let end = st.edit(a, b, &text);
            st.buf.undo_boundary();
            st.extra.clear();
            st.set_cursor(end, false);
            st.refresh_matches();
            let next = st.find.as_ref().and_then(|f| find::next_from(&f.matches, end).map(|i| f.matches[i]));
            if let Some(m) = next {
                st.select_match(m);
            }
            true
        };
        if done {
            self.after_change(true);
        }
    }

    /// Remplace toutes les occurrences (un seul pas d'annulation) ; renvoie
    /// leur nombre.
    pub fn replace_all(&self) -> usize {
        let n = {
            let mut st = self.st.borrow_mut();
            st.refresh_matches();
            let Some(f) = st.find.as_ref() else { return 0 };
            let (q, o, with) = (f.query.text.clone(), f.options, f.with.text.clone());
            let matches = f.matches.clone();
            let Ok(Some(re)) = find::compile(&q, o) else { return 0 };
            if matches.is_empty() {
                return 0;
            }
            st.buf.undo_boundary();
            for &(a, b) in matches.iter().rev() {
                let found = st.buf.range(a, b);
                let text = find::replacement(&re, o, &found, &with);
                st.edit(a, b, &text);
            }
            st.buf.undo_boundary();
            st.extra.clear();
            let c = st.cursor.min(st.last_pos());
            let c = Pos::new(c.line, floor_char(st.buf.line(c.line), c.column.min(st.line_len(c.line))));
            st.set_cursor(c, false);
            st.refresh_matches();
            let n = matches.len();
            if let Some(f) = st.find.as_mut() {
                f.note = Some(if n == 1 { "1 remplacement".into() } else { format!("{n} remplacements") });
            }
            n
        };
        self.after_change(false);
        n
    }

    /// Touche quand un champ de la barre a le focus.
    fn on_find_key(&self, k: KeyEvent) {
        let Modifiers { primary, shift, alt } = k.modifiers;
        let focus = self.st.borrow().find.as_ref().map_or(FindFocus::Text, |f| f.focus);
        match k.key {
            Key::Escape => {
                self.close_find();
                return;
            }
            Key::Enter if primary => {
                self.replace_all();
                return;
            }
            Key::Enter if focus == FindFocus::Replace && !shift => return self.replace_one(),
            Key::Enter => return self.find_next(shift),
            Key::Up => return self.find_next(true),
            Key::Down => return self.find_next(false),
            Key::Tab => {
                if let Some(f) = self.st.borrow_mut().find.as_mut() {
                    if f.replace {
                        f.focus = if f.focus == FindFocus::Query { FindFocus::Replace } else { FindFocus::Query };
                        let field = if f.focus == FindFocus::Query { &mut f.query } else { &mut f.with };
                        field.all = true;
                        field.caret = field.text.len();
                    }
                }
                self.redraw();
                return;
            }
            Key::Char('c') if alt => return self.toggle_find_option(FindOption::Case),
            Key::Char('w') if alt => return self.toggle_find_option(FindOption::Word),
            Key::Char('r') if alt => return self.toggle_find_option(FindOption::Regex),
            Key::Char('z') | Key::Char('y') if primary => {
                let redo = k.key == Key::Char('y') || shift;
                self.st.borrow_mut().undo(redo);
                self.after_change(true);
                return;
            }
            Key::Char('a') if primary => {
                if let Some(f) = self.st.borrow_mut().find.as_mut() {
                    let field = if f.focus == FindFocus::Replace { &mut f.with } else { &mut f.query };
                    field.all = true;
                }
                self.redraw();
                return;
            }
            Key::Char('c') | Key::Char('x') if primary => {
                let changed = {
                    let mut st = self.st.borrow_mut();
                    let Some(f) = st.find.as_mut() else { return };
                    let field = if f.focus == FindFocus::Replace { &mut f.with } else { &mut f.query };
                    nativeui::clipboard::set_text(&field.text);
                    if k.key == Key::Char('x') {
                        field.text.clear();
                        field.caret = 0;
                        true
                    } else {
                        false
                    }
                };
                if changed && focus == FindFocus::Query {
                    self.find_changed();
                } else {
                    self.redraw();
                }
                return;
            }
            Key::Char('v') if primary => {
                let w = self.weak.borrow().clone();
                nativeui::clipboard::request_text(move |text| {
                    let (Some(me), Some(text)) = (w.upgrade(), text) else { return };
                    me.find_insert(&text);
                });
                return;
            }
            Key::Backspace | Key::Delete | Key::Left | Key::Right | Key::Home | Key::End => {
                let changed = {
                    let mut st = self.st.borrow_mut();
                    let Some(f) = st.find.as_mut() else { return };
                    let field = if f.focus == FindFocus::Replace { &mut f.with } else { &mut f.query };
                    field.key(k.key, primary)
                };
                self.restart_blink();
                if changed && focus == FindFocus::Query {
                    self.find_changed();
                } else {
                    self.redraw();
                }
                return;
            }
            _ => {}
        }
        // F3, F5… : aux actions de l'interface.
        self.unhandled_key.emit(&k);
    }

    /// Texte tapé ou collé dans le champ qui a le focus.
    fn find_insert(&self, text: &str) {
        let focus = {
            let mut st = self.st.borrow_mut();
            let Some(f) = st.find.as_mut() else { return };
            let focus = f.focus;
            match focus {
                FindFocus::Query => f.query.insert(text),
                FindFocus::Replace => f.with.insert(text),
                FindFocus::Text => return,
            }
            focus
        };
        self.restart_blink();
        if focus == FindFocus::Query {
            self.find_changed();
        } else {
            self.redraw();
        }
    }

    fn find_has_focus(&self) -> bool {
        self.st.borrow().find.as_ref().is_some_and(|f| f.focus != FindFocus::Text)
    }

    /// Clic dans la barre de recherche ; `false` s'il est ailleurs.
    fn on_find_pointer(&self, p: PointerEvent) -> bool {
        let part = {
            let st = self.st.borrow();
            let Some(g) = st.find_geometry() else { return false };
            if p.x < g.x || p.x > g.x + g.width || p.y < g.y || p.y > g.y + g.height {
                return false;
            }
            if p.phase != PointerPhase::Down || p.button != MouseButton::Primary {
                return true;
            }
            g.part_at(p.x, p.y)
        };
        match part {
            Some(FindPart::Query) | Some(FindPart::Replace) => {
                if let Some(f) = self.st.borrow_mut().find.as_mut() {
                    f.focus = if part == Some(FindPart::Query) { FindFocus::Query } else { FindFocus::Replace };
                    let field = if f.focus == FindFocus::Query { &mut f.query } else { &mut f.with };
                    field.all = p.clicks >= 2;
                    field.caret = field.text.len();
                }
                self.focus();
                self.restart_blink();
                self.redraw();
            }
            Some(FindPart::Case) => self.toggle_find_option(FindOption::Case),
            Some(FindPart::Word) => self.toggle_find_option(FindOption::Word),
            Some(FindPart::Regex) => self.toggle_find_option(FindOption::Regex),
            Some(FindPart::Prev) => self.find_next(true),
            Some(FindPart::Next) => self.find_next(false),
            Some(FindPart::Close) => self.close_find(),
            Some(FindPart::ToggleReplace) => {
                if let Some(f) = self.st.borrow_mut().find.as_mut() {
                    f.replace = !f.replace;
                    if !f.replace && f.focus == FindFocus::Replace {
                        f.focus = FindFocus::Query;
                    }
                }
                self.redraw();
            }
            Some(FindPart::ReplaceOne) => self.replace_one(),
            Some(FindPart::ReplaceAll) => {
                self.replace_all();
            }
            None => {}
        }
        true
    }
}

// ── Curseurs multiples ──
impl CodeEditor {
    /// Nombre de curseurs.
    pub fn cursor_count(&self) -> usize {
        self.st.borrow().extra.len() + 1
    }

    /// Ctrl+D : sélectionne le mot sous le curseur, puis ajoute un curseur
    /// sur l'occurrence suivante de la sélection.
    pub fn add_next_occurrence(&self) {
        {
            let mut st = self.st.borrow_mut();
            st.completion = None;
            if !st.has_selection() {
                let Some((_, a, b)) = st.selection_or_word() else { return };
                st.anchor = a;
                st.cursor = b;
            } else {
                let (a, b) = st.selection();
                let needle = st.buf.range(a, b);
                let (v, _) = st.sels();
                // Cherche après le dernier curseur ajouté (le principal), en
                // rebouclant, une occurrence qui n'est pas déjà sélectionnée.
                let Ok(Some(re)) = find::compile(&needle, FindOptions { case_sensitive: true, ..Default::default() }) else { return };
                let all = find::find_all(&re, st.buf.line_count(), |i| st.buf.line(i));
                let taken = |m: &(Pos, Pos)| v.iter().any(|s| s.start() == m.0 && s.end() == m.1);
                let start = find::next_from(&all, b).unwrap_or(0);
                let next = (0..all.len()).map(|k| all[(start + k) % all.len()]).find(|m| !taken(m));
                let Some(m) = next else { return };
                st.unfold_around(m.0.line);
                st.add_sel(Sel { anchor: m.0, cursor: m.1 });
            }
        }
        self.after_change(true);
    }

    /// Ctrl+Maj+L : un curseur sur chaque occurrence (du motif de la barre
    /// de recherche ouverte, sinon de la sélection ou du mot).
    pub fn select_all_occurrences(&self) {
        {
            let mut st = self.st.borrow_mut();
            st.completion = None;
            let matches = if st.find.as_ref().is_some_and(|f| !f.query.text.is_empty()) {
                st.current_matches()
            } else {
                let Some((needle, _, _)) = st.selection_or_word() else { return };
                let Ok(Some(re)) = find::compile(&needle, FindOptions { case_sensitive: true, ..Default::default() }) else { return };
                find::find_all(&re, st.buf.line_count(), |i| st.buf.line(i))
            };
            if matches.is_empty() {
                return;
            }
            let cur = st.cursor;
            let primary = matches.iter().position(|m| m.0 <= cur && cur <= m.1).unwrap_or(0);
            let v: Vec<Sel> = matches.iter().map(|m| Sel { anchor: m.0, cursor: m.1 }).collect();
            st.find = st.find.take().map(|mut f| {
                f.focus = FindFocus::Text;
                f
            });
            for m in &matches {
                st.unfold_around(m.0.line);
            }
            st.set_sels(v, primary);
        }
        self.after_change(true);
        self.focus();
    }

    /// Ctrl+Alt+↑/↓ : ajoute un curseur sur la ligne au-dessus ou en dessous.
    pub fn add_cursor_vertical(&self, up: bool) {
        {
            let mut st = self.st.borrow_mut();
            let (v, _) = st.sels();
            let edge = if up { v.first() } else { v.last() }.map(|s| s.cursor).unwrap_or(st.cursor);
            let col = display_col(st.buf.line(edge.line), edge.column);
            let p = st.vertical_from(edge, col, if up { -1 } else { 1 });
            if p.line == edge.line {
                return;
            }
            let mut v = v;
            v.push(Sel::caret(p));
            let n = v.len() - 1;
            st.set_sels(v, n);
        }
        self.after_change(true);
    }

    /// Touche avec plusieurs curseurs ; `false` : à traiter normalement
    /// (après retour à un seul curseur).
    fn multi_key(&self, k: KeyEvent) -> bool {
        let Modifiers { primary, shift, alt } = k.modifiers;
        let mut st = self.st.borrow_mut();
        match k.key {
            Key::Escape => {
                st.extra.clear();
            }
            Key::Left | Key::Right if !alt => {
                let right = k.key == Key::Right;
                st.move_each(shift, |st, s| {
                    if !s.is_empty() && !shift && !primary {
                        if right { s.end() } else { s.start() }
                    } else if right {
                        st.right(s.cursor, primary)
                    } else {
                        st.left(s.cursor, primary)
                    }
                });
            }
            Key::Up | Key::Down if !primary && !alt => {
                let d = if k.key == Key::Up { -1 } else { 1 };
                st.move_each(shift, |st, s| st.vertical_from(s.cursor, display_col(st.buf.line(s.cursor.line), s.cursor.column), d));
            }
            Key::Home | Key::End if !primary => {
                let end = k.key == Key::End;
                st.move_each(shift, |st, s| {
                    let line = st.buf.line(s.cursor.line);
                    if end {
                        Pos::new(s.cursor.line, line.len())
                    } else {
                        let first = leading_whitespace(line).len();
                        Pos::new(s.cursor.line, if s.cursor.column == first { 0 } else { first })
                    }
                });
            }
            Key::Backspace | Key::Delete => {
                let back = k.key == Key::Backspace;
                st.edit_each(|st, s| {
                    if !s.is_empty() {
                        (s.start(), s.end(), String::new())
                    } else if back {
                        (st.left(s.cursor, primary), s.cursor, String::new())
                    } else {
                        (s.cursor, st.right(s.cursor, primary), String::new())
                    }
                });
            }
            Key::Enter if !primary && !shift => {
                st.edit_each(|st, s| {
                    let line = st.buf.line(s.start().line);
                    let mut indent = leading_whitespace(line).to_string();
                    indent.truncate(s.start().column.min(indent.len()));
                    (s.start(), s.end(), format!("\n{indent}"))
                });
            }
            Key::Tab if !shift => {
                st.edit_each(|st, s| {
                    let col = display_col(st.buf.line(s.start().line), s.start().column);
                    (s.start(), s.end(), " ".repeat(TAB_WIDTH - col % TAB_WIDTH))
                });
            }
            Key::Char('c') | Key::Char('x') if primary => {
                let (v, _) = st.sels();
                let whole = v.iter().all(Sel::is_empty);
                let parts: Vec<String> = v.iter().map(|s| if whole { st.buf.line(s.cursor.line).to_string() } else { st.buf.range(s.start(), s.end()) }).collect();
                let mut text = parts.join("\n");
                if whole {
                    text.push('\n');
                }
                nativeui::clipboard::set_text(&text);
                if k.key == Key::Char('x') {
                    st.edit_each(|st, s| if whole { let (a, b) = st.line_span(s.cursor.line); (a, b, String::new()) } else { (s.start(), s.end(), String::new()) });
                } else {
                    drop(st);
                    self.redraw();
                    return true;
                }
            }
            Key::Char('v') if primary => {
                drop(st);
                let w = self.weak.borrow().clone();
                nativeui::clipboard::request_text(move |text| {
                    let (Some(me), Some(text)) = (w.upgrade(), text) else { return };
                    me.paste_multi(&text);
                });
                return true;
            }
            _ => {
                st.extra.clear();
                return false;
            }
        }
        drop(st);
        self.after_change(true);
        true
    }

    /// Collage avec plusieurs curseurs : une ligne par curseur si le texte
    /// en a autant, sinon tout le texte à chaque curseur.
    fn paste_multi(&self, text: &str) {
        {
            let mut st = self.st.borrow_mut();
            let n = st.extra.len() + 1;
            let lines: Vec<String> = text.strip_suffix('\n').unwrap_or(text).split('\n').map(|l| l.trim_end_matches('\r').to_string()).collect();
            let (v, _) = st.sels();
            let per = lines.len() == n && n > 1;
            let order: Vec<Pos> = v.iter().map(|s| s.start()).collect();
            st.edit_each(|_, s| {
                let i = order.iter().position(|p| *p == s.start()).unwrap_or(0);
                (s.start(), s.end(), if per { lines[i].clone() } else { text.to_string() })
            });
        }
        self.after_change(true);
    }

    /// Texte tapé avec plusieurs curseurs (sans paires automatiques).
    fn type_multi(&self, text: &str) {
        self.st.borrow_mut().edit_each_as(true, |_, s| (s.start(), s.end(), text.to_string()));
        self.after_change(true);
    }
}

// ── Lignes ──
impl CodeEditor {
    /// Lignes touchées par la sélection principale (un seul curseur ensuite).
    fn primary_lines(st: &mut State) -> (usize, usize) {
        st.extra.clear();
        let r = st.selected_lines();
        (*r.start(), *r.end())
    }

    /// Alt+↑/↓ : déplace les lignes sélectionnées.
    pub fn move_lines(&self, up: bool) {
        {
            let mut st = self.st.borrow_mut();
            let (a, b) = Self::primary_lines(&mut st);
            let n = st.buf.line_count();
            if (up && a == 0) || (!up && b + 1 >= n) {
                return;
            }
            let other = if up { a - 1 } else { b + 1 };
            let block: Vec<String> = (a..=b).map(|l| st.buf.line(l).to_string()).collect();
            let moved = st.buf.line(other).to_string();
            let mut lines = Vec::with_capacity(block.len() + 1);
            if up {
                lines.extend(block.iter().cloned());
                lines.push(moved);
            } else {
                lines.push(moved);
                lines.extend(block.iter().cloned());
            }
            let (from, to) = (a.min(other), b.max(other));
            st.buf.undo_boundary();
            let end_col = st.line_len(to);
            st.edit(Pos::new(from, 0), Pos::new(to, end_col), &lines.join("\n"));
            st.buf.undo_boundary();
            let d: isize = if up { -1 } else { 1 };
            let mv = |p: Pos| Pos::new((p.line as isize + d) as usize, p.column);
            let (an, cu) = (mv(st.anchor), mv(st.cursor));
            st.anchor = an;
            st.cursor = cu;
            st.typing = false;
        }
        self.after_change(true);
    }

    /// Maj+Alt+↑/↓ : copie les lignes sélectionnées au-dessus ou en dessous.
    pub fn copy_lines(&self, up: bool) {
        {
            let mut st = self.st.borrow_mut();
            let (a, b) = Self::primary_lines(&mut st);
            let block: Vec<String> = (a..=b).map(|l| st.buf.line(l).to_string()).collect();
            let text = block.join("\n");
            st.buf.undo_boundary();
            let end = Pos::new(b, st.line_len(b));
            st.edit(end, end, &format!("\n{text}"));
            st.buf.undo_boundary();
            if !up {
                let d = b - a + 1;
                let mv = |p: Pos| Pos::new(p.line + d, p.column);
                let (an, cu) = (mv(st.anchor), mv(st.cursor));
                st.anchor = an;
                st.cursor = cu;
            }
            st.typing = false;
        }
        self.after_change(true);
    }

    /// Ctrl+Maj+K : supprime les lignes sélectionnées.
    pub fn delete_lines(&self) {
        {
            let mut st = self.st.borrow_mut();
            let (a, b) = Self::primary_lines(&mut st);
            let n = st.buf.line_count();
            let (from, to) = if b + 1 < n { (Pos::new(a, 0), Pos::new(b + 1, 0)) } else if a > 0 { (Pos::new(a - 1, st.line_len(a - 1)), Pos::new(b, st.line_len(b))) } else { (Pos::new(0, 0), Pos::new(b, st.line_len(b))) };
            let goal = display_col(st.buf.line(st.cursor.line), st.cursor.column);
            st.buf.undo_boundary();
            st.edit(from, to, "");
            st.buf.undo_boundary();
            let l = a.min(st.buf.line_count() - 1);
            let p = Pos::new(l, byte_at_col(st.buf.line(l), goal));
            st.set_cursor(p, false);
        }
        self.after_change(true);
    }

    /// Ctrl+G : va à la ligne `line` (à partir de 1) et à la colonne `column`
    /// (à partir de 1, colonne d'affichage).
    pub fn go_to_line(&self, line: usize, column: Option<usize>) {
        let p = {
            let mut st = self.st.borrow_mut();
            st.extra.clear();
            let l = line.saturating_sub(1).min(st.buf.line_count() - 1);
            st.unfold_around(l);
            let text = st.buf.line(l);
            let col = column.map_or_else(|| leading_whitespace(text).len(), |c| byte_at_col(text, c.saturating_sub(1)));
            Pos::new(l, col)
        };
        self.goto(p);
    }
}

// ── Pliage ──
impl CodeEditor {
    /// Ctrl+- : plie le bloc du curseur (le plus proche qui l'entoure).
    pub fn fold(&self) {
        {
            let mut st = self.st.borrow_mut();
            let l = st.cursor.line;
            let Some(h) = st.enclosing_block(l) else { return };
            st.fold_line(h);
        }
        self.after_change(true);
    }

    /// Ctrl+= : déplie le bloc du curseur.
    pub fn unfold(&self) {
        {
            let mut st = self.st.borrow_mut();
            let l = st.cursor.line;
            // Pli dont l'en-tête est la ligne du curseur, sinon le plus proche qui la contient.
            let target = st.folds.iter().find(|f| f.0 == l).copied().or_else(|| st.folds.iter().filter(|f| f.0 < l && l <= f.1).max_by_key(|f| f.0).copied());
            let Some(t) = target else { return };
            st.folds.retain(|f| *f != t);
            st.refresh_hidden();
        }
        self.after_change(true);
    }

    /// Ctrl+Alt+- : plie tous les blocs.
    pub fn fold_all(&self) {
        {
            let mut st = self.st.borrow_mut();
            let n = st.buf.line_count();
            let mut folds = Vec::new();
            for l in 0..n {
                if let Some(e) = st.fold_end(l) {
                    folds.push((l, e));
                }
            }
            st.folds = folds;
            st.refresh_hidden();
            st.after_fold();
        }
        self.after_change(true);
    }

    /// Ctrl+Alt+= : déplie tout.
    pub fn unfold_all(&self) {
        {
            let mut st = self.st.borrow_mut();
            st.folds.clear();
            st.hidden.clear();
            st.clamp_scroll();
        }
        self.after_change(true);
    }

    /// Plie ou déplie le bloc ouvert par la ligne `l` (clic dans la gouttière).
    pub fn toggle_fold(&self, l: usize) {
        {
            let mut st = self.st.borrow_mut();
            if st.folds.iter().any(|f| f.0 == l) {
                st.folds.retain(|f| f.0 != l);
                st.refresh_hidden();
            } else if !st.fold_line(l) {
                return;
            }
            st.clamp_scroll();
        }
        self.after_change(false);
    }

    /// Lignes visibles (tests).
    #[cfg(test)]
    pub fn visible_line_count(&self) -> usize {
        self.st.borrow().row_count()
    }
}

/// Triangle plein (▾ vers le bas, ▸ vers la droite) dessiné en bandes de
/// 1 px : pas de dépendance aux glyphes de la police.
fn triangle(ops: &mut Vec<DrawOp>, x: f32, cy: f32, size: f32, down: bool, color: Color) {
    let n = size.round() as usize;
    for k in 0..n {
        let kf = k as f32;
        let half = (size - kf) / 2.0;
        if down {
            // Bandes horizontales de largeur décroissante.
            ops.push(DrawOp::Rect { x: x + kf / 2.0, y: cy - size / 4.0 + kf / 2.0, width: (size - kf).max(1.0), height: 1.0, color });
        } else {
            ops.push(DrawOp::Rect { x: x + size / 4.0 + kf / 2.0, y: cy - half, width: 1.0, height: (2.0 * half).max(1.0), color });
        }
    }
}

impl CodeEditor {
    /// Barre de recherche : champs, options, compteur, boutons.
    fn render_find(&self, st: &State, ops: &mut Vec<DrawOp>) {
        let (Some(f), Some(g)) = (st.find.as_ref(), st.find_geometry()) else { return };
        let pal = st.palette;
        let m = st.m();
        let cw = m.char_width;
        let border = |ops: &mut Vec<DrawOp>, (x, y, w, h): (f32, f32, f32, f32), color: Color| {
            for (rx, ry, rw, rh) in [(x, y, w, 1.0), (x, y + h - 1.0, w, 1.0), (x, y, 1.0, h), (x + w - 1.0, y, 1.0, h)] {
                ops.push(DrawOp::Rect { x: rx, y: ry, width: rw, height: rh, color });
            }
        };
        ops.push(DrawOp::Rect { x: g.x - 1.0, y: g.y, width: g.width + 2.0, height: g.height + 1.0, color: pal.popup_border });
        ops.push(DrawOp::Rect { x: g.x, y: g.y, width: g.width, height: g.height, color: pal.popup });
        let label = |ops: &mut Vec<DrawOp>, r: (f32, f32, f32, f32), text: &str, color: Color| {
            let tw = text.chars().count() as f32 * cw;
            ops.push(DrawOp::Text { x: r.0 + (r.2 - tw) / 2.0, y: r.1 + 1.0, text: text.into(), color, bold: false, italic: false });
        };
        let accent = pal.find_current;
        let field = |ops: &mut Vec<DrawOp>, part: FindPart, fd: &Field, placeholder: &str, focused: bool| {
            let r = g.rect(part);
            ops.push(DrawOp::Rect { x: r.0, y: r.1, width: r.2, height: r.3, color: pal.background });
            border(ops, r, if focused { accent } else { pal.popup_border });
            let cols = ((r.2 - 8.0) / cw).floor().max(1.0) as usize;
            if fd.text.is_empty() {
                ops.push(DrawOp::Text { x: r.0 + 4.0, y: r.1 + 1.0, text: placeholder.into(), color: pal.dim, bold: false, italic: true });
            } else {
                // Fin du texte visible si le champ est trop court.
                let total = display_col(&fd.text, usize::MAX);
                let caret_col = display_col(&fd.text, fd.caret);
                let skip = if caret_col > cols { caret_col - cols } else { 0 }.min(total);
                let (shown, _) = visible_slice(&fd.text, skip, skip + cols);
                if fd.all && focused {
                    let wsel = (shown.chars().count() as f32 * cw).min(r.2 - 8.0);
                    ops.push(DrawOp::Rect { x: r.0 + 4.0, y: r.1 + 2.0, width: wsel, height: r.3 - 4.0, color: pal.selection });
                }
                ops.push(DrawOp::Text { x: r.0 + 4.0, y: r.1 + 1.0, text: shown, color: pal.text, bold: false, italic: false });
            }
            if focused && st.caret_on && st.focused {
                let skip = display_col(&fd.text, fd.caret).saturating_sub(cols);
                let x = r.0 + 4.0 + (display_col(&fd.text, fd.caret) - skip) as f32 * cw;
                ops.push(DrawOp::Rect { x: x.round(), y: r.1 + 2.0, width: 1.5, height: r.3 - 4.0, color: pal.caret });
            }
        };
        // Bascule du remplacement.
        let r = g.rect(FindPart::ToggleReplace);
        triangle(ops, r.0 + (r.2 - 8.0) / 2.0, r.1 + r.3 / 2.0, 8.0, f.replace, pal.dim);
        field(ops, FindPart::Query, &f.query, "Rechercher", f.focus == FindFocus::Query);
        for (part, text, on) in [(FindPart::Case, "Aa", f.options.case_sensitive), (FindPart::Word, "Mot", f.options.whole_word), (FindPart::Regex, ".*", f.options.regex)] {
            let r = g.rect(part);
            if on {
                ops.push(DrawOp::Rect { x: r.0, y: r.1, width: r.2, height: r.3, color: pal.popup_selected });
                border(ops, r, accent);
            }
            label(ops, r, text, if on { pal.text } else { pal.dim });
        }
        // Compteur ou message.
        let r = g.rect(FindPart::Regex);
        let (status, color) = if let Some(e) = &f.error {
            (format!("Erreur : {e}"), pal.error)
        } else if let Some(n) = &f.note {
            (n.clone(), pal.dim)
        } else if f.query.text.is_empty() {
            (String::new(), pal.dim)
        } else if f.matches.is_empty() {
            ("Aucun résultat".into(), pal.error)
        } else {
            let n = f.matches.len();
            let total = if n >= find::MAX_MATCHES { format!("{n}+") } else { n.to_string() };
            match st.current_match() {
                Some(i) => (format!("{} sur {total}", i + 1), pal.text),
                None => (format!("{total} trouvé{}", if n > 1 { "s" } else { "" }), pal.text),
            }
        };
        if !status.is_empty() {
            let t: String = status.chars().take(15).collect();
            ops.push(DrawOp::Text { x: r.0 + r.2 + 8.0, y: r.1 + 1.0, text: t, color, bold: false, italic: false });
        }
        for (part, text) in [(FindPart::Prev, "↑"), (FindPart::Next, "↓"), (FindPart::Close, "×")] {
            label(ops, g.rect(part), text, pal.text);
        }
        if f.replace {
            field(ops, FindPart::Replace, &f.with, "Remplacer", f.focus == FindFocus::Replace);
            for (part, text) in [(FindPart::ReplaceOne, "Remplacer"), (FindPart::ReplaceAll, "Tout")] {
                let r = g.rect(part);
                ops.push(DrawOp::Rect { x: r.0, y: r.1, width: r.2, height: r.3, color: pal.occurrence });
                label(ops, r, text, pal.text);
            }
        }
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

    fn texts(ops: &[DrawOp]) -> Vec<(String, Color)> {
        ops.iter()
            .filter_map(|o| match o {
                DrawOp::Text { text, color, .. } => Some((text.clone(), *color)),
                _ => None,
            })
            .collect()
    }

    fn item(label: &str) -> CompletionItem {
        lsp::parse_completion(&serde_json::json!([{ "label": label }])).remove(0)
    }

    fn alt(k: Key) -> K {
        K { key: k, modifiers: Modifiers { alt: true, ..Default::default() } }
    }

    #[test]
    fn find_bar_searches_navigates_and_replaces() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("total = 1\nTotal = total + 2\nsoustotal\n");
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::FocusChanged(id, true));
        // Ctrl+F avec le curseur sur « total » : le mot devient le motif.
        ed.open_find(false);
        assert_eq!(ed.find_focus(), Some(FindFocus::Query));
        assert_eq!(ed.find_status(), Some((4, Some(0))), "casse ignorée : total, Total, total, soustotal");
        // Alt+C : casse respectée ; Alt+W : mot entier.
        b.fire(UiEvent::KeyPressed(id, alt(Key::Char('c'))));
        assert_eq!(ed.find_status().unwrap().0, 3);
        b.fire(UiEvent::KeyPressed(id, alt(Key::Char('w'))));
        assert_eq!(ed.find_status().unwrap().0, 2);
        // Entrée : suivante ; Maj+Entrée : précédente (en rebouclant).
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        assert_eq!(ed.selection(), (Pos::new(1, 8), Pos::new(1, 13)));
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        assert_eq!(ed.selection(), (Pos::new(0, 0), Pos::new(0, 5)));
        b.fire(UiEvent::KeyPressed(id, shift(Key::Enter)));
        assert_eq!(ed.selection().0, Pos::new(1, 8));
        // La frappe remplace le motif (tout sélectionné) et cherche aussitôt.
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('a'))));
        b.fire(UiEvent::TextInput(id, "Tot".into()));
        assert_eq!(ed.find_status().unwrap().0, 0, "mot entier : « Tot » n'est pas un mot");
        b.fire(UiEvent::KeyPressed(id, alt(Key::Char('w'))));
        assert_eq!(ed.find_status(), Some((1, Some(0))));
        assert!(texts(&ed.render()).iter().any(|(t, _)| t == "1 sur 1"));
        // Expression régulière invalide : message, aucune occurrence.
        b.fire(UiEvent::KeyPressed(id, alt(Key::Char('r'))));
        b.fire(UiEvent::TextInput(id, "(".into()));
        assert_eq!(ed.find_status().unwrap().0, 0);
        assert!(texts(&ed.render()).iter().any(|(t, _)| t.starts_with("Erreur")));
        // Échap ferme la barre ; F3 continue avec le dernier motif.
        b.fire(UiEvent::KeyPressed(id, key(Key::Escape)));
        assert!(!ed.find_open());
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Home)));

        // Ctrl+H : remplacer, avec les groupes de l'expression régulière.
        // Le mot sous le curseur est déjà le motif : la frappe va au champ Remplacer.
        ed.open_find(true);
        assert_eq!(ed.find_focus(), Some(FindFocus::Replace));
        b.fire(UiEvent::KeyPressed(id, key(Key::Tab)));
        assert_eq!(ed.find_focus(), Some(FindFocus::Query));
        ed.set_find_query(r"(\w+) = (\d)");
        assert_eq!(ed.find_status(), Some((1, Some(0))));
        b.fire(UiEvent::KeyPressed(id, key(Key::Tab)));
        b.fire(UiEvent::TextInput(id, "$1 := $2".into()));
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Enter)));
        assert_eq!(ed.contents(), "total := 1\nTotal = total + 2\nsoustotal\n");
    }

    #[test]
    fn replace_one_and_all_are_undoable() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("a1 a2\na3\n");
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::FocusChanged(id, true));
        b.fire(UiEvent::CanvasResized(id, 900.0, 400.0));
        ed.open_find(true);
        ed.set_find_query("a");
        assert_eq!(ed.find_status(), Some((3, Some(0))));
        b.fire(UiEvent::TextInput(id, "b".into()));
        assert_eq!(ed.find_focus(), Some(FindFocus::Replace));
        assert_eq!(ed.find_status(), Some((3, Some(0))));
        // Entrée dans le champ Remplacer : remplace l'occurrence courante et passe à la suivante.
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        assert_eq!(ed.contents(), "b1 a2\na3\n");
        assert_eq!(ed.find_status(), Some((2, Some(0))));
        // Ctrl+Entrée : tout remplacer, en un seul pas d'annulation.
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Enter)));
        assert_eq!(ed.contents(), "b1 b2\nb3\n");
        assert!(texts(&ed.render()).iter().any(|(t, _)| t == "2 remplacements"));
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('z'))));
        assert_eq!(ed.contents(), "b1 a2\na3\n");
        // Clic dans le texte : la frappe revient au document, la barre reste.
        let (tx, lh) = {
            let st = ed.st.borrow();
            (st.text_x(), st.m().line_height)
        };
        b.fire(UiEvent::Pointer(id, PointerEvent { phase: PointerPhase::Down, x: tx + 1.0, y: lh * 1.5, button: MouseButton::Primary, clicks: 1, modifiers: Modifiers::default() }));
        assert_eq!(ed.find_focus(), Some(FindFocus::Text));
        b.fire(UiEvent::TextInput(id, "x".into()));
        assert_eq!(ed.contents(), "b1 a2\nxa3\n");
        // Les boutons de la barre répondent au clic.
        let g = ed.st.borrow().find_geometry().unwrap();
        let (x, y, w, h) = g.rect(FindPart::Close);
        b.fire(UiEvent::Pointer(id, PointerEvent { phase: PointerPhase::Down, x: x + w / 2.0, y: y + h / 2.0, button: MouseButton::Primary, clicks: 1, modifiers: Modifiers::default() }));
        assert!(!ed.find_open());
    }

    #[test]
    fn multiple_cursors_type_delete_and_paste_together() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("let a = x;\nlet b = x;\nlet c = y;\n");
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::FocusChanged(id, true));
        // Ctrl+D : le mot, puis l'occurrence suivante.
        ed.goto(Pos::new(0, 8));
        ed.add_next_occurrence();
        assert_eq!(ed.selected_text(), "x");
        assert_eq!(ed.cursor_count(), 1);
        ed.add_next_occurrence();
        assert_eq!(ed.cursor_count(), 2);
        for c in ["v", "a", "l", "e", "u", "r"] {
            b.fire(UiEvent::TextInput(id, c.into()));
        }
        assert_eq!(ed.contents(), "let a = valeur;\nlet b = valeur;\nlet c = y;\n");
        // Le mot tapé est un seul pas d'annulation.
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('z'))));
        assert_eq!(ed.contents(), "let a = x;\nlet b = x;\nlet c = y;\n");
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('y'))));
        assert_eq!(ed.contents(), "let a = valeur;\nlet b = valeur;\nlet c = y;\n");
        ed.goto(Pos::new(0, 14));
        ed.add_cursor_vertical(false);
        b.fire(UiEvent::KeyPressed(id, key(Key::Backspace)));
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Backspace)));
        assert_eq!(ed.contents(), "let a = ;\nlet b = ;\nlet c = y;\n");
        // Une ligne collée par curseur.
        nativeui::clipboard::set_text("1\n2\n");
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('v'))));
        assert_eq!(ed.contents(), "let a = 1;\nlet b = 2;\nlet c = y;\n");
        // Un seul pas d'annulation par frappe.
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('z'))));
        assert_eq!(ed.contents(), "let a = ;\nlet b = ;\nlet c = y;\n");
        assert_eq!(ed.cursor_count(), 1, "annuler revient à un curseur");

        // Ctrl+Alt+↓ : curseurs alignés sur les lignes suivantes ; Home et frappe.
        ed.goto(Pos::new(0, 3));
        ed.add_cursor_vertical(false);
        ed.add_cursor_vertical(false);
        assert_eq!(ed.cursor_count(), 3);
        b.fire(UiEvent::KeyPressed(id, key(Key::Home)));
        b.fire(UiEvent::TextInput(id, "// ".into()));
        assert_eq!(ed.contents(), "// let a = ;\n// let b = ;\n// let c = y;\n");
        // Échap : un seul curseur.
        b.fire(UiEvent::KeyPressed(id, key(Key::Escape)));
        assert_eq!(ed.cursor_count(), 1);

        // Ctrl+Maj+L : toutes les occurrences du mot.
        ed.goto(Pos::new(0, 4));
        ed.select_all_occurrences();
        assert_eq!(ed.cursor_count(), 3);
        b.fire(UiEvent::TextInput(id, "var".into()));
        assert_eq!(ed.contents(), "// var a = ;\n// var b = ;\n// var c = y;\n");

        // Alt+clic : ajoute un curseur ; Alt+clic au même endroit le retire.
        b.fire(UiEvent::KeyPressed(id, key(Key::Escape)));
        b.fire(UiEvent::CanvasResized(id, 600.0, 400.0));
        let (tx, cw, lh) = {
            let st = ed.st.borrow();
            (st.text_x(), st.m().char_width, st.m().line_height)
        };
        let click = |col: f32, line: f32| PointerEvent { phase: PointerPhase::Down, x: tx + col * cw + 1.0, y: line * lh + 2.0, button: MouseButton::Primary, clicks: 1, modifiers: Modifiers { alt: true, ..Default::default() } };
        b.fire(UiEvent::Pointer(id, click(0.0, 2.0)));
        assert_eq!(ed.cursor_count(), 2);
        b.fire(UiEvent::Pointer(id, click(0.0, 2.0)));
        assert_eq!(ed.cursor_count(), 1);
    }

    #[test]
    fn line_commands_move_copy_delete_and_go_to() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("un\ndeux\ntrois\n");
        let id = ed.canvas.widget_id();
        ed.goto(Pos::new(0, 1));
        ed.move_lines(false);
        assert_eq!(ed.contents(), "deux\nun\ntrois\n");
        assert_eq!(ed.cursor_pos(), Pos::new(1, 1));
        ed.move_lines(true);
        assert_eq!(ed.contents(), "un\ndeux\ntrois\n");
        ed.copy_lines(false);
        assert_eq!(ed.contents(), "un\nun\ndeux\ntrois\n");
        assert_eq!(ed.cursor_pos().line, 1);
        ed.delete_lines();
        assert_eq!(ed.contents(), "un\ndeux\ntrois\n");
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('z'))));
        assert_eq!(ed.contents(), "un\nun\ndeux\ntrois\n");
        ed.go_to_line(4, Some(3));
        assert_eq!(ed.cursor_pos(), Pos::new(3, 2));
        ed.go_to_line(99, None);
        assert_eq!(ed.cursor_pos().line, 4);
    }

    #[test]
    fn folding_hides_blocks_and_follows_edits() {
        let (_app, b) = headless_app();
        let src = "fn a() {\n    if x {\n        y();\n    }\n}\n\nfn b() {\n    z();\n}\n";
        let ed = CodeEditor::new(src);
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::CanvasResized(id, 600.0, 400.0));
        assert_eq!(ed.visible_line_count(), 10);
        // Ctrl+- sur « y(); » : plie le bloc « if x { » qui l'entoure.
        ed.goto(Pos::new(2, 4));
        ed.fold();
        assert_eq!(ed.visible_line_count(), 9);
        assert_eq!(ed.cursor_pos().line, 1, "le curseur remonte sur l'en-tête");
        // ↓ saute les lignes pliées.
        b.fire(UiEvent::KeyPressed(id, key(Key::Down)));
        assert_eq!(ed.cursor_pos().line, 3);
        assert!(texts(&ed.render()).iter().any(|(t, _)| t == "…"));
        // Tout replier, puis une ligne ajoutée au-dessus décale les plis.
        ed.fold_all();
        assert_eq!(ed.visible_line_count(), 6, "fn a() {{ / }} / vide / fn b() {{ / }} / dernière ligne");
        ed.go_to_line(1, Some(1));
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        assert_eq!(ed.visible_line_count(), 7);
        // Aller dans un bloc plié le déplie.
        ed.go_to_line(9, None);
        assert_eq!(ed.cursor_pos().line, 8);
        assert_eq!(ed.visible_line_count(), 8);
        ed.unfold_all();
        assert_eq!(ed.visible_line_count(), 11);
        // Clic sur le triangle de la gouttière.
        let (fx, lh) = {
            let st = ed.st.borrow();
            (st.fold_x() + 4.0, st.m().line_height)
        };
        b.fire(UiEvent::Pointer(id, PointerEvent { phase: PointerPhase::Down, x: fx, y: lh * 1.5, button: MouseButton::Primary, clicks: 1, modifiers: Modifiers::default() }));
        assert_eq!(ed.visible_line_count(), 8);
        b.fire(UiEvent::Pointer(id, PointerEvent { phase: PointerPhase::Down, x: fx, y: lh * 1.5, button: MouseButton::Primary, clicks: 1, modifiers: Modifiers::default() }));
        assert_eq!(ed.visible_line_count(), 11);
    }

    #[test]
    fn large_files_stay_fast_to_edit() {
        let (_app, b) = headless_app();
        let line = "    let valeur = calcul(1, 2, 3); // commentaire assez long pour la largeur\n";
        let text = line.repeat(300_000);
        let t0 = std::time::Instant::now();
        let ed = CodeEditor::new(&text);
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::CanvasResized(id, 900.0, 700.0));
        let open = t0.elapsed();
        ed.go_to_line(150_000, None);
        let t1 = std::time::Instant::now();
        for _ in 0..50 {
            b.fire(UiEvent::TextInput(id, "x".into()));
        }
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        let per_key = t1.elapsed() / 51;
        eprintln!("300 000 lignes : ouverture {open:?}, {per_key:?} par touche");
        assert!(per_key.as_millis() < 40, "{per_key:?} par touche");
        ed.open_find(false);
        ed.set_find_query("calcul");
        assert_eq!(ed.find_status().unwrap().0, find::MAX_MATCHES);
    }

    #[test]
    fn grammar_colors_text_and_follows_edits() {
        let (_app, b) = headless_app();
        let g = Grammar::parse(r#"{"states":{"root":[{"match":"/\\*","token":"comment","push":"c"},{"match":"[a-z]+","token":"keyword"}],"c":[{"match":"\\*/","token":"comment","pop":true},{"match":"[^*]+|\\*","token":"comment"}]}}"#).unwrap();
        let ed = CodeEditor::new("abc 1\nxyz\n");
        ed.set_grammar(Some(Rc::new(g)));
        let pal = ed.st.borrow().palette;
        let kw = pal.tokens[token_index(Token::Keyword)];
        let comment = pal.tokens[token_index(Token::Comment)];
        let t = texts(&ed.render());
        assert!(t.contains(&("abc".to_string(), kw)), "{t:?}");
        assert!(t.contains(&(" 1".to_string(), pal.text)), "{t:?}");

        // Un commentaire ouvert sur la ligne 1 recolore la ligne 2.
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::TextInput(id, "/* ".into()));
        ed.redraw();
        let t = texts(&ed.render());
        assert!(t.contains(&("xyz".to_string(), comment)), "{t:?}");
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('z'))));
        ed.redraw();
        let t = texts(&ed.render());
        assert!(t.contains(&("xyz".to_string(), kw)), "{t:?}");
    }

    #[test]
    fn diagnostics_draw_squiggles_and_reach_the_cursor() {
        let (_app, _b) = headless_app();
        let ed = CodeEditor::new("{ \"a\": 1, }\n");
        let before = ed.render().len();
        ed.set_marks(vec![Mark { start: Pos::new(0, 9), end: Pos::new(0, 10), severity: Severity::Error, message: "Virgule en trop".into() }]);
        let err = ed.st.borrow().palette.error;
        let ops = ed.render();
        assert!(ops.len() > before);
        assert!(ops.iter().any(|o| matches!(o, DrawOp::Rect { color, height, .. } if *color == err && *height == 1.0)));
        assert!(ed.mark_at_cursor().is_none());
        ed.goto(Pos::new(0, 9));
        assert_eq!(ed.mark_at_cursor().unwrap().message, "Virgule en trop");
    }

    #[test]
    fn auto_pairs_and_skip_closer() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("\n");
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::TextInput(id, "f".into()));
        b.fire(UiEvent::TextInput(id, "(".into()));
        assert_eq!(ed.contents(), "f()\n");
        b.fire(UiEvent::TextInput(id, "\"".into()));
        assert_eq!(ed.contents(), "f(\"\")\n");
        b.fire(UiEvent::TextInput(id, "a".into()));
        b.fire(UiEvent::TextInput(id, "\"".into()));
        b.fire(UiEvent::TextInput(id, ")".into()));
        assert_eq!(ed.contents(), "f(\"a\")\n");
        assert_eq!(ed.cursor(), (1, 7));
        // Retour arrière entre deux caractères appariés : les deux partent.
        b.fire(UiEvent::TextInput(id, " ".into()));
        b.fire(UiEvent::TextInput(id, "{".into()));
        b.fire(UiEvent::TextInput(id, "[".into()));
        assert_eq!(ed.contents(), "f(\"a\") {[]}\n");
        b.fire(UiEvent::KeyPressed(id, key(Key::Backspace)));
        assert_eq!(ed.contents(), "f(\"a\") {}\n");
        // Guillemet après une lettre : pas de paire (apostrophe).
        b.fire(UiEvent::TextInput(id, "l".into()));
        b.fire(UiEvent::TextInput(id, "'".into()));
        assert_eq!(ed.contents(), "f(\"a\") {l'}\n");
    }

    #[test]
    fn completion_filters_navigates_and_inserts() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("a { co }\n");
        let id = ed.canvas.widget_id();
        ed.set_trigger_chars(vec![':']);
        let asked = Rc::new(RefCell::new(Vec::new()));
        let a2 = asked.clone();
        ed.completion_requested.connect(move |c| a2.borrow_mut().push(*c));

        ed.goto(Pos::new(0, 6)); // après « co »
        let gen = Rc::new(RefCell::new(0));
        let g2 = gen.clone();
        ed.generate_requested.connect(move |_| *g2.borrow_mut() += 1);
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Space)));
        assert!(asked.borrow().is_empty());
        assert_eq!(*gen.borrow(), 1);
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Enter)));
        assert_eq!(*asked.borrow(), vec![None]);
        let mut snippet = item("color");
        snippet.insert = "color: $1;".into();
        snippet.snippet = true;
        ed.show_completion(vec![item("content"), snippet, item("cursor"), item("align-content")], ed.word_start());
        assert_eq!(ed.completion_labels(), vec!["content", "color", "align-content", "cursor"]);

        // La frappe filtre la liste.
        b.fire(UiEvent::TextInput(id, "l".into()));
        assert_eq!(ed.completion_labels(), vec!["color"]);
        b.fire(UiEvent::KeyPressed(id, key(Key::Backspace)));
        assert_eq!(ed.completion_labels().len(), 4);
        // « color » reste sélectionné après Retour arrière ; ↓ puis ↑ y revient.
        b.fire(UiEvent::KeyPressed(id, key(Key::Down)));
        b.fire(UiEvent::KeyPressed(id, key(Key::Up)));
        assert!(texts(&ed.render()).iter().any(|(t, _)| t == "color"));
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        assert!(!ed.completion_open());
        assert_eq!(ed.contents(), "a { color: ; }\n");
        assert_eq!(ed.cursor_pos(), Pos::new(0, 11), "curseur sur le champ du snippet");

        // Échap ferme ; un caractère déclencheur redemande.
        ed.show_completion(vec![item("x")], ed.word_start());
        b.fire(UiEvent::KeyPressed(id, key(Key::Escape)));
        assert!(!ed.completion_open());
        b.fire(UiEvent::TextInput(id, ":".into()));
        assert_eq!(asked.borrow().last(), Some(&Some(':')));
        // Quitter la ligne ferme la liste.
        ed.show_completion(vec![item("x")], ed.word_start());
        b.fire(UiEvent::KeyPressed(id, key(Key::Up)));
        assert!(ed.completion_open(), "↑ navigue dans la liste");
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Home)));
        assert!(!ed.completion_open());
    }

    #[test]
    fn edits_apply_as_one_undo_step() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("{\"a\":1,\n\"b\":2}\n");
        let id = ed.canvas.widget_id();
        ed.apply_edits(vec![
            (Pos::new(0, 1), Pos::new(0, 1), "\n    ".into()),
            (Pos::new(0, 5), Pos::new(0, 5), " ".into()),
            (Pos::new(1, 0), Pos::new(1, 0), "    ".into()),
        ]);
        assert_eq!(ed.contents(), "{\n    \"a\": 1,\n    \"b\":2}\n");
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('z'))));
        assert_eq!(ed.contents(), "{\"a\":1,\n\"b\":2}\n");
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
    fn ai_ghost_text_is_accepted_consumed_or_dismissed() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("fn add(a: u32) -> u32 {\n}\n");
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::FocusChanged(id, true));
        b.fire(UiEvent::KeyPressed(id, key(Key::End)));
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        let at = ed.cursor_pos();
        ed.set_ghost(at, "a + 1\n    // fin");
        assert!(texts(&ed.render()).iter().any(|(t, _)| t == "a + 1"));
        // Frappe identique : la proposition se raccourcit.
        b.fire(UiEvent::TextInput(id, "a".into()));
        assert_eq!(ed.ghost().map(|g| g.text), Some(" + 1\n    // fin".to_string()));
        // Ctrl+→ : un mot ; Tab : le reste.
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Right)));
        assert_eq!(ed.contents(), "fn add(a: u32) -> u32 {\n    a +\n}\n");
        b.fire(UiEvent::KeyPressed(id, key(Key::Tab)));
        assert_eq!(ed.contents(), "fn add(a: u32) -> u32 {\n    a + 1\n    // fin\n}\n");
        assert!(ed.ghost().is_none());
        // Annuler retire la proposition acceptée.
        b.fire(UiEvent::KeyPressed(id, ctrl(Key::Char('z'))));
        assert_eq!(ed.contents(), "fn add(a: u32) -> u32 {\n    a +\n}\n");
        // Autre frappe ou Échap : la proposition disparaît.
        let at = ed.cursor_pos();
        ed.set_ghost(at, " 2");
        b.fire(UiEvent::KeyPressed(id, key(Key::Escape)));
        assert!(ed.ghost().is_none());
        ed.set_ghost(at, " 2");
        b.fire(UiEvent::TextInput(id, "x".into()));
        assert!(ed.ghost().is_none());
        // Curseur déplacé : la proposition n'est pas affichée.
        ed.set_ghost(Pos::new(0, 0), "zzz");
        assert!(ed.ghost().is_none());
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

    #[test]
    fn popups_follow_the_mouse() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("x\n");
        let id = ed.canvas.widget_id();
        b.fire(UiEvent::CanvasResized(id, 600.0, 400.0));
        let picked = Rc::new(RefCell::new(Vec::new()));
        let p2 = picked.clone();
        ed.choice_made.connect(move |i| p2.borrow_mut().push(*i));
        ed.show_choices(vec![("Un".into(), String::new()), ("Deux".into(), String::new()), ("Trois".into(), String::new())]);
        let (g, lh) = {
            let st = ed.st.borrow();
            (st.popup_geometry().unwrap(), st.m().line_height)
        };
        let at = |row: f32, phase: PointerPhase, button: MouseButton| PointerEvent {
            phase,
            x: g.x + 5.0,
            y: g.y + 2.0 + row * lh + lh / 2.0,
            button,
            clicks: 1,
            modifiers: Modifiers::default(),
        };
        b.fire(UiEvent::Pointer(id, at(1.0, PointerPhase::Move, MouseButton::None)));
        assert_eq!(ed.st.borrow().completion.as_ref().unwrap().selected, 1, "le survol sélectionne");
        b.fire(UiEvent::Pointer(id, at(2.0, PointerPhase::Down, MouseButton::Primary)));
        assert_eq!(*picked.borrow(), vec![2]);
        assert!(!ed.completion_open());

        // Liste à cocher : le clic coche sans fermer.
        let checked = Rc::new(RefCell::new(Vec::new()));
        let c2 = checked.clone();
        ed.choices_checked.connect(move |v| *c2.borrow_mut() = v.clone());
        ed.show_checklist(vec![("a".into(), String::new()), ("b".into(), String::new())], vec![false, false]);
        b.fire(UiEvent::Pointer(id, at(1.0, PointerPhase::Down, MouseButton::Primary)));
        assert!(ed.completion_open());
        b.fire(UiEvent::KeyPressed(id, KeyEvent { key: Key::Enter, modifiers: Modifiers::default() }));
        assert_eq!(*checked.borrow(), vec![1]);
    }

    #[test]
    fn completion_offers_file_words_at_once_and_survives_typos() {
        let (_app, b) = headless_app();
        let ed = CodeEditor::new("let counter = 1;\nlet countDown = 2;\n\n");
        let id = ed.canvas.widget_id();
        let asked = Rc::new(RefCell::new(0));
        let a2 = asked.clone();
        ed.completion_requested.connect(move |_| *a2.borrow_mut() += 1);
        ed.goto(Pos::new(2, 0));
        b.fire(UiEvent::TextInput(id, "c".into()));
        assert_eq!(*asked.borrow(), 1, "le serveur est interrogé");
        assert_eq!(ed.completion_labels(), vec!["countDown", "counter"], "mots du fichier, les plus proches d'abord");
        // Réponse du serveur : ses propositions passent devant les mots.
        let mut it = item("const");
        it.kind = 14;
        ed.show_completion_list(vec![it], ed.word_start(), false);
        assert_eq!(ed.completion_labels(), vec!["const", "countDown", "counter"]);
        b.fire(UiEvent::TextInput(id, "D".into()));
        assert_eq!(ed.completion_labels(), vec!["countDown"], "initiales : cD → countDown");
        assert_eq!(*asked.borrow(), 1, "liste complète : pas de nouvelle demande");
        // Faute de frappe : la liste se cache, Retour arrière la ramène.
        b.fire(UiEvent::TextInput(id, "x".into()));
        assert!(!ed.completion_open());
        b.fire(UiEvent::KeyPressed(id, key(Key::Backspace)));
        assert_eq!(ed.completion_labels(), vec!["countDown"]);
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        assert_eq!(ed.line_text(2).unwrap(), "countDown");
        // Choisi récemment : en tête la fois suivante.
        b.fire(UiEvent::KeyPressed(id, key(Key::Enter)));
        b.fire(UiEvent::TextInput(id, "c".into()));
        b.fire(UiEvent::TextInput(id, "o".into()));
        assert_eq!(ed.completion_labels().first().map(String::as_str), Some("countDown"));
    }
}
