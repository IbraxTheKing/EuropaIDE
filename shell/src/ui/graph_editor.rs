//! Éditeur de graphes générique, pour les éditeurs spécialisés des Mods
//! (`contributes.customEditors`, genre `graph`) : diagrammes de classes UML
//! du Mod Java, et tout autre diagramme fait de boîtes et de liens.
//!
//! L'interface ne connaît pas le sens du diagramme. Le Mod envoie un
//! document à dessiner ; l'éditeur le dessine sur le `Canvas` de NativeUI
//! (boîtes à en-tête et compartiments, liens orthogonaux avec leurs
//! extrémités) et renvoie au Mod ce que fait l'utilisateur (déplacer,
//! relier, modifier, supprimer, outils) ; le Mod répond par le nouveau
//! document. Format : `docs/mods/protocole.md`, « Éditeurs spécialisés ».
//!
//! ```json
//! {
//!   "nodes": [{"id": "a.Client", "x": 40, "y": 40, "file": "src/a/Client.java",
//!              "header": [{"text": "«interface»", "dim": true}, {"text": "Client", "bold": true}],
//!              "sections": [[{"id": "attr:0", "text": "- nom : String", "underline": false}], []],
//!              "edit": {"title": "Renommer", "text": "Client"}}],
//!   "edges": [{"id": "r0", "from": "a.Client", "to": "a.Personne", "line": "dashed",
//!              "start": "none", "end": "triangle", "label": "", "edit": {…}}],
//!   "tools": [{"id": "addClass", "title": "Classe", "icon": "add", "prompt": {"title": "Nouvelle classe", "placeholder": "Nom"}}],
//!   "edgeKinds": [{"id": "extends", "title": "Héritage"}],
//!   "create": {"title": "Nouvelle classe", "placeholder": "Nom"},
//!   "empty": "Diagramme vide…"
//! }
//! ```

use std::cell::{Cell, RefCell};
use std::path::Path;
use std::rc::{Rc, Weak};

use nativeui::prelude::*;
use nativeui::system::{self, DialogInput};
use serde_json::{json, Value};

use super::editors::CustomDoc;
use super::mod_views;

const FONT_SIZE: f32 = 12.5;
const PAD: f32 = 8.0;
const MIN_WIDTH: f32 = 150.0;
const SNAP: f32 = 10.0;

#[derive(Clone, Copy)]
struct Palette {
    background: Color,
    grid: Color,
    box_fill: Color,
    header: Color,
    border: Color,
    text: Color,
    dim: Color,
    line: Color,
    accent: Color,
    shadow: Color,
}

impl Palette {
    /// Couleurs du thème (`--graph-*`, ui/themes/) ; celles qu'il ne donne
    /// pas restent par défaut.
    fn styled(a: CanvasAppearance, w: &impl WidgetExt) -> Self {
        let mut p = Self::new(a);
        for (field, name) in [
            (&mut p.background, "background"),
            (&mut p.grid, "grid"),
            (&mut p.box_fill, "box"),
            (&mut p.header, "header"),
            (&mut p.border, "border"),
            (&mut p.text, "text"),
            (&mut p.dim, "dim"),
            (&mut p.line, "line"),
            (&mut p.shadow, "shadow"),
        ] {
            if let Some(c) = w.style_color(&format!("--graph-{name}")) {
                *field = c;
            }
        }
        p
    }

    fn new(a: CanvasAppearance) -> Self {
        if a.dark {
            Self {
                background: Color::hex("#1e1e1e"),
                grid: Color::rgba(255, 255, 255, 10),
                box_fill: Color::hex("#252526"),
                header: Color::hex("#2d3440"),
                border: Color::hex("#5a5f66"),
                text: Color::hex("#e0e0e0"),
                dim: Color::hex("#9aa0a6"),
                line: Color::hex("#b0b4ba"),
                accent: a.accent,
                shadow: Color::rgba(0, 0, 0, 90),
            }
        } else {
            Self {
                background: Color::hex("#fafafa"),
                grid: Color::rgba(0, 0, 0, 10),
                box_fill: Color::hex("#ffffff"),
                header: Color::hex("#eaf1fb"),
                border: Color::hex("#9aa3ad"),
                text: Color::hex("#1f2328"),
                dim: Color::hex("#59636e"),
                line: Color::hex("#57606a"),
                accent: a.accent,
                shadow: Color::rgba(0, 0, 0, 25),
            }
        }
    }
}

/// Élément sélectionné : nœud, ligne d'un compartiment, ou lien (indices).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Selection {
    Node(usize),
    Item(usize, usize, usize),
    Edge(usize),
}

/// Ligne de texte d'une boîte.
struct Row {
    text: String,
    bold: bool,
    italic: bool,
    underline: bool,
    dim: bool,
}

/// Boîte d'un nœud, calculée depuis le document.
struct NodeBox {
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    header: Vec<Row>,
    sections: Vec<Vec<Row>>,
}

#[derive(Clone, Copy)]
enum Drag {
    None,
    Node { index: usize, dx: f32, dy: f32, moved: bool },
    Pan { x: f32, y: f32 },
}

