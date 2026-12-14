//! Éditeur de diagrammes de classes UML (fichiers `*.uml.json`).
//!
//! Le diagramme est dessiné sur le `Canvas` de NativeUI : classes en boîtes
//! à trois compartiments, relations en lignes orthogonales avec leurs
//! extrémités UML (triangle d'héritage, losanges d'agrégation et de
//! composition, flèche d'association, pointillés de dépendance et de
//! réalisation). On déplace les classes à la souris, on ajoute classes,
//! membres et relations depuis la barre d'outils, on modifie par double-clic
//! (syntaxe UML : `- solde : double`, `+ payer(montant: double) : void`).
//!
//! La génération du code et la relecture du projet sont faites par le Mod
//! du langage (commandes `uml.generate`, `uml.extract`, `uml.export`) ; le
//! format du fichier est décrit dans `docs/mods/uml.md`.

use std::cell::{Cell, RefCell};
use std::path::Path;
use std::rc::{Rc, Weak};

use nativeui::prelude::*;
use nativeui::system::{self, DialogInput};
use serde_json::{json, Value};

use super::editors::CustomDoc;

const FONT_SIZE: f32 = 12.5;
const PAD: f32 = 8.0;
const MIN_WIDTH: f32 = 150.0;
const SNAP: f32 = 10.0;
/// Genres de relations, dans l'ordre de la liste déroulante.
const RELATION_KINDS: &[(&str, &str)] = &[
    ("association", "Association"),
    ("extends", "Héritage"),
    ("implements", "Réalisation"),
    ("aggregation", "Agrégation"),
    ("composition", "Composition"),
    ("dependency", "Dépendance"),
];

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
    /// Couleurs du thème (`--uml-*`, ui/themes/) ; celles qu'il ne donne pas
    /// restent par défaut.
    fn styled(a: CanvasAppearance, w: &impl WidgetExt) -> Self {
        let mut p = Self::new(a);
        for (field, name) in [
            (&mut p.background, "--uml-background"),
            (&mut p.grid, "--uml-grid"),
            (&mut p.box_fill, "--uml-box"),
            (&mut p.header, "--uml-header"),
            (&mut p.border, "--uml-border"),
            (&mut p.text, "--uml-text"),
            (&mut p.dim, "--uml-dim"),
            (&mut p.line, "--uml-line"),
            (&mut p.shadow, "--uml-shadow"),
        ] {
            if let Some(c) = w.style_color(name) {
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

/// Membre d'une classe : attribut, opération ou valeur d'énumération.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Member {
    Attribute(usize),
    Operation(usize),
    Literal(usize),
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Selection {
    Class(usize),
    Member(usize, Member),
    Relation(usize),
}

/// Ligne de texte d'une boîte.
struct Row {
    text: String,
    member: Option<Member>,
    bold: bool,
    italic: bool,
    underline: bool,
    dim: bool,
}

/// Boîte d'une classe, calculée depuis le modèle.
struct ClassBox {
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    header: Vec<Row>,
    /// Compartiments sous l'en-tête (attributs ou valeurs, opérations).
    sections: Vec<Vec<Row>>,
}

#[derive(Clone, Copy)]
enum Drag {
    None,
    Class { index: usize, dx: f32, dy: f32, moved: bool },
    Pan { x: f32, y: f32 },
}

struct State {
    model: Value,
    scroll: (f32, f32),
    metrics: CanvasMetrics,
    palette: Palette,
    selection: Option<Selection>,
    drag: Drag,
    /// Mode « relier » : classe de départ choisie.
    link: Option<Option<usize>>,
}

pub struct DiagramView {
    pub root: VBoxLayout,
    canvas: Canvas,
    relation_kind: ComboBox,
    link_button: PushButton,
    hint: Label,
    st: RefCell<State>,
    modified: Cell<bool>,
    /// État « modifié » changé (onglet).
    pub modified_changed: Signal<()>,
    /// Commande du Mod demandée : id et modèle courant.
    pub command: Signal<(String, Value)>,
    /// Ouvrir le fichier source d'une classe (chemin relatif à l'espace de travail).
    pub open_source: Signal<String>,
    weak: RefCell<Weak<DiagramView>>,
}

impl CustomDoc for DiagramView {
    fn widget(&self) -> &VBoxLayout {
        &self.root
    }

    fn is_modified(&self) -> bool {
        self.modified.get()
    }

    fn save(&self, path: &Path) -> Result<(), String> {
        let text = serde_json::to_string_pretty(&self.st.borrow().model).map_err(|e| e.to_string())?;
        std::fs::write(path, text + "\n").map_err(|e| e.to_string())?;
        self.set_modified(false);
        Ok(())
    }
}

impl DiagramView {
    /// Lit un diagramme ; `Err` si le fichier n'est pas un modèle UML.
    pub fn open(path: &Path) -> Result<Rc<Self>, String> {
        let text = std::fs::read_to_string(path).map_err(|e| e.to_string())?;
        let mut model: Value = if text.trim().is_empty() { json!({}) } else { serde_json::from_str(&text).map_err(|e| e.to_string())? };
        if !model.is_object() {
            return Err("le fichier ne contient pas un objet JSON".into());
        }
        normalize(&mut model);
        Ok(Self::new(model))
    }

    pub fn new(mut model: Value) -> Rc<Self> {
        normalize(&mut model);
        let root = VBoxLayout::with_spacing(0);
        root.set_hexpand(true);
        root.set_vexpand(true);
        let bar = HBoxLayout::with_spacing(4);
        bar.set_contents_margins(8, 4, 8, 4);
        let canvas = Canvas::new();
        canvas.add_class("uml");
        canvas.set_hexpand(true);
        canvas.set_vexpand(true);
        canvas.set_font(CanvasFont { family: FontFamily::Named("JetBrains Mono".into()), size: FONT_SIZE });
        let relation_kind = ComboBox::new(&RELATION_KINDS.iter().map(|(_, l)| *l).collect::<Vec<_>>());
        relation_kind.set_current_index(Some(0));
        let link_button = PushButton::new("Relier");
        link_button.set_tool_tip("Cliquez ensuite sur la classe de départ puis sur la classe d'arrivée");
        let hint = Label::styled("", TextStyle::Caption);
        hint.set_tone(Tone::Dim);
        let me = Rc::new(Self {
            root,
            canvas,
            relation_kind,
            link_button,
            hint,
            st: RefCell::new(State {
                model,
                scroll: (-20.0, -20.0),
                metrics: CanvasMetrics::default(),
                palette: Palette::new(CanvasAppearance::default()),
                selection: None,
                drag: Drag::None,
                link: None,
            }),
            modified: Cell::new(false),
            modified_changed: Signal::new(),
            command: Signal::new(),
            open_source: Signal::new(),
            weak: RefCell::new(Weak::new()),
        });
        *me.weak.borrow_mut() = Rc::downgrade(&me);

        let button = |text: &str, icon: Option<StandardIcon>, tip: &str, f: fn(&Rc<DiagramView>)| {
            let b = PushButton::new(text);
            b.set_style(ButtonStyle::Flat);
            if let Some(i) = icon {
                b.set_icon(i);
            }
            b.set_tool_tip(tip);
            let w = Rc::downgrade(&me);
            b.clicked().connect(move |_| {
                if let Some(me) = w.upgrade() {
                    f(&me);
                }
            });
            bar.add_widget(&b);
            b
        };
        button("Classe", Some(StandardIcon::Add), "Ajouter une classe (ou double-clic sur le fond)", |m| m.add_class("class"));
        button("Interface", None, "Ajouter une interface", |m| m.add_class("interface"));
        button("Énumération", None, "Ajouter une énumération", |m| m.add_class("enum"));
        bar.add_spacing(10);
        button("Attribut", Some(StandardIcon::Add), "Ajouter un attribut à la classe sélectionnée", |m| m.add_member(false));
        button("Opération", Some(StandardIcon::Add), "Ajouter une opération à la classe sélectionnée", |m| m.add_member(true));
        bar.add_spacing(10);
        bar.add_widget(&me.relation_kind);
        bar.add_widget(&me.link_button);
        let w = Rc::downgrade(&me);
        me.link_button.clicked().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.toggle_link();
            }
        });
        button("", Some(StandardIcon::Delete), "Supprimer la sélection (Suppr)", |m| m.delete_selection());
        bar.add_spacing(8);
        bar.add_widget(&me.hint);
        bar.add_stretch();
        button("Relire le code", Some(StandardIcon::Refresh), "Mettre le diagramme à jour depuis le code du projet", |m| m.request("uml.extract"));
        let gen = button("Générer le code", Some(StandardIcon::Code), "Créer ou compléter les classes Java/Kotlin du diagramme", |m| m.request("uml.generate"));
        gen.set_style(ButtonStyle::Accent);
        button("PlantUML", Some(StandardIcon::Document), "Exporter le diagramme en PlantUML (.puml)", |m| m.request("uml.export"));
        me.root.add_widget(&bar);
        me.root.add_widget(&Separator::new());
        me.root.add_widget(&me.canvas);
        me.wire();
        me.update_hint();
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
        // Thème changé ou feuille rechargée : nouvelles couleurs (--uml-*).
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

    // ── Modèle ──

    /// Modèle courant (copie).
    pub fn model(&self) -> Value {
        self.st.borrow().model.clone()
    }

    /// Remplace le modèle (relecture du code) ; le diagramme devient modifié.
    pub fn set_model(&self, mut model: Value) {
        normalize(&mut model);
        let mut st = self.st.borrow_mut();
        st.model = model;
        st.selection = None;
        drop(st);
        self.set_modified(true);
        self.redraw();
    }

    fn set_modified(&self, m: bool) {
        if self.modified.replace(m) != m {
            self.modified_changed.emit(&());
        }
    }

    fn changed(&self) {
        self.set_modified(true);
        self.redraw();
    }

    fn request(self: &Rc<Self>, command: &str) {
        self.command.emit(&(command.to_string(), self.model()));
    }

    fn class(&self, i: usize) -> Option<Value> {
        self.st.borrow().model["classes"].get(i).cloned()
    }

    /// Paquet et langage par défaut des nouvelles classes : ceux de la
    /// classe sélectionnée, sinon de la première classe.
    fn defaults(&self) -> (String, String) {
        let st = self.st.borrow();
        let sel = match st.selection {
            Some(Selection::Class(i) | Selection::Member(i, _)) => Some(i),
            _ => None,
        };
        let c = sel.and_then(|i| st.model["classes"].get(i)).or_else(|| st.model["classes"].get(0));
        let s = |k: &str| c.and_then(|c| c.get(k)).and_then(Value::as_str).unwrap_or_default().to_string();
        let package = c.map(|_| s("package")).unwrap_or_else(|| st.model.get("package").and_then(Value::as_str).unwrap_or_default().to_string());
        let language = if s("language").is_empty() { st.model.get("language").and_then(Value::as_str).unwrap_or("java").to_string() } else { s("language") };
        (package, language)
    }

    fn add_class(self: &Rc<Self>, kind: &str) {
        let pos = self.free_spot();
        self.prompt_class(kind, pos);
    }

    /// Demande le nom d'une nouvelle classe puis l'ajoute en `pos`.
    fn prompt_class(self: &Rc<Self>, kind: &str, pos: (f32, f32)) {
        let title = match kind {
            "interface" => "Nouvelle interface",
            "enum" => "Nouvelle énumération",
            _ => "Nouvelle classe",
        };
        let w = Rc::downgrade(self);
        let kind = kind.to_string();
        let input = DialogInput { text: String::new(), placeholder: "Nom (ex. Client, ou « abstract Compte », « data Point »)".into(), selection: None };
        system::ask_text(None, title, "", "Ajouter", input, move |name| {
            let (Some(me), Some(name)) = (w.upgrade(), name) else { return };
            let Some((kind, name)) = parse_class_spec(&name, &kind) else { return };
            let (package, language) = me.defaults();
            if me.find_class(&qualified(&package, &name)).is_some() {
                return me.flash(&format!("La classe {name} existe déjà."));
            }
            let c = json!({
                "id": qualified(&package, &name), "name": name, "package": package, "kind": kind, "language": language,
                "attributes": [], "operations": [], "x": pos.0, "y": pos.1,
            });
            let mut st = me.st.borrow_mut();
            let arr = st.model["classes"].as_array_mut().expect("classes");
            arr.push(c);
            let i = arr.len() - 1;
            st.selection = Some(Selection::Class(i));
            drop(st);
            me.changed();
        });
    }

    /// Place libre à droite des classes existantes.
    fn free_spot(&self) -> (f32, f32) {
        let boxes = self.layout();
        if boxes.is_empty() {
            return (40.0, 40.0);
        }
        let right = boxes.iter().map(|b| b.x + b.w).fold(0.0, f32::max);
        let top = boxes.iter().map(|b| b.y).fold(f32::MAX, f32::min);
        (snap(right + 60.0), snap(top))
    }

    fn find_class(&self, id: &str) -> Option<usize> {
        let st = self.st.borrow();
        st.model["classes"].as_array()?.iter().position(|c| class_id(c) == id || c["name"].as_str() == Some(id))
    }

    fn selected_class(&self) -> Option<usize> {
        match self.st.borrow().selection {
            Some(Selection::Class(i) | Selection::Member(i, _)) => Some(i),
            _ => None,
        }
    }

    fn add_member(self: &Rc<Self>, operation: bool) {
        let Some(ci) = self.selected_class() else {
            return self.flash("Sélectionnez d'abord une classe.");
        };
        let is_enum = self.class(ci).is_some_and(|c| c["kind"] == "enum");
        let (title, example) = match (operation, is_enum) {
            (true, _) => ("Nouvelle opération", "+ calculer(montant: double) : double"),
            (false, true) => ("Nouvelle valeur ou attribut", "ROUGE   (ou « - code : int » pour un attribut)"),
            (false, false) => ("Nouvel attribut", "- nom : String"),
        };
        let w = Rc::downgrade(self);
        let input = DialogInput { text: String::new(), placeholder: example.into(), selection: None };
        system::ask_text(None, title, "Syntaxe UML : visibilité (+ - # ~), nom, type.", "Ajouter", input, move |text| {
            let (Some(me), Some(text)) = (w.upgrade(), text) else { return };
            me.apply_member_text(ci, None, &text, operation, is_enum);
        });
    }

    /// Ajoute (`existing` vide) ou remplace un membre depuis sa syntaxe UML ;
    /// un texte vide supprime le membre existant.
    fn apply_member_text(&self, ci: usize, existing: Option<Member>, text: &str, operation: bool, is_enum: bool) {
        let text = text.trim();
        let mut st = self.st.borrow_mut();
        let Some(c) = st.model["classes"].get_mut(ci) else { return };
        if let Some(m) = existing {
            remove_member(c, m);
        }
        if text.is_empty() {
            drop(st);
            return self.changed();
        }
        let operation = operation || text.contains('(');
        let new = if operation {
            parse_operation(text).map(|o| (Member::Operation(push(c, "operations", o)), ()))
        } else if is_enum && is_literal(text) {
            Some((Member::Literal(push(c, "literals", json!(text))), ()))
        } else {
            parse_attribute(text).map(|a| (Member::Attribute(push(c, "attributes", a)), ()))
        };
        match new {
            Some((m, ())) => st.selection = Some(Selection::Member(ci, m)),
            None => {
                drop(st);
                return self.flash("Syntaxe non reconnue.");
            }
        }
        drop(st);
        self.changed();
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
            Some(None) => "Cliquez sur la classe de départ…",
            Some(Some(_)) => "…puis sur la classe d'arrivée (Échap pour annuler)",
            None => "",
        };
        self.hint.set_text(t);
        self.link_button.set_style(if self.st.borrow().link.is_some() { ButtonStyle::Accent } else { ButtonStyle::Standard });
    }

    fn flash(&self, t: &str) {
        self.hint.set_text(t);
    }

    fn add_relation(&self, from: usize, to: usize) {
        let kind = RELATION_KINDS[self.relation_kind.current_index().unwrap_or(0).min(RELATION_KINDS.len() - 1)].0;
        let mut st = self.st.borrow_mut();
        let (Some(a), Some(b)) = (st.model["classes"].get(from).cloned(), st.model["classes"].get(to).cloned()) else { return };
        let (fid, tid) = (class_id(&a), class_id(&b));
        if from == to && (kind == "extends" || kind == "implements") {
            return;
        }
        let exists = st.model["relations"].as_array().is_some_and(|r| r.iter().any(|r| r["from"] == fid && r["to"] == tid && r["kind"] == kind));
        if !exists {
            let rel = st.model["relations"].as_array_mut().expect("relations");
            rel.push(json!({"from": fid, "to": tid, "kind": kind}));
            let i = rel.len() - 1;
            st.selection = Some(Selection::Relation(i));
            // Héritage et réalisation : aussi dans la classe (code généré).
            if kind == "extends" || kind == "implements" {
                let list = &mut st.model["classes"][from][kind];
                if !list.is_array() {
                    *list = json!([]);
                }
                let name = b["name"].clone();
                if !list.as_array().unwrap().contains(&name) {
                    list.as_array_mut().unwrap().push(name);
                }
            }
        }
        st.link = None;
        drop(st);
        self.update_hint();
        self.changed();
    }

    fn delete_selection(&self) {
        let sel = self.st.borrow_mut().selection.take();
        let mut st = self.st.borrow_mut();
        match sel {
            None => return,
            Some(Selection::Member(ci, m)) => {
                if let Some(c) = st.model["classes"].get_mut(ci) {
                    remove_member(c, m);
                }
            }
            Some(Selection::Relation(ri)) => {
                let Some(r) = st.model["relations"].as_array_mut().filter(|a| ri < a.len()).map(|a| a.remove(ri)) else { return };
                let kind = r["kind"].as_str().unwrap_or_default().to_string();
                if kind == "extends" || kind == "implements" {
                    let from = r["from"].as_str().unwrap_or_default().to_string();
                    let to_name = r["to"].as_str().unwrap_or_default().rsplit('.').next().unwrap_or_default().to_string();
                    if let Some(c) = st.model["classes"].as_array_mut().and_then(|a| a.iter_mut().find(|c| class_id(c) == from)) {
                        if let Some(list) = c.get_mut(&kind).and_then(Value::as_array_mut) {
                            list.retain(|x| x.as_str().map(|s| s.rsplit('.').next().unwrap_or(s)) != Some(to_name.as_str()));
                        }
                    }
                }
            }
            Some(Selection::Class(ci)) => {
                let Some(c) = st.model["classes"].as_array_mut().filter(|a| ci < a.len()).map(|a| a.remove(ci)) else { return };
                let id = class_id(&c);
                if let Some(r) = st.model["relations"].as_array_mut() {
                    r.retain(|r| r["from"] != id.as_str() && r["to"] != id.as_str());
                }
            }
        }
        drop(st);
        self.changed();
    }

    /// Double-clic : modifier le nom d'une classe, un membre ou une relation.
    fn edit_at(self: &Rc<Self>, sel: Selection) {
        let w = Rc::downgrade(self);
        match sel {
            Selection::Class(ci) => {
                let Some(c) = self.class(ci) else { return };
                let name = c["name"].as_str().unwrap_or_default().to_string();
                if let Some(file) = c.get("file").and_then(Value::as_str).filter(|f| !f.is_empty()) {
                    self.flash(&format!("Fichier : {file} (Ctrl+double-clic pour l'ouvrir)"));
                }
                let input = DialogInput { text: name.clone(), placeholder: String::new(), selection: Some((0, name.chars().count())) };
                system::ask_text(None, &format!("Renommer « {name} »"), "Le code sera renommé à la prochaine génération (nouvelle classe).", "Renommer", input, move |new| {
                    let (Some(me), Some(new)) = (w.upgrade(), new) else { return };
                    let new = new.trim().to_string();
                    if new.is_empty() || new == name || !is_identifier(&new) {
                        return;
                    }
                    me.rename_class(ci, &new);
                });
            }
            Selection::Member(ci, m) => {
                let Some(c) = self.class(ci) else { return };
                let text = member_text(&c, m);
                let is_enum = c["kind"] == "enum";
                let len = text.chars().count();
                let input = DialogInput { text, placeholder: String::new(), selection: Some((0, len)) };
                system::ask_text(None, "Modifier le membre", "Laissez vide pour le supprimer.", "Valider", input, move |t| {
                    let (Some(me), Some(t)) = (w.upgrade(), t) else { return };
                    me.apply_member_text(ci, Some(m), &t, matches!(m, Member::Operation(_)), is_enum);
                });
            }
            Selection::Relation(ri) => {
                let Some(r) = self.st.borrow().model["relations"].get(ri).cloned() else { return };
                let s = |k: &str| r.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
                let text = [s("label"), s("multiplicity")].into_iter().filter(|x| !x.is_empty()).collect::<Vec<_>>().join(" ");
                let input = DialogInput { text, placeholder: "rôle multiplicité (ex. commandes 0..*)".into(), selection: None };
                system::ask_text(None, "Relation", "Nom du rôle et multiplicité côté arrivée.", "Valider", input, move |t| {
                    let (Some(me), Some(t)) = (w.upgrade(), t) else { return };
                    let (label, mult) = parse_role(&t);
                    let mut st = me.st.borrow_mut();
                    if let Some(r) = st.model["relations"].get_mut(ri) {
                        r["label"] = json!(label);
                        r["multiplicity"] = json!(mult);
                    }
                    drop(st);
                    me.changed();
                });
            }
        }
    }

    fn rename_class(&self, ci: usize, new: &str) {
        let mut st = self.st.borrow_mut();
        let Some(c) = st.model["classes"].get_mut(ci) else { return };
        let old_id = class_id(c);
        let old_name = c["name"].as_str().unwrap_or_default().to_string();
        let package = c["package"].as_str().unwrap_or_default().to_string();
        let new_id = qualified(&package, new);
        c["name"] = json!(new);
        c["id"] = json!(new_id);
        // Nouveau fichier : l'ancien reste tel quel.
        if let Some(o) = c.as_object_mut() {
            o.remove("file");
        }
        for r in st.model["relations"].as_array_mut().into_iter().flatten() {
            for k in ["from", "to"] {
                if r[k] == old_id.as_str() {
                    r[k] = json!(new_id);
                }
            }
        }
        for c in st.model["classes"].as_array_mut().into_iter().flatten() {
            for k in ["extends", "implements"] {
                for x in c.get_mut(k).and_then(Value::as_array_mut).into_iter().flatten() {
                    if x == old_name.as_str() || x == old_id.as_str() {
                        *x = json!(new);
                    }
                }
            }
        }
        drop(st);
        self.changed();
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
                // Mode « relier ».
                let link = self.st.borrow().link;
                if let Some(start) = link {
                    let Some((ci, _)) = hit else { return };
                    match start {
                        None => {
                            self.st.borrow_mut().link = Some(Some(ci));
                            self.update_hint();
                            self.redraw();
                        }
                        Some(from) => self.add_relation(from, ci),
                    }
                    return;
                }
                let sel = match hit {
                    Some((ci, Some(m))) => Some(Selection::Member(ci, m)),
                    Some((ci, None)) => Some(Selection::Class(ci)),
                    None => self.relation_at(&boxes, x, y).map(Selection::Relation),
                };
                if p.clicks >= 2 {
                    match (sel, p.modifiers.primary) {
                        (Some(Selection::Class(ci) | Selection::Member(ci, _)), true) => {
                            if let Some(f) = self.class(ci).and_then(|c| c.get("file").and_then(Value::as_str).map(str::to_string)) {
                                self.open_source.emit(&f);
                            }
                        }
                        (Some(s), _) => self.edit_at(s),
                        (None, _) => self.prompt_class("class", (snap(x), snap(y))),
                    }
                    return;
                }
                let mut st = self.st.borrow_mut();
                st.selection = sel;
                st.drag = match hit {
                    Some((ci, _)) => Drag::Class { index: ci, dx: x - boxes[ci].x, dy: y - boxes[ci].y, moved: false },
                    None => Drag::None,
                };
                drop(st);
                self.redraw();
            }
            PointerPhase::Move => {
                let drag = self.st.borrow().drag;
                match drag {
                    Drag::Class { index, dx, dy, .. } if p.button == MouseButton::Primary => {
                        let mut st = self.st.borrow_mut();
                        let (nx, ny) = (snap((x - dx).max(0.0)), snap((y - dy).max(0.0)));
                        if let Some(c) = st.model["classes"].get_mut(index) {
                            if c["x"].as_f64() != Some(nx as f64) || c["y"].as_f64() != Some(ny as f64) {
                                c["x"] = json!(nx);
                                c["y"] = json!(ny);
                                st.drag = Drag::Class { index, dx, dy, moved: true };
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
            // Geste interrompu (capture perdue) : comme un relâchement.
            PointerPhase::Up | PointerPhase::Cancel => {
                let drag = std::mem::replace(&mut self.st.borrow_mut().drag, Drag::None);
                if let Drag::Class { moved: true, .. } = drag {
                    self.changed();
                }
            }
            PointerPhase::Enter | PointerPhase::Leave => {}
        }
    }

    /// Relation sous le pointeur (à quelques pixels d'un segment).
    fn relation_at(&self, boxes: &[ClassBox], x: f32, y: f32) -> Option<usize> {
        let st = self.st.borrow();
        let rels = st.model["relations"].as_array()?;
        for (i, r) in rels.iter().enumerate() {
            let Some(pts) = route(&st.model, boxes, r) else { continue };
            for s in pts.windows(2) {
                let (a, b) = (s[0], s[1]);
                let (x0, x1) = (a.0.min(b.0) - 4.0, a.0.max(b.0) + 4.0);
                let (y0, y1) = (a.1.min(b.1) - 4.0, a.1.max(b.1) + 4.0);
                if x >= x0 && x <= x1 && y >= y0 && y <= y1 {
                    return Some(i);
                }
            }
        }
        None
    }

    // ── Mise en page et dessin ──

    fn layout(&self) -> Vec<ClassBox> {
        let st = self.st.borrow();
        let m = st.metrics;
        let (cw, lh) = (if m.char_width > 0.0 { m.char_width } else { 7.5 }, if m.line_height > 0.0 { m.line_height } else { 17.0 });
        st.model["classes"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|c| {
                let kind = c["kind"].as_str().unwrap_or("class");
                let mut header = Vec::new();
                let stereo = match kind {
                    "interface" => Some("«interface»"),
                    "enum" => Some("«enumeration»"),
                    "record" => Some("«record»"),
                    "annotation" => Some("«annotation»"),
                    "data" => Some("«data»"),
                    "object" => Some("«object»"),
                    _ => None,
                };
                if let Some(s) = stereo {
                    header.push(Row { text: s.into(), member: None, bold: false, italic: false, underline: false, dim: true });
                }
                header.push(Row {
                    text: c["name"].as_str().unwrap_or("?").to_string(),
                    member: None,
                    bold: true,
                    italic: kind == "abstract" || kind == "interface",
                    underline: false,
                   
                    dim: false,
                });
                let pkg = c["package"].as_str().unwrap_or_default();
                if !pkg.is_empty() {
                    header.push(Row { text: pkg.into(), member: None, bold: false, italic: false, underline: false, dim: true });
                }
                let mut first = Vec::new();
                for (i, l) in c["literals"].as_array().into_iter().flatten().enumerate() {
                    first.push(Row { text: l.as_str().unwrap_or_default().into(), member: Some(Member::Literal(i)), bold: false, italic: false, underline: false, dim: false });
                }
                for (i, a) in c["attributes"].as_array().into_iter().flatten().enumerate() {
                    first.push(Row {
                        text: attribute_text(a),
                        member: Some(Member::Attribute(i)),
                        bold: false,
                        italic: false,
                        underline: a["static"].as_bool().unwrap_or(false),
                       
                        dim: false,
                    });
                }
                let ops: Vec<Row> = c["operations"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .enumerate()
                    .map(|(i, o)| Row {
                        text: operation_text(o),
                        member: Some(Member::Operation(i)),
                        bold: false,
                        italic: o["abstract"].as_bool().unwrap_or(false),
                        underline: o["static"].as_bool().unwrap_or(false),
                       
                        dim: false,
                    })
                    .collect();
                let sections = vec![first, ops];
                let widest = header.iter().chain(sections.iter().flatten()).map(|r| r.text.chars().count()).max().unwrap_or(0) as f32;
                let w = (widest * cw + 2.0 * PAD).max(MIN_WIDTH).ceil();
                let body: f32 = sections.iter().map(|s| (s.len() as f32 * lh).max(lh * 0.5) + PAD).sum();
                let h = PAD + header.len() as f32 * lh + PAD * 0.5 + body;
                ClassBox { x: c["x"].as_f64().unwrap_or(0.0) as f32, y: c["y"].as_f64().unwrap_or(0.0) as f32, w, h: h.ceil(), header, sections }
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
        // Grille légère.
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
        // Relations, sous les boîtes.
        for (i, r) in st.model["relations"].as_array().into_iter().flatten().enumerate() {
            let Some(pts) = route(&st.model, &boxes, r) else { continue };
            let pts: Vec<(f32, f32)> = pts.into_iter().map(|(x, y)| (x - sx, y - sy)).collect();
            let selected = st.selection == Some(Selection::Relation(i));
            let color = if selected { pal.accent } else { pal.line };
            let kind = r["kind"].as_str().unwrap_or("association");
            let dashed = kind == "implements" || kind == "dependency";
            for s in pts.windows(2) {
                segment(&mut ops, s[0], s[1], if selected { 2.0 } else { 1.2 }, color, dashed);
            }
            let n = pts.len();
            let (end, before) = (pts[n - 1], pts[n - 2]);
            let (start, after) = (pts[0], pts[1]);
            match kind {
                "extends" | "implements" => triangle(&mut ops, end, dir(before, end), 12.0, color, Some(pal.box_fill)),
                "association" | "dependency" => arrow(&mut ops, end, dir(before, end), 9.0, color),
                "aggregation" => diamond(&mut ops, start, dir(after, start), 14.0, color, Some(pal.box_fill)),
                "composition" => diamond(&mut ops, start, dir(after, start), 14.0, color, None),
                _ => {}
            }
            let label = r["label"].as_str().unwrap_or_default();
            let mult = r["multiplicity"].as_str().unwrap_or_default();
            if !label.is_empty() || !mult.is_empty() {
                // Près de l'arrivée, du côté du dernier segment.
                let d = dir(before, end);
                let (tx, ty) = (end.0 - d.0 * 18.0 + d.1.abs() * 6.0, end.1 - d.1 * 18.0 - lh - d.0.abs() * 2.0);
                let text = [label, mult].into_iter().filter(|x| !x.is_empty()).collect::<Vec<_>>().join("  ");
                let tx = if d.0 > 0.0 { tx - text.chars().count() as f32 * cw } else { tx };
                ops.push(DrawOp::Text { x: tx, y: ty, text, color: pal.dim, bold: false, italic: false });
            }
        }
        // Boîtes.
        let link_from = match st.link {
            Some(Some(i)) => Some(i),
            _ => None,
        };
        for (ci, b) in boxes.iter().enumerate() {
            let (x, y) = (b.x - sx, b.y - sy);
            if x > width || y > height || x + b.w < 0.0 || y + b.h < 0.0 {
                continue;
            }
            let selected_class = matches!(st.selection, Some(Selection::Class(i)) if i == ci) || link_from == Some(ci);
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
            for s in &b.sections {
                ops.push(DrawOp::Rect { x, y: ty, width: b.w, height: 1.0, color: pal.border });
                ty += PAD * 0.5;
                for r in s {
                    let sel = matches!(st.selection, Some(Selection::Member(i, m)) if i == ci && Some(m) == r.member);
                    if sel {
                        ops.push(DrawOp::Rect { x: x + 2.0, y: ty, width: b.w - 4.0, height: lh, color: pal.accent.with_alpha(60) });
                    }
                    ops.push(DrawOp::Text { x: x + PAD, y: ty, text: r.text.clone(), color: pal.text, bold: false, italic: r.italic });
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
            let (bc, bw) = if selected_class { (pal.accent, 2.0) } else { (pal.border, 1.0) };
            border(&mut ops, x, y, b.w, b.h, bw, bc);
        }
        if boxes.is_empty() {
            let msg = "Diagramme vide : « Relire le code » pour l'extraire du projet, ou double-cliquez pour ajouter une classe.";
            ops.push(DrawOp::Text { x: 24.0, y: 24.0, text: msg.into(), color: pal.dim, bold: false, italic: false });
        }
        drop(st);
        self.canvas.draw(ops);
    }
}

// ── Géométrie ──

fn snap(v: f32) -> f32 {
    (v / SNAP).round() * SNAP
}

/// Classe (et membre) sous un point, la boîte du dessus d'abord.
fn hit_test(boxes: &[ClassBox], x: f32, y: f32) -> Option<(usize, Option<Member>)> {
    let (ci, b) = boxes.iter().enumerate().rev().find(|(_, b)| x >= b.x && x <= b.x + b.w && y >= b.y && y <= b.y + b.h)?;
    // Lignes refaites comme au dessin.
    let line_h = row_height(b);
    let mut ty = b.y + PAD + b.header.len() as f32 * line_h + PAD * 0.5;
    for s in &b.sections {
        ty += PAD * 0.5;
        for r in s {
            if y >= ty && y < ty + line_h {
                return Some((ci, r.member));
            }
            ty += line_h;
        }
        if s.is_empty() {
            ty += line_h * 0.5;
        }
        ty += PAD * 0.5;
    }
    Some((ci, None))
}

/// Hauteur de ligne d'une boîte, déduite de sa hauteur totale.
fn row_height(b: &ClassBox) -> f32 {
    // h = PAD + n_header·lh + PAD/2 + Σ(max(n·lh, lh/2) + PAD)
    let fixed = PAD + PAD * 0.5 + b.sections.len() as f32 * PAD;
    let units = b.header.len() as f32 + b.sections.iter().map(|s| if s.is_empty() { 0.5 } else { s.len() as f32 }).sum::<f32>();
    ((b.h - fixed) / units.max(1.0)).max(1.0)
}

fn class_id(c: &Value) -> String {
    match c.get("id").and_then(Value::as_str) {
        Some(id) if !id.is_empty() => id.to_string(),
        _ => qualified(c["package"].as_str().unwrap_or_default(), c["name"].as_str().unwrap_or_default()),
    }
}

fn qualified(package: &str, name: &str) -> String {
    if package.is_empty() {
        name.to_string()
    } else {
        format!("{package}.{name}")
    }
}

fn index_of_class(model: &Value, id: &str) -> Option<usize> {
    let arr = model["classes"].as_array()?;
    arr.iter().position(|c| class_id(c) == id).or_else(|| {
        let simple = id.rsplit('.').next().unwrap_or(id);
        arr.iter().position(|c| c["name"].as_str() == Some(simple))
    })
}

/// Tracé orthogonal d'une relation entre les bords de deux boîtes.
fn route(model: &Value, boxes: &[ClassBox], r: &Value) -> Option<Vec<(f32, f32)>> {
    let a = &boxes[index_of_class(model, r["from"].as_str()?)?];
    let b = &boxes[index_of_class(model, r["to"].as_str()?)?];
    let (ax, ay) = (a.x + a.w / 2.0, a.y + a.h / 2.0);
    let (bx, by) = (b.x + b.w / 2.0, b.y + b.h / 2.0);
    if std::ptr::eq(a, b) {
        // Relation réflexive : une boucle à droite.
        let (x, y) = (a.x + a.w, a.y + 14.0);
        return Some(vec![(x, y), (x + 24.0, y), (x + 24.0, y + 24.0), (x, y + 24.0)]);
    }
    // Recouvrement horizontal : liaison verticale droite.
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
    // Sinon : vertical depuis la boîte de départ, puis horizontal vers
    // l'arrivée (coude) ; l'héritage arrive ainsi par le côté.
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

/// Triangle plein (ou creux : rempli de `hollow`) dont la pointe est en
/// `tip`, orienté selon `d` (horizontal ou vertical), tracé en bandes d'un
/// pixel.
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

/// Flèche ouverte (association navigable, dépendance).
fn arrow(ops: &mut Vec<DrawOp>, tip: (f32, f32), d: (f32, f32), size: f32, color: Color) {
    wedge(ops, tip, d, size, size * 0.45, color);
}

/// Losange (agrégation creuse, composition pleine) côté départ ; `tip` est
/// la pointe sur le bord de la boîte, `d` pointe vers la boîte.
fn diamond(ops: &mut Vec<DrawOp>, tip: (f32, f32), d: (f32, f32), size: f32, color: Color, hollow: Option<Color>) {
    let half = size / 2.0;
    let mid = (tip.0 - d.0 * half, tip.1 - d.1 * half);
    wedge(ops, tip, d, half, half * 0.6, color);
    wedge(ops, mid, (-d.0, -d.1), half, half * 0.6, color);
    // Les deux moitiés se rejoignent au milieu.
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

// ── Texte UML ──

fn vis(v: &Value) -> &str {
    match v["visibility"].as_str().unwrap_or("+") {
        "-" | "private" => "-",
        "#" | "protected" => "#",
        "~" | "package" | "internal" => "~",
        _ => "+",
    }
}

fn attribute_text(a: &Value) -> String {
    let ty = a["type"].as_str().unwrap_or_default();
    let name = a["name"].as_str().unwrap_or_default();
    if ty.is_empty() {
        format!("{} {name}", vis(a))
    } else {
        format!("{} {name} : {ty}", vis(a))
    }
}

fn operation_text(o: &Value) -> String {
    let params: Vec<String> = o["parameters"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|p| format!("{}: {}", p["name"].as_str().unwrap_or_default(), p["type"].as_str().unwrap_or_default()))
        .collect();
    let ret = o["returnType"].as_str().unwrap_or_default();
    let base = format!("{} {}({})", vis(o), o["name"].as_str().unwrap_or_default(), params.join(", "));
    if ret.is_empty() {
        base
    } else {
        format!("{base} : {ret}")
    }
}

fn member_text(c: &Value, m: Member) -> String {
    let prefix = |v: &Value| {
        let mut p = String::new();
        if v["static"].as_bool().unwrap_or(false) {
            p.push_str("static ");
        }
        if v["abstract"].as_bool().unwrap_or(false) {
            p.push_str("abstract ");
        }
        p
    };
    match m {
        Member::Attribute(i) => c["attributes"].get(i).map(|a| insert_after_vis(&attribute_text(a), &prefix(a))).unwrap_or_default(),
        Member::Operation(i) => c["operations"].get(i).map(|o| insert_after_vis(&operation_text(o), &prefix(o))).unwrap_or_default(),
        Member::Literal(i) => c["literals"].get(i).and_then(Value::as_str).unwrap_or_default().to_string(),
    }
}

fn insert_after_vis(text: &str, prefix: &str) -> String {
    if prefix.is_empty() {
        return text.to_string();
    }
    match text.split_once(' ') {
        Some((v, rest)) => format!("{v} {prefix}{rest}"),
        None => format!("{prefix}{text}"),
    }
}

fn push(c: &mut Value, key: &str, v: Value) -> usize {
    if !c[key].is_array() {
        c[key] = json!([]);
    }
    let a = c[key].as_array_mut().unwrap();
    a.push(v);
    a.len() - 1
}

fn remove_member(c: &mut Value, m: Member) {
    let (key, i) = match m {
        Member::Attribute(i) => ("attributes", i),
        Member::Operation(i) => ("operations", i),
        Member::Literal(i) => ("literals", i),
    };
    if let Some(a) = c.get_mut(key).and_then(Value::as_array_mut) {
        if i < a.len() {
            a.remove(i);
        }
    }
}

fn is_identifier(s: &str) -> bool {
    let mut chars = s.chars();
    matches!(chars.next(), Some(c) if c.is_alphabetic() || c == '_' || c == '$') && chars.all(|c| c.is_alphanumeric() || c == '_' || c == '$')
}

fn is_literal(s: &str) -> bool {
    is_identifier(s) && !s.contains(':')
}

/// « Client », « abstract Compte », « interface Payable », « data Point »…
fn parse_class_spec(text: &str, default_kind: &str) -> Option<(String, String)> {
    let words: Vec<&str> = text.split_whitespace().collect();
    let (kind, name) = match words.as_slice() {
        [name] => (default_kind.to_string(), *name),
        [k, name] | [k, "class", name] => {
            let kind = match *k {
                "abstract" => "abstract",
                "interface" => "interface",
                "enum" => "enum",
                "record" => "record",
                "data" => "data",
                "object" => "object",
                "annotation" | "@interface" => "annotation",
                "class" => "class",
                _ => return None,
            };
            (kind.to_string(), *name)
        }
        _ => return None,
    };
    is_identifier(name).then(|| (kind, name.to_string()))
}

/// Visibilité et mots-clés en tête : (visibilité, static, abstract, final, reste).
fn parse_prefix(text: &str) -> (char, bool, bool, bool, &str) {
    let mut rest = text.trim();
    let mut v = None;
    if let Some(c) = rest.chars().next().filter(|c| "+-#~".contains(*c)) {
        v = Some(c);
        rest = rest[1..].trim_start();
    }
    let (mut st, mut ab, mut fi) = (false, false, false);
    loop {
        let word = rest.split_whitespace().next().unwrap_or_default();
        let (keyword, vis) = match word {
            "static" => (true, None),
            "abstract" => (true, None),
            "final" | "val" => (true, None),
            "public" => (true, Some('+')),
            "private" => (true, Some('-')),
            "protected" => (true, Some('#')),
            "internal" => (true, Some('~')),
            _ => (false, None),
        };
        if !keyword || rest.len() == word.len() {
            break;
        }
        match word {
            "static" => st = true,
            "abstract" => ab = true,
            "final" | "val" => fi = true,
            _ => v = vis.or(v),
        }
        rest = rest[word.len()..].trim_start();
    }
    (v.unwrap_or('\0'), st, ab, fi, rest)
}

/// `- nom : String`, `+ static MAX : int`, ou à la Java `String nom`.
fn parse_attribute(text: &str) -> Option<Value> {
    let (v, st, _, fi, rest) = parse_prefix(text);
    let (name, ty) = match rest.split_once(':') {
        Some((n, t)) => (n.trim().to_string(), t.trim().to_string()),
        None => match rest.rsplit_once(char::is_whitespace) {
            Some((t, n)) => (n.trim().to_string(), t.trim().to_string()),
            None => (rest.trim().to_string(), String::new()),
        },
    };
    if !is_identifier(&name) {
        return None;
    }
    let mut a = json!({"name": name, "type": ty, "visibility": if v == '\0' { "-".to_string() } else { v.to_string() }});
    if st {
        a["static"] = json!(true);
    }
    if fi {
        a["final"] = json!(true);
    }
    Some(a)
}

/// `+ payer(montant: double, devise: String) : boolean`.
fn parse_operation(text: &str) -> Option<Value> {
    let (v, st, ab, _, rest) = parse_prefix(text);
    let open = rest.find('(')?;
    let close = rest.rfind(')')?;
    if close < open {
        return None;
    }
    let head = rest[..open].trim();
    // « void payer(...) » à la Java : type avant le nom.
    let (name, java_ret) = match head.rsplit_once(char::is_whitespace) {
        Some((t, n)) => (n.trim(), Some(t.trim())),
        None => (head, None),
    };
    if !is_identifier(name) {
        return None;
    }
    let params: Vec<Value> = split_params(&rest[open + 1..close])
        .into_iter()
        .filter(|p| !p.trim().is_empty())
        .filter_map(|p| {
            let p = p.trim();
            let (n, t) = match p.split_once(':') {
                Some((n, t)) => (n.trim(), t.trim()),
                None => {
                    let (t, n) = p.rsplit_once(char::is_whitespace)?;
                    (n.trim(), t.trim())
                }
            };
            Some(json!({"name": n, "type": t}))
        })
        .collect();
    let after = rest[close + 1..].trim();
    let ret = after.strip_prefix(':').map(str::trim).map(str::to_string).or_else(|| java_ret.map(str::to_string)).unwrap_or_default();
    let mut o = json!({"name": name, "returnType": ret, "parameters": params, "visibility": if v == '\0' { "+".to_string() } else { v.to_string() }});
    if st {
        o["static"] = json!(true);
    }
    if ab {
        o["abstract"] = json!(true);
    }
    Some(o)
}

/// Paramètres séparés par des virgules hors des chevrons (`Map<K, V>`).
fn split_params(s: &str) -> Vec<String> {
    let mut out = vec![String::new()];
    let mut depth = 0;
    for c in s.chars() {
        match c {
            '<' | '(' | '[' => depth += 1,
            '>' | ')' | ']' => depth -= 1,
            ',' if depth == 0 => {
                out.push(String::new());
                continue;
            }
            _ => {}
        }
        out.last_mut().unwrap().push(c);
    }
    out
}

/// « commandes 0..* » → (rôle, multiplicité).
fn parse_role(t: &str) -> (String, String) {
    let mut label = Vec::new();
    let mut mult = String::new();
    for w in t.split_whitespace() {
        if w.chars().all(|c| c.is_ascii_digit() || c == '.' || c == '*' || c == 'n') && w.chars().any(|c| c.is_ascii_digit() || c == '*') {
            mult = w.to_string();
        } else {
            label.push(w);
        }
    }
    (label.join(" "), mult)
}

/// Complète un modèle lu : tableaux présents, ids et positions.
fn normalize(m: &mut Value) {
    for k in ["classes", "relations"] {
        if !m[k].is_array() {
            m[k] = json!([]);
        }
    }
    if m.get("version").is_none() {
        m["version"] = json!(1);
    }
    let n = m["classes"].as_array().map_or(0, Vec::len);
    for i in 0..n {
        let c = &mut m["classes"][i];
        if c.get("id").and_then(Value::as_str).is_none_or(str::is_empty) {
            let id = class_id(c);
            c["id"] = json!(id);
        }
        if c.get("x").and_then(Value::as_f64).is_none() || c.get("y").and_then(Value::as_f64).is_none() {
            c["x"] = json!(40.0 + (i % 4) as f64 * 260.0);
            c["y"] = json!(40.0 + (i / 4) as f64 * 240.0);
        }
    }
}

/// Le chemin désigne-t-il un diagramme UML ?
pub fn is_diagram(path: &Path) -> bool {
    path.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.ends_with(".uml.json"))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::headless_app;

    #[test]
    fn uml_member_syntax() {
        let a = parse_attribute("- solde : double").unwrap();
        assert_eq!((a["name"].as_str(), a["type"].as_str(), a["visibility"].as_str()), (Some("solde"), Some("double"), Some("-")));
        let a = parse_attribute("+ static final MAX : int").unwrap();
        assert_eq!(a["static"], true);
        assert_eq!(a["final"], true);
        assert_eq!(a["visibility"], "+");
        let a = parse_attribute("List<String> noms").unwrap();
        assert_eq!((a["name"].as_str(), a["type"].as_str()), (Some("noms"), Some("List<String>")));
        assert!(parse_attribute("- 3x : int").is_none());

        let o = parse_operation("+ payer(montant: double, frais: Map<String, Integer>) : boolean").unwrap();
        assert_eq!(o["name"], "payer");
        assert_eq!(o["returnType"], "boolean");
        assert_eq!(o["parameters"][1]["type"], "Map<String, Integer>");
        let o = parse_operation("# abstract void calculer(int n)").unwrap();
        assert_eq!((o["visibility"].as_str(), o["abstract"].as_bool(), o["returnType"].as_str()), (Some("#"), Some(true), Some("void")));
        assert_eq!(o["parameters"][0]["name"], "n");
        assert_eq!(operation_text(&o), "# calculer(n: int) : void");
        assert_eq!(member_text(&json!({"operations": [o]}), Member::Operation(0)), "# abstract calculer(n: int) : void");

        assert_eq!(parse_class_spec("abstract Compte", "class"), Some(("abstract".into(), "Compte".into())));
        assert_eq!(parse_class_spec("Client", "interface"), Some(("interface".into(), "Client".into())));
        assert_eq!(parse_class_spec("mauvais nom ici", "class"), None);
        assert_eq!(parse_role("commandes 0..*"), ("commandes".into(), "0..*".into()));
        assert_eq!(parse_role("1"), (String::new(), "1".into()));
    }

    #[test]
    fn diagram_edits_and_saves() {
        let (_app, _b) = headless_app();
        let model = json!({"classes": [
            {"name": "Compte", "package": "banque", "kind": "abstract", "attributes": [{"name": "solde", "type": "double", "visibility": "-"}], "operations": []},
            {"name": "Epargne", "package": "banque", "attributes": [], "operations": []}
        ], "relations": []});
        let v = DiagramView::new(model);
        let mut m = v.model();
        normalize(&mut m);
        assert_eq!(m["classes"][0]["id"], "banque.Compte");
        // Relation d'héritage : aussi dans la classe.
        v.relation_kind.set_current_index(Some(1));
        v.add_relation(1, 0);
        let m = v.model();
        assert_eq!(m["relations"][0]["kind"], "extends");
        assert_eq!(m["relations"][0]["from"], "banque.Epargne");
        assert_eq!(m["classes"][1]["extends"], json!(["Compte"]));
        assert!(v.is_modified());
        // Renommer met à jour relations et héritages.
        v.rename_class(0, "CompteBancaire");
        let m = v.model();
        assert_eq!(m["relations"][0]["to"], "banque.CompteBancaire");
        assert_eq!(m["classes"][1]["extends"], json!(["CompteBancaire"]));
        // Membres.
        v.apply_member_text(0, None, "+ deposer(montant: double) : void", false, false);
        assert_eq!(v.model()["classes"][0]["operations"][0]["name"], "deposer");
        v.apply_member_text(0, Some(Member::Attribute(0)), "", false, false);
        assert_eq!(v.model()["classes"][0]["attributes"], json!([]));
        // Supprimer l'héritage le retire de la classe.
        v.st.borrow_mut().selection = Some(Selection::Relation(0));
        v.delete_selection();
        assert_eq!(v.model()["classes"][1]["extends"], json!([]));
        // Boîtes, tracés et dessin.
        let boxes = v.layout();
        assert_eq!(boxes.len(), 2);
        assert!(boxes[0].w >= MIN_WIDTH);
        assert!(matches!(hit_test(&boxes, boxes[0].x + 5.0, boxes[0].y + 3.0), Some((0, None))));
        v.redraw();
        let d = crate::testutil::TempDir::new();
        let f = d.0.join("a.uml.json");
        v.save(&f).unwrap();
        assert!(!v.is_modified());
        let again = DiagramView::open(&f).unwrap();
        assert_eq!(again.model()["classes"][0]["name"], "CompteBancaire");
        assert!(is_diagram(&f));
    }

    #[test]
    fn routes_are_orthogonal() {
        let model = json!({"classes": [{"id": "A", "name": "A"}, {"id": "B", "name": "B"}]});
        let bx = |x: f32, y: f32| ClassBox { x, y, w: 100.0, h: 80.0, header: vec![], sections: vec![] };
        // Superposées verticalement : segment vertical.
        let r = route(&model, &[bx(0.0, 200.0), bx(0.0, 0.0)], &json!({"from": "A", "to": "B"})).unwrap();
        assert_eq!(r, vec![(50.0, 200.0), (50.0, 80.0)]);
        // En diagonale : coudes horizontaux et verticaux uniquement.
        let r = route(&model, &[bx(0.0, 0.0), bx(300.0, 300.0)], &json!({"from": "A", "to": "B"})).unwrap();
        for s in r.windows(2) {
            assert!(s[0].0 == s[1].0 || s[0].1 == s[1].1);
        }
    }
}