struct State {
    doc: Value,
    scroll: (f32, f32),
    metrics: CanvasMetrics,
    palette: Palette,
    selection: Option<Selection>,
    drag: Drag,
    /// Mode « relier » : nœud de départ choisi.
    link: Option<Option<usize>>,
}

/// Ce que l'éditeur demande au Mod (`editor/edit`).
pub type EditRequest = Value;

pub struct GraphEditor {
    pub root: VBoxLayout,
    canvas: Canvas,
    bar: HBoxLayout,
    tools: HBoxLayout,
    edge_kind: ComboBox,
    link_button: PushButton,
    hint: Label,
    st: RefCell<State>,
    modified: Cell<bool>,
    /// Signature des outils affichés (évite de refaire la barre).
    tools_sig: RefCell<String>,
    /// État « modifié » changé (onglet).
    pub modified_changed: Signal<()>,
    /// Modification à envoyer au Mod.
    pub edit: Signal<EditRequest>,
    /// Enregistrement demandé (Ctrl+S) : le Mod donne le texte.
    pub save_requested: Signal<()>,
    /// Ouvrir le fichier d'un nœud (Ctrl+double-clic).
    pub open_file: Signal<String>,
    weak: RefCell<Weak<GraphEditor>>,
}

impl CustomDoc for GraphEditor {
    fn widget(&self) -> &VBoxLayout {
        &self.root
    }

    fn is_modified(&self) -> bool {
        self.modified.get()
    }

    /// Le texte vient du Mod : la demande part, l'écriture suit sa réponse
    /// (`saved` ou `save_failed`).
    fn save(&self, _: &Path) -> Result<(), String> {
        self.save_requested.emit(&());
        self.set_modified(false);
        Ok(())
    }
}

impl GraphEditor {
    pub fn new() -> Rc<Self> {
        let root = VBoxLayout::with_spacing(0);
        root.set_hexpand(true);
        root.set_vexpand(true);
        let bar = HBoxLayout::with_spacing(4);
        bar.set_contents_margins(8, 4, 8, 4);
        let tools = HBoxLayout::with_spacing(4);
        let canvas = Canvas::new();
        canvas.add_class("graph");
        canvas.set_hexpand(true);
        canvas.set_vexpand(true);
        canvas.set_font(CanvasFont { family: FontFamily::Named("JetBrains Mono".into()), size: FONT_SIZE });
        let edge_kind = ComboBox::new(&[]);
        edge_kind.set_visible(false);
        let link_button = PushButton::new("Relier");
        link_button.set_tool_tip("Cliquez ensuite sur l'élément de départ puis sur celui d'arrivée");
        link_button.set_visible(false);
        let hint = Label::styled("", TextStyle::Caption);
        hint.set_tone(Tone::Dim);
        let me = Rc::new(Self {
            root,
            canvas,
            bar,
            tools,
            edge_kind,
            link_button,
            hint,
            st: RefCell::new(State {
                doc: json!({"nodes": [], "edges": []}),
                scroll: (-20.0, -20.0),
                metrics: CanvasMetrics::default(),
                palette: Palette::new(CanvasAppearance::default()),
                selection: None,
                drag: Drag::None,
                link: None,
            }),
            modified: Cell::new(false),
            tools_sig: RefCell::new(String::new()),
            modified_changed: Signal::new(),
            edit: Signal::new(),
            save_requested: Signal::new(),
            open_file: Signal::new(),
            weak: RefCell::new(Weak::new()),
        });
        *me.weak.borrow_mut() = Rc::downgrade(&me);
        me.bar.add_widget(&me.edge_kind);
        me.bar.add_widget(&me.link_button);
        let w = Rc::downgrade(&me);
        me.link_button.clicked().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.toggle_link();
            }
        });
        let del = PushButton::with_icon(StandardIcon::Delete, "");
        del.set_style(ButtonStyle::Flat);
        del.set_tool_tip("Supprimer la sélection (Suppr)");
        let w = Rc::downgrade(&me);
        del.clicked().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.delete_selection();
            }
        });
        me.bar.add_widget(&del);
        me.bar.add_spacing(8);
        me.bar.add_widget(&me.hint);
        me.bar.add_stretch();
        me.bar.add_widget(&me.tools);
        me.root.add_widget(&me.bar);
        me.root.add_widget(&Separator::new());
        me.root.add_widget(&me.canvas);
        me.wire();
        me.redraw();
        me
    }

    fn wire(self: &Rc<Self>) {
        let c = &self.canvas;
        let w = Rc::downgrade(self);
        c.resized().connect(move |_| {
            if let Some(me) = w.upgrade() {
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
        // Thème changé ou feuille rechargée : nouvelles couleurs (--graph-*).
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
        c.pointer().connect(move |p| {
            if let Some(me) = w.upgrade() {
                me.on_pointer(*p);
            }
        });
        let w = Rc::downgrade(self);
        c.scrolled().connect(move |&(dx, dy)| {
            if let Some(me) = w.upgrade() {
                let mut st = me.st.borrow_mut();
                st.scroll.0 += dx;
                st.scroll.1 += dy;
                drop(st);
                me.redraw();
            }
        });
        let w = Rc::downgrade(self);
        c.key_pressed().connect(move |k| {
            if let Some(me) = w.upgrade() {
                match k.key {
                    Key::Delete | Key::Backspace => me.delete_selection(),
                    Key::Escape => {
                        me.st.borrow_mut().link = None;
                        me.update_hint();
                        me.redraw();
                    }
                    _ => {}
                }
            }
        });
    }

    // ── Document ──

    /// Réponse du Mod : `{document, modified, message, select}`.
    pub fn apply_response(&self, r: &Value) {
        if let Some(doc) = r.get("document").filter(|d| d.is_object()) {
            self.set_document(doc.clone());
        }
        if let Some(m) = r.get("modified").and_then(Value::as_bool) {
            self.set_modified(m);
        }
        if let Some(t) = r.get("message").and_then(Value::as_str) {
            self.flash(t);
        }
        if let Some(sel) = r.get("select") {
            let found = self.find_selection(sel);
            self.st.borrow_mut().selection = found;
            self.redraw();
        }
    }

    /// Remplace le document ; la sélection suit les identifiants.
    pub fn set_document(&self, doc: Value) {
        let old = self.selection_ids();
        self.st.borrow_mut().doc = doc;
        let sel = old.and_then(|o| self.find_selection(&o));
        self.st.borrow_mut().selection = sel;
        self.rebuild_tools();
        self.redraw();
    }

    pub fn set_modified(&self, m: bool) {
        if self.modified.replace(m) != m {
            self.modified_changed.emit(&());
        }
    }

    /// Sélection par identifiants (stables entre deux documents).
    fn selection_ids(&self) -> Option<Value> {
        let st = self.st.borrow();
        let nodes = st.doc["nodes"].as_array()?;
        Some(match st.selection? {
            Selection::Node(n) => json!({"node": nodes.get(n)?["id"]}),
            Selection::Item(n, s, i) => json!({"node": nodes.get(n)?["id"], "item": nodes[n]["sections"][s][i]["id"]}),
            Selection::Edge(e) => json!({"edge": st.doc["edges"].get(e)?["id"]}),
        })
    }

    fn find_selection(&self, ids: &Value) -> Option<Selection> {
        let st = self.st.borrow();
        if let Some(edge) = ids.get("edge") {
            return st.doc["edges"].as_array()?.iter().position(|e| &e["id"] == edge).map(Selection::Edge);
        }
        let n = st.doc["nodes"].as_array()?.iter().position(|x| Some(&x["id"]) == ids.get("node"))?;
        if let Some(item) = ids.get("item") {
            for (s, sec) in st.doc["nodes"][n]["sections"].as_array().into_iter().flatten().enumerate() {
                if let Some(i) = sec.as_array().and_then(|a| a.iter().position(|r| &r["id"] == item)) {
                    return Some(Selection::Item(n, s, i));
                }
            }
        }
        Some(Selection::Node(n))
    }

    /// Barre d'outils du Mod (`tools`) et genres de liens (`edgeKinds`).
    fn rebuild_tools(&self) {
        let (tools, kinds) = {
            let st = self.st.borrow();
            (st.doc.get("tools").cloned().unwrap_or(json!([])), st.doc.get("edgeKinds").cloned().unwrap_or(json!([])))
        };
        let sig = format!("{tools}{kinds}");
        if *self.tools_sig.borrow() == sig {
            return;
        }
        *self.tools_sig.borrow_mut() = sig;
        let titles: Vec<String> = kinds.as_array().into_iter().flatten().map(|k| str_of(k, "title")).collect();
        self.edge_kind.set_items(&titles.iter().map(String::as_str).collect::<Vec<_>>());
        self.edge_kind.set_current_index(if titles.is_empty() { None } else { Some(0) });
        self.edge_kind.set_visible(!titles.is_empty());
        self.link_button.set_visible(!titles.is_empty());
        self.tools.clear();
        for t in tools.as_array().into_iter().flatten() {
            let b = PushButton::new(&str_of(t, "title"));
            b.set_style(if t.get("accent").and_then(Value::as_bool) == Some(true) { ButtonStyle::Accent } else { ButtonStyle::Flat });
            if let Some(i) = t.get("icon").and_then(Value::as_str).and_then(mod_views::icon) {
                b.set_icon(i);
            }
            let tip = str_of(t, "tooltip");
            if !tip.is_empty() {
                b.set_tool_tip(&tip);
            }
            let w = self.weak.borrow().clone();
            let tool = t.clone();
            b.clicked().connect(move |_| {
                if let Some(me) = w.upgrade() {
                    me.run_tool(&tool);
                }
            });
            self.tools.add_widget(&b);
        }
    }

    /// Outil du Mod : avec saisie (`prompt`) ou non ; la sélection et une
    /// place libre l'accompagnent.
    fn run_tool(self: &Rc<Self>, tool: &Value) {
        let mut req = json!({"kind": "tool", "tool": tool["id"], "selection": self.selection_ids(), "at": self.free_spot()});
        if tool.get("needsSelection").and_then(Value::as_bool) == Some(true) && self.selection_ids().is_none() {
            return self.flash("Sélectionnez d'abord un élément.");
        }
        match tool.get("prompt").filter(|p| p.is_object()) {
            Some(p) => {
                let w = Rc::downgrade(self);
                self.prompt(p, String::new(), move |value| {
                    if let Some(me) = w.upgrade() {
                        req["value"] = json!(value);
                        me.edit.emit(&req);
                    }
                });
            }
            None => self.edit.emit(&req),
        }
    }

    /// Dialogue de saisie décrit par le Mod : {title, message, placeholder, accept, text}.
    fn prompt(&self, p: &Value, text: String, done: impl FnOnce(String) + 'static) {
        let text = if text.is_empty() { str_of(p, "text") } else { text };
        let len = text.chars().count();
        let input = DialogInput { text, placeholder: str_of(p, "placeholder"), selection: (len > 0).then_some((0, len)) };
        let accept = str_of(p, "accept");
        system::ask_text(None, &str_of(p, "title"), &str_of(p, "message"), if accept.is_empty() { "Valider" } else { &accept }, input, move |t| {
            if let Some(t) = t {
                done(t);
            }
        });
    }

    /// Place libre à droite des nœuds existants.
    fn free_spot(&self) -> Value {
        let boxes = self.layout();
        if boxes.is_empty() {
            return json!([40.0, 40.0]);
        }
        let right = boxes.iter().map(|b| b.x + b.w).fold(0.0, f32::max);
        let top = boxes.iter().map(|b| b.y).fold(f32::MAX, f32::min);
        json!([snap(right + 60.0), snap(top)])
    }

    fn toggle_link(&self) {
        let mut st = self.st.borrow_mut();
        st.link = if st.link.is_some() { None } else { Some(None) };
        drop(st);
        self.update_hint();
        self.redraw();
    }

    fn update_hint(&self) {
        let t = match self.st.borrow().link {
            Some(None) => "Cliquez sur l'élément de départ…",
            Some(Some(_)) => "…puis sur l'élément d'arrivée (Échap pour annuler)",
            None => "",
        };
        self.hint.set_text(t);
        self.link_button.set_style(if self.st.borrow().link.is_some() { ButtonStyle::Accent } else { ButtonStyle::Standard });
    }

    pub fn flash(&self, t: &str) {
        self.hint.set_text(t);
    }

    fn node_id(&self, n: usize) -> Value {
        self.st.borrow().doc["nodes"].get(n).map(|x| x["id"].clone()).unwrap_or(Value::Null)
    }

    fn connect_nodes(&self, from: usize, to: usize) {
        let kind = {
            let st = self.st.borrow();
            let i = self.edge_kind.current_index().unwrap_or(0);
            st.doc["edgeKinds"].get(i).map(|k| k["id"].clone()).unwrap_or(Value::Null)
        };
        self.st.borrow_mut().link = None;
        self.update_hint();
        self.edit.emit(&json!({"kind": "connect", "from": self.node_id(from), "to": self.node_id(to), "edgeKind": kind}));
    }

    fn delete_selection(&self) {
        let Some(ids) = self.selection_ids() else { return };
        self.st.borrow_mut().selection = None;
        let mut req = ids;
        req["kind"] = json!("delete");
        self.edit.emit(&req);
    }

    /// Double-clic : l'élément décrit son dialogue de modification (`edit`).
    fn edit_at(self: &Rc<Self>, sel: Selection) {
        let (spec, ids) = {
            let st = self.st.borrow();
            let spec = match sel {
                Selection::Node(n) => st.doc["nodes"][n].get("edit").cloned(),
                Selection::Item(n, s, i) => st.doc["nodes"][n]["sections"][s][i].get("edit").cloned().or_else(|| {
                    // Sans dialogue propre : le texte de la ligne, modifiable.
                    Some(json!({"title": "Modifier", "message": "Laissez vide pour supprimer.", "text": st.doc["nodes"][n]["sections"][s][i]["text"]}))
                }),
                Selection::Edge(e) => st.doc["edges"][e].get("edit").cloned(),
            };
            (spec, ())
        };
        let _ = ids;
        let Some(spec) = spec.filter(|s| s.is_object()) else { return };
        let Some(mut req) = ({
            self.st.borrow_mut().selection = Some(sel);
            self.selection_ids()
        }) else {
            return;
        };
        let w = Rc::downgrade(self);
        self.prompt(&spec, String::new(), move |value| {
            if let Some(me) = w.upgrade() {
                req["kind"] = json!("edit");
                req["value"] = json!(value);
                me.edit.emit(&req);
            }
        });
    }

    // ── Souris ──

    fn on_pointer(self: &Rc<Self>, p: PointerEvent) {
        let (sx, sy) = self.st.borrow().scroll;
        let (x, y) = (p.x + sx, p.y + sy);
        match p.phase {
            PointerPhase::Down => {
                self.canvas.set_focus();
                let boxes = self.layout();
                let hit = hit_test(&boxes, x, y);
                if p.button == MouseButton::Middle || (p.button == MouseButton::Primary && hit.is_none() && p.modifiers.shift) {
                    self.st.borrow_mut().drag = Drag::Pan { x: p.x, y: p.y };
                    return;
                }
                if p.button != MouseButton::Primary {
                    return;
                }
                let link = self.st.borrow().link;
                if let Some(start) = link {
                    let Some((n, _)) = hit else { return };
                    match start {
                        None => {
                            self.st.borrow_mut().link = Some(Some(n));
                            self.update_hint();
                            self.redraw();
                        }
                        Some(from) => self.connect_nodes(from, n),
                    }
                    return;
                }
                let sel = match hit {
                    Some((n, Some((s, i)))) => Some(Selection::Item(n, s, i)),
                    Some((n, None)) => Some(Selection::Node(n)),
                    None => self.edge_at(&boxes, x, y).map(Selection::Edge),
                };
                if p.clicks >= 2 {
                    match (sel, p.modifiers.primary) {
                        (Some(Selection::Node(n) | Selection::Item(n, _, _)), true) => {
                            let file = self.st.borrow().doc["nodes"][n].get("file").and_then(Value::as_str).map(str::to_string);
                            if let Some(f) = file.filter(|f| !f.is_empty()) {
                                self.open_file.emit(&f);
                            }
                        }
                        (Some(s), _) => self.edit_at(s),
                        (None, _) => {
                            let spec = self.st.borrow().doc.get("create").cloned().filter(|c| c.is_object());
                            if let Some(spec) = spec {
                                let w = Rc::downgrade(self);
                                let at = json!([snap(x), snap(y)]);
                                self.prompt(&spec, String::new(), move |value| {
                                    if let Some(me) = w.upgrade() {
                                        me.edit.emit(&json!({"kind": "create", "at": at, "value": value}));
                                    }
                                });
                            }
                        }
                    }
                    return;
                }
                let mut st = self.st.borrow_mut();
                st.selection = sel;
                st.drag = match hit {
                    Some((n, _)) => Drag::Node { index: n, dx: x - boxes[n].x, dy: y - boxes[n].y, moved: false },
                    None => Drag::None,
                };
                drop(st);
                self.redraw();
            }
            PointerPhase::Move => {
                let drag = self.st.borrow().drag;
                match drag {
                    Drag::Node { index, dx, dy, .. } if p.button == MouseButton::Primary => {
                        // Déplacement local et immédiat ; le Mod l'apprend au relâchement.
                        let mut st = self.st.borrow_mut();
                        let (nx, ny) = (snap((x - dx).max(0.0)), snap((y - dy).max(0.0)));
                        if let Some(n) = st.doc["nodes"].get_mut(index) {
                            if n["x"].as_f64() != Some(nx as f64) || n["y"].as_f64() != Some(ny as f64) {
                                n["x"] = json!(nx);
                                n["y"] = json!(ny);
                                st.drag = Drag::Node { index, dx, dy, moved: true };
                            }
                        }
                        drop(st);
                        self.redraw();
                    }
                    Drag::Pan { x: px, y: py } if p.button != MouseButton::None => {
                        let mut st = self.st.borrow_mut();
                        st.scroll.0 -= p.x - px;
                        st.scroll.1 -= p.y - py;
                        st.drag = Drag::Pan { x: p.x, y: p.y };
                        drop(st);
                        self.redraw();
                    }
                    _ => {}
                }
            }
            PointerPhase::Up | PointerPhase::Cancel => {
                let drag = std::mem::replace(&mut self.st.borrow_mut().drag, Drag::None);
                if let Drag::Node { index, moved: true, .. } = drag {
                    let (id, nx, ny) = {
                        let st = self.st.borrow();
                        let n = &st.doc["nodes"][index];
                        (n["id"].clone(), n["x"].clone(), n["y"].clone())
                    };
                    self.set_modified(true);
                    self.edit.emit(&json!({"kind": "move", "node": id, "x": nx, "y": ny}));
                }
            }
            PointerPhase::Enter | PointerPhase::Leave => {}
        }
    }

    /// Lien sous le pointeur (à quelques pixels d'un segment).
    fn edge_at(&self, boxes: &[NodeBox], x: f32, y: f32) -> Option<usize> {
        let st = self.st.borrow();
        for (i, e) in st.doc["edges"].as_array()?.iter().enumerate() {
            let Some(pts) = route(&st.doc, boxes, e) else { continue };
            for s in pts.windows(2) {
                let (a, b) = (s[0], s[1]);
                if x >= a.0.min(b.0) - 4.0 && x <= a.0.max(b.0) + 4.0 && y >= a.1.min(b.1) - 4.0 && y <= a.1.max(b.1) + 4.0 {
                    return Some(i);
                }
            }
        }
        None
    }

    // ── Mise en page et dessin ──

    fn layout(&self) -> Vec<NodeBox> {
        let st = self.st.borrow();
        let m = st.metrics;
        let (cw, lh) = (if m.char_width > 0.0 { m.char_width } else { 7.5 }, if m.line_height > 0.0 { m.line_height } else { 17.0 });
        let row = |r: &Value| Row {
            text: str_of(r, "text"),
            bold: flag(r, "bold"),
            italic: flag(r, "italic"),
            underline: flag(r, "underline"),
            dim: flag(r, "dim"),
        };
        st.doc["nodes"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|n| {
                let header: Vec<Row> = n["header"].as_array().into_iter().flatten().map(row).collect();
                let sections: Vec<Vec<Row>> = n["sections"].as_array().into_iter().flatten().map(|s| s.as_array().into_iter().flatten().map(row).collect()).collect();
                let widest = header.iter().chain(sections.iter().flatten()).map(|r| r.text.chars().count()).max().unwrap_or(0) as f32;
                let w = (widest * cw + 2.0 * PAD).max(MIN_WIDTH).ceil();
                let body: f32 = sections.iter().map(|s| (s.len() as f32 * lh).max(lh * 0.5) + PAD).sum();
                let h = PAD + header.len() as f32 * lh + PAD * 0.5 + body;
                NodeBox { x: n["x"].as_f64().unwrap_or(0.0) as f32, y: n["y"].as_f64().unwrap_or(0.0) as f32, w, h: h.ceil(), header, sections }
            })
            .collect()
    }

    pub fn redraw(&self) {
        let boxes = self.layout();
        let st = self.st.borrow();
        let pal = st.palette;
        let m = st.metrics;
        let lh = if m.line_height > 0.0 { m.line_height } else { 17.0 };
        let cw = if m.char_width > 0.0 { m.char_width } else { 7.5 };
        let (sx, sy) = st.scroll;
        let (width, height) = self.canvas.size();
        let mut ops = vec![DrawOp::Rect { x: 0.0, y: 0.0, width, height, color: pal.background }];
        let step = 40.0;
        let mut gx = -(sx.rem_euclid(step));
        while gx < width {
            ops.push(DrawOp::Rect { x: gx, y: 0.0, width: 1.0, height, color: pal.grid });
            gx += step;
        }
        let mut gy = -(sy.rem_euclid(step));
        while gy < height {
            ops.push(DrawOp::Rect { x: 0.0, y: gy, width, height: 1.0, color: pal.grid });
            gy += step;
        }
        // Liens, sous les boîtes.
        for (i, e) in st.doc["edges"].as_array().into_iter().flatten().enumerate() {
            let Some(pts) = route(&st.doc, &boxes, e) else { continue };
            let pts: Vec<(f32, f32)> = pts.into_iter().map(|(x, y)| (x - sx, y - sy)).collect();
            let selected = st.selection == Some(Selection::Edge(i));
            let color = if selected { pal.accent } else { pal.line };
            let dashed = e["line"].as_str() == Some("dashed");
            for s in pts.windows(2) {
                segment(&mut ops, s[0], s[1], if selected { 2.0 } else { 1.2 }, color, dashed);
            }
            let n = pts.len();
            let (end, before) = (pts[n - 1], pts[n - 2]);
            let (start, after) = (pts[0], pts[1]);
            head(&mut ops, e["end"].as_str().unwrap_or("none"), end, dir(before, end), color, pal.box_fill);
            head(&mut ops, e["start"].as_str().unwrap_or("none"), start, dir(after, start), color, pal.box_fill);
            let label = str_of(e, "label");
            if !label.is_empty() {
                // Près de l'arrivée, du côté du dernier segment.
                let d = dir(before, end);
                let (tx, ty) = (end.0 - d.0 * 18.0 + d.1.abs() * 6.0, end.1 - d.1 * 18.0 - lh - d.0.abs() * 2.0);
                let tx = if d.0 > 0.0 { tx - label.chars().count() as f32 * cw } else { tx };
                ops.push(DrawOp::Text { x: tx, y: ty, text: label, color: pal.dim, bold: false, italic: false });
            }
        }
        let link_from = match st.link {
            Some(Some(i)) => Some(i),
            _ => None,
        };
        for (ni, b) in boxes.iter().enumerate() {
            let (x, y) = (b.x - sx, b.y - sy);
            if x > width || y > height || x + b.w < 0.0 || y + b.h < 0.0 {
                continue;
            }
            let selected_node = matches!(st.selection, Some(Selection::Node(i)) if i == ni) || link_from == Some(ni);
            ops.push(DrawOp::Rect { x: x + 3.0, y: y + 3.0, width: b.w, height: b.h, color: pal.shadow });
            ops.push(DrawOp::Rect { x, y, width: b.w, height: b.h, color: pal.box_fill });
            let header_h = PAD + b.header.len() as f32 * lh + PAD * 0.5;
            ops.push(DrawOp::Rect { x, y, width: b.w, height: header_h, color: pal.header });
            let mut ty = y + PAD;
            for r in &b.header {
                let tw = r.text.chars().count() as f32 * cw;
                ops.push(DrawOp::Text { x: x + (b.w - tw) / 2.0, y: ty, text: r.text.clone(), color: if r.dim { pal.dim } else { pal.text }, bold: r.bold, italic: r.italic });
                ty += lh;
            }
            ty = y + header_h;
            for (si, s) in b.sections.iter().enumerate() {
                ops.push(DrawOp::Rect { x, y: ty, width: b.w, height: 1.0, color: pal.border });
                ty += PAD * 0.5;
                for (ri, r) in s.iter().enumerate() {
                    if st.selection == Some(Selection::Item(ni, si, ri)) {
                        ops.push(DrawOp::Rect { x: x + 2.0, y: ty, width: b.w - 4.0, height: lh, color: pal.accent.with_alpha(60) });
                    }
                    ops.push(DrawOp::Text { x: x + PAD, y: ty, text: r.text.clone(), color: if r.dim { pal.dim } else { pal.text }, bold: r.bold, italic: r.italic });
                    if r.underline {
                        let tw = r.text.chars().count() as f32 * cw;
                        ops.push(DrawOp::Rect { x: x + PAD, y: ty + m.ascent + 2.0, width: tw, height: 1.0, color: pal.text });
                    }
                    ty += lh;
                }
                if s.is_empty() {
                    ty += lh * 0.5;
                }
                ty += PAD * 0.5;
            }
            let (bc, bw) = if selected_node { (pal.accent, 2.0) } else { (pal.border, 1.0) };
            border(&mut ops, x, y, b.w, b.h, bw, bc);
        }
        if boxes.is_empty() {
            let msg = str_of(&st.doc, "empty");
            ops.push(DrawOp::Text { x: 24.0, y: 24.0, text: if msg.is_empty() { "Diagramme vide.".into() } else { msg }, color: pal.dim, bold: false, italic: false });
        }
        drop(st);
        self.canvas.draw(ops);
    }
}

fn str_of(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

fn flag(v: &Value, k: &str) -> bool {
    v.get(k).and_then(Value::as_bool).unwrap_or(false)
}

// ── Géométrie ──

fn snap(v: f32) -> f32 {
    (v / SNAP).round() * SNAP
}

/// Nœud (et ligne : compartiment, indice) sous un point, la boîte du dessus d'abord.
fn hit_test(boxes: &[NodeBox], x: f32, y: f32) -> Option<(usize, Option<(usize, usize)>)> {
    let (ni, b) = boxes.iter().enumerate().rev().find(|(_, b)| x >= b.x && x <= b.x + b.w && y >= b.y && y <= b.y + b.h)?;
    let line_h = row_height(b);
    let mut ty = b.y + PAD + b.header.len() as f32 * line_h + PAD * 0.5;
    for (si, s) in b.sections.iter().enumerate() {
        ty += PAD * 0.5;
        for ri in 0..s.len() {
            if y >= ty && y < ty + line_h {
                return Some((ni, Some((si, ri))));
            }
            ty += line_h;
        }
        if s.is_empty() {
            ty += line_h * 0.5;
        }
        ty += PAD * 0.5;
    }
    Some((ni, None))
}

/// Hauteur de ligne d'une boîte, déduite de sa hauteur totale.
fn row_height(b: &NodeBox) -> f32 {
    let fixed = PAD + PAD * 0.5 + b.sections.len() as f32 * PAD;
    let units = b.header.len() as f32 + b.sections.iter().map(|s| if s.is_empty() { 0.5 } else { s.len() as f32 }).sum::<f32>();
    ((b.h - fixed) / units.max(1.0)).max(1.0)
}

fn index_of_node(doc: &Value, id: &Value) -> Option<usize> {
    doc["nodes"].as_array()?.iter().position(|n| &n["id"] == id)
}

/// Tracé orthogonal d'un lien entre les bords de deux boîtes.
fn route(doc: &Value, boxes: &[NodeBox], e: &Value) -> Option<Vec<(f32, f32)>> {
    let a = boxes.get(index_of_node(doc, &e["from"])?)?;
    let b = boxes.get(index_of_node(doc, &e["to"])?)?;
    let (ax, ay) = (a.x + a.w / 2.0, a.y + a.h / 2.0);
    let (bx, by) = (b.x + b.w / 2.0, b.y + b.h / 2.0);
    if std::ptr::eq(a, b) {
        // Lien réflexif : une boucle à droite.
        let (x, y) = (a.x + a.w, a.y + 14.0);
        return Some(vec![(x, y), (x + 24.0, y), (x + 24.0, y + 24.0), (x, y + 24.0)]);
    }
    let (ox0, ox1) = (a.x.max(b.x), (a.x + a.w).min(b.x + b.w));
    if ox1 - ox0 > 20.0 && (b.y > a.y + a.h || a.y > b.y + b.h) {
        let x = (ox0 + ox1) / 2.0;
        let (y0, y1) = if b.y > a.y + a.h { (a.y + a.h, b.y) } else { (a.y, b.y + b.h) };
        return Some(vec![(x, y0), (x, y1)]);
    }
    let (oy0, oy1) = (a.y.max(b.y), (a.y + a.h).min(b.y + b.h));
    if oy1 - oy0 > 20.0 && (b.x > a.x + a.w || a.x > b.x + b.w) {
        let y = (oy0 + oy1) / 2.0;
        let (x0, x1) = if b.x > a.x + a.w { (a.x + a.w, b.x) } else { (a.x, b.x + b.w) };
        return Some(vec![(x0, y), (x1, y)]);
    }
    let down = by > ay;
    let y0 = if down { a.y + a.h } else { a.y };
    let right = bx > ax;
    let x1 = if right { b.x } else { b.x + b.w };
    if (down && by > a.y + a.h) || (!down && by < a.y) {
        Some(vec![(ax, y0), (ax, by), (x1, by)])
    } else {
        let x0 = if right { a.x + a.w } else { a.x };
        let ym = (ay + by) / 2.0;
        Some(vec![(x0, ay), ((x0 + x1) / 2.0, ay), ((x0 + x1) / 2.0, ym), ((x0 + x1) / 2.0, by), (x1, by)])
    }
}

fn dir(from: (f32, f32), to: (f32, f32)) -> (f32, f32) {
    let (dx, dy) = (to.0 - from.0, to.1 - from.1);
    let n = (dx * dx + dy * dy).sqrt().max(0.001);
    (dx / n, dy / n)
}

/// Extrémité d'un lien : none, arrow, triangle (creux), triangle-filled,
/// diamond (creux), diamond-filled.
fn head(ops: &mut Vec<DrawOp>, kind: &str, tip: (f32, f32), d: (f32, f32), color: Color, fill: Color) {
    match kind {
        "arrow" => arrow(ops, tip, d, 9.0, color),
        "triangle" => triangle(ops, tip, d, 12.0, color, Some(fill)),
        "triangle-filled" => triangle(ops, tip, d, 12.0, color, None),
        "diamond" => diamond(ops, tip, d, 14.0, color, Some(fill)),
        "diamond-filled" => diamond(ops, tip, d, 14.0, color, None),
        _ => {}
    }
}

/// Segment horizontal ou vertical (éventuellement en pointillés).
fn segment(ops: &mut Vec<DrawOp>, a: (f32, f32), b: (f32, f32), thick: f32, color: Color, dashed: bool) {
    let horizontal = (a.1 - b.1).abs() < 0.5;
    let (len, x0, y0) = if horizontal { ((b.0 - a.0).abs(), a.0.min(b.0), a.1) } else { ((b.1 - a.1).abs(), a.0, a.1.min(b.1)) };
    let (dash, gap) = if dashed { (6.0, 4.0) } else { (len.max(1.0), 0.0) };
    let mut t = 0.0;
    while t < len {
        let l = dash.min(len - t);
        let r = if horizontal {
            DrawOp::Rect { x: x0 + t, y: y0 - thick / 2.0, width: l, height: thick, color }
        } else {
            DrawOp::Rect { x: x0 - thick / 2.0, y: y0 + t, width: thick, height: l, color }
        };
        ops.push(r);
        t += dash + gap;
    }
}

fn border(ops: &mut Vec<DrawOp>, x: f32, y: f32, w: f32, h: f32, t: f32, color: Color) {
    ops.push(DrawOp::Rect { x, y, width: w, height: t, color });
    ops.push(DrawOp::Rect { x, y: y + h - t, width: w, height: t, color });
    ops.push(DrawOp::Rect { x, y, width: t, height: h, color });
    ops.push(DrawOp::Rect { x: x + w - t, y, width: t, height: h, color });
}

/// Triangle plein (ou creux : rempli de `hollow`) dont la pointe est en `tip`.
fn triangle(ops: &mut Vec<DrawOp>, tip: (f32, f32), d: (f32, f32), size: f32, color: Color, hollow: Option<Color>) {
    wedge(ops, tip, d, size, size * 0.55, color);
    if let Some(fill) = hollow {
        let inset = 2.4;
        wedge(ops, (tip.0 - d.0 * inset * 1.8, tip.1 - d.1 * inset * 1.8), d, size - inset * 2.6, (size - inset * 2.6) * 0.55, fill);
    }
}

/// Bandes d'un pixel d'un triangle de longueur `len` et de demi-base `half`.
fn wedge(ops: &mut Vec<DrawOp>, tip: (f32, f32), d: (f32, f32), len: f32, half: f32, color: Color) {
    if len <= 0.0 {
        return;
    }
    let steps = len.ceil() as i32;
    for i in 0..steps {
        let t = i as f32;
        let w = half * t / len;
        if d.0.abs() > d.1.abs() {
            let x = tip.0 - d.0.signum() * t;
            ops.push(DrawOp::Rect { x: x - 0.5, y: tip.1 - w, width: 1.0, height: (2.0 * w).max(1.0), color });
        } else {
            let y = tip.1 - d.1.signum() * t;
            ops.push(DrawOp::Rect { x: tip.0 - w, y: y - 0.5, width: (2.0 * w).max(1.0), height: 1.0, color });
        }
    }
}

fn arrow(ops: &mut Vec<DrawOp>, tip: (f32, f32), d: (f32, f32), size: f32, color: Color) {
    wedge(ops, tip, d, size, size * 0.45, color);
}

/// Losange : `tip` est la pointe sur le bord de la boîte, `d` pointe vers la boîte.
fn diamond(ops: &mut Vec<DrawOp>, tip: (f32, f32), d: (f32, f32), size: f32, color: Color, hollow: Option<Color>) {
    let half = size / 2.0;
    let mid = (tip.0 - d.0 * half, tip.1 - d.1 * half);
    wedge(ops, tip, d, half, half * 0.6, color);
    wedge(ops, mid, (-d.0, -d.1), half, half * 0.6, color);
    let back = (tip.0 - d.0 * size, tip.1 - d.1 * size);
    wedge(ops, back, (-d.0, -d.1), half, half * 0.6, color);
    if let Some(fill) = hollow {
        let s = size - 5.0;
        let h2 = s / 2.0;
        let t2 = (tip.0 - d.0 * 2.5, tip.1 - d.1 * 2.5);
        wedge(ops, t2, d, h2, h2 * 0.6, fill);
        let b2 = (t2.0 - d.0 * s, t2.1 - d.1 * s);
        wedge(ops, b2, (-d.0, -d.1), h2, h2 * 0.6, fill);
    }
}
