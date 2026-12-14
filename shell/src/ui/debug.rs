//! Débogage dans l'interface : points d'arrêt (gouttière, F9), démarrage par
//! le débogueur d'un Mod (`contributes.debuggers`, F5 / Ctrl+F5), commandes
//! de pas à pas, pile d'appels, variables et évaluation d'expressions, dans
//! la page « Débogage » du panneau. L'hôte des Mods parle DAP à l'adaptateur.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::{json, Value};

use super::Workbench;
use crate::core_ffi::Pos;

/// Ligne de la liste des variables.
#[derive(Clone, Debug)]
struct VarRow {
    name: String,
    value: String,
    kind: String,
    reference: i64,
    depth: u32,
    expanded: bool,
}

#[derive(Clone, Debug)]
struct Frame {
    id: i64,
    name: String,
    path: Option<PathBuf>,
    line: usize,
}

/// Widgets de la page « Débogage ».
pub struct DebugView {
    title: Label,
    buttons: Vec<(&'static str, PushButton)>,
    frames_list: ListWidget,
    vars_list: ListWidget,
    eval: LineEdit,
    eval_result: Label,
}

#[derive(Default)]
pub struct DebugState {
    /// Points d'arrêt par fichier (lignes à partir de 0), gardés entre les sessions.
    breakpoints: BTreeMap<PathBuf, Vec<usize>>,
    /// Débogueurs déclarés par les Mods.
    debuggers: Vec<Value>,
    active: bool,
    starting: bool,
    no_debug: bool,
    thread: Option<i64>,
    frames: Vec<Frame>,
    frame: Option<i64>,
    vars: Vec<VarRow>,
    /// Éditeur où la ligne d'exécution est surlignée.
    exec: Option<PathBuf>,
    view: Option<Rc<DebugView>>,
}

impl DebugState {
    pub fn debuggers(&self) -> &[Value] {
        &self.debuggers
    }
}

impl Workbench {
    pub(super) fn wire_debug(self: &Rc<Self>) {
        let view = Rc::new(self.build_debug_view());
        self.debug.borrow_mut().view = Some(view.clone());
        let me = Rc::downgrade(self);
        self.editors.breakpoint_toggled.connect(move |(p, line)| {
            if let Some(me) = me.upgrade() {
                me.toggle_breakpoint_at(p, *line);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.opened.connect(move |p| {
            if let Some(me) = me.upgrade() {
                let lines = me.debug.borrow().breakpoints.get(p).cloned().unwrap_or_default();
                if let Some(e) = me.editors.editor_for(p) {
                    e.set_breakpoints(lines);
                }
            }
        });
        let me = Rc::downgrade(self);
        view.frames_list.current_row_changed().connect(move |row| {
            if let (Some(me), Some(row)) = (me.upgrade(), *row) {
                me.select_frame(row);
            }
        });
        let me = Rc::downgrade(self);
        view.vars_list.current_row_changed().connect(move |row| {
            if let (Some(me), Some(row)) = (me.upgrade(), *row) {
                me.toggle_variable(row);
            }
        });
        let me = Rc::downgrade(self);
        view.eval.return_pressed().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.evaluate();
            }
        });
        for (id, b) in &view.buttons {
            let me = Rc::downgrade(self);
            let id = *id;
            b.clicked().connect(move |_| {
                if let Some(me) = me.upgrade() {
                    me.trigger_action(id);
                }
            });
        }
        self.refresh_debug_view();
    }

    fn build_debug_view(&self) -> DebugView {
        let page = &self.panel.debug_page;
        let bar = HBoxLayout::with_spacing(4);
        bar.set_contents_margins(8, 4, 8, 4);
        let title = Label::styled("Aucune session de débogage", TextStyle::Caption);
        title.set_tone(Tone::Dim);
        let mut buttons = Vec::new();
        for (id, text, icon, tip) in [
            ("run.start", "Démarrer", Some(StandardIcon::Play), "Démarrer ou continuer (F5)"),
            ("run.pause", "Pause", None, "Suspendre (F6)"),
            ("run.step_over", "Pas principal", Some(StandardIcon::ChevronRight), "Pas à pas principal (F8)"),
            ("run.step_into", "Entrer", Some(StandardIcon::ArrowDown), "Pas à pas détaillé (F7)"),
            ("run.step_out", "Sortir", Some(StandardIcon::ArrowUp), "Pas à pas sortant (Maj+F8)"),
            ("run.stop", "Arrêter", Some(StandardIcon::Stop), "Arrêter (Maj+F5)"),
        ] {
            let b = PushButton::new(text);
            b.set_style(ButtonStyle::Flat);
            if let Some(i) = icon {
                b.set_icon(i);
            }
            b.set_tool_tip(tip);
            bar.add_widget(&b);
            buttons.push((id, b));
        }
        bar.add_spacing(12);
        bar.add_widget(&title);
        bar.add_stretch();
        page.add_widget(&bar);
        page.add_widget(&Separator::new());

        let frames_list = ListWidget::new();
        frames_list.set_compact(true);
        frames_list.set_vexpand(true);
        let vars_list = ListWidget::new();
        vars_list.set_compact(true);
        vars_list.set_vexpand(true);
        let column = |caption: &str, list: &ListWidget| {
            let c = VBoxLayout::with_spacing(0);
            let l = Label::styled(caption, TextStyle::Caption);
            l.set_tone(Tone::Dim);
            l.set_contents_margins(10, 4, 10, 2);
            c.add_widget(&l);
            c.add_widget(list);
            c.set_hexpand(true);
            c.set_vexpand(true);
            c
        };
        let split = Splitter::new(Orientation::Horizontal);
        split.set_start(&column("PILE D'APPELS", &frames_list));
        split.set_end(&column("VARIABLES", &vars_list));
        split.set_position(320);
        split.set_vexpand(true);
        page.add_widget(&split);

        let eval_row = HBoxLayout::with_spacing(8);
        eval_row.set_contents_margins(8, 4, 8, 4);
        let eval = LineEdit::new();
        eval.set_placeholder_text("Évaluer une expression dans le cadre sélectionné (Entrée)");
        eval.set_hexpand(true);
        let eval_result = Label::styled("", TextStyle::Monospace);
        eval_row.add_widget(&eval);
        eval_row.add_widget(&eval_result);
        page.add_widget(&eval_row);
        DebugView { title, buttons, frames_list, vars_list, eval, eval_result }
    }

    // ── Débogueurs disponibles ──

    /// La liste des Mods a changé : débogueurs déclarés, actions Exécuter.
    pub(super) fn on_debuggers_changed(&self, mods: &[Value]) {
        let mut list = Vec::new();
        for m in mods {
            if m.get("state").and_then(Value::as_str) == Some("disabled") {
                continue;
            }
            list.extend(m.pointer("/contributes/debuggers").and_then(Value::as_array).cloned().unwrap_or_default());
        }
        // Points d'entrée : {langage: expression d'une ligne}.
        let mut entries = Vec::new();
        for d in &list {
            for (lang, re) in d.get("entryPoints").and_then(Value::as_object).into_iter().flatten() {
                match re.as_str().map(regex::Regex::new) {
                    Some(Ok(r)) => entries.push((lang.clone(), r)),
                    _ => self.panel.log(&format!("entryPoints.{lang} : expression illisible")),
                }
            }
        }
        self.editors.set_entry_points(entries);
        self.debug.borrow_mut().debuggers = list;
        self.refresh_debug_view();
        self.refresh_run_candidates();
    }

    /// Débogueur du langage de `path`.
    fn debugger_for(&self, path: &Path) -> Option<Value> {
        let language = self.language_of(path);
        self.debug
            .borrow()
            .debuggers
            .iter()
            .find(|d| d.get("languages").and_then(Value::as_array).is_some_and(|l| l.iter().any(|x| x.as_str() == Some(&language))))
            .cloned()
    }

    /// Fichier à lancer : celui choisi (vue Exécution, explorateur, ▶),
    /// sinon le document courant s'il a un débogueur, sinon le premier
    /// document ouvert qui en a un.
    fn launch_target(&self) -> Option<PathBuf> {
        if let Some(t) = self.run_target().filter(|p| self.debugger_for(p).is_some()) {
            return Some(t);
        }
        let cur = self.editors.current_path().filter(|p| self.debugger_for(p).is_some());
        cur.or_else(|| self.editors.open_documents().into_iter().map(|(p, _)| p).find(|p| self.debugger_for(p).is_some()))
    }

    // ── Points d'arrêt ──

    pub fn toggle_breakpoint(&self) {
        if let (Some(p), Some(e)) = (self.editors.current_path(), self.editors.current_editor()) {
            self.toggle_breakpoint_at(&p, e.cursor_pos().line);
        }
    }

    fn toggle_breakpoint_at(&self, path: &Path, line: usize) {
        let lines = {
            let mut st = self.debug.borrow_mut();
            let v = st.breakpoints.entry(path.to_path_buf()).or_default();
            match v.iter().position(|&l| l == line) {
                Some(i) => {
                    v.remove(i);
                }
                None => {
                    v.push(line);
                    v.sort_unstable();
                }
            }
            v.clone()
        };
        if let Some(e) = self.editors.editor_for(path) {
            e.set_breakpoints(lines.clone());
        }
        let bps: Vec<Value> = lines.iter().map(|l| json!({"line": l + 1})).collect();
        self.post_to_mods(json!({"type": "debug", "action": "setBreakpoints", "path": path.to_string_lossy(), "breakpoints": bps}));
        if lines.is_empty() {
            self.debug.borrow_mut().breakpoints.remove(path);
        }
    }

    // ── Session ──

    /// F5 : continue si le programme est suspendu, sinon démarre.
    pub fn debug_start_or_continue(&self) {
        if self.debug.borrow().active {
            if self.debug.borrow().thread.is_some() {
                self.debug_step("continue");
            }
            return;
        }
        self.debug_start(false);
    }

    pub fn debug_start(&self, no_debug: bool) {
        self.debug_start_file(no_debug, None);
    }

    /// Lance `file` (▶ de la gouttière) ou, sans fichier, celui de
    /// [`Self::launch_target`].
    pub fn debug_start_file(&self, no_debug: bool, file: Option<PathBuf>) {
        if self.debug.borrow().active || self.debug.borrow().starting {
            self.status.set_message("Une exécution est déjà en cours : arrêtez-la d'abord (Maj+F5).");
            return;
        }
        let Some(path) = file.or_else(|| self.launch_target()) else {
            let languages = self.launchable_languages();
            self.show_error(
                "Rien à exécuter",
                &if languages.is_empty() {
                    "Aucun Mod actif ne sait exécuter ou déboguer de fichier. Ouvrez un projet Java ou Kotlin : le Mod Java s'active tout seul.".to_string()
                } else {
                    format!("Choisissez le fichier à exécuter dans la vue Exécution et débogage (Ctrl+Maj+D), ou ouvrez un fichier {} avec une méthode main.", languages.join(" ou "))
                },
            );
            return;
        };
        // Le débogueur compile depuis le disque.
        if !self.editors.unsaved().is_empty() {
            self.editors.save_all();
        }
        {
            let mut st = self.debug.borrow_mut();
            st.starting = true;
            st.no_debug = no_debug;
        }
        let id = self.next_request.get();
        self.next_request.set(id + 1);
        self.pending.borrow_mut().insert(
            id,
            Box::new(|wb: &Workbench, r: Result<Value, String>| {
                if let Err(e) = r {
                    wb.debug.borrow_mut().starting = false;
                    wb.show_error("Impossible de démarrer le débogage", &e);
                    wb.refresh_debug_view();
                }
            }),
        );
        self.post_to_mods(json!({
            "type": "debug", "action": "start", "requestId": id,
            "path": path.to_string_lossy(), "language": self.language_of(&path), "noDebug": no_debug,
        }));
        self.status.set_message(&format!("{} de {}…", if no_debug { "Exécution" } else { "Débogage" }, path.file_name().unwrap_or_default().to_string_lossy()));
        self.refresh_debug_view();
    }

    pub fn debug_stop(&self) {
        if self.debug.borrow().active || self.debug.borrow().starting {
            self.post_to_mods(json!({"type": "debug", "action": "stop"}));
        }
    }

    /// `continue`, `next`, `stepIn`, `stepOut`, `pause`.
    pub fn debug_step(&self, command: &str) {
        if !self.debug.borrow().active {
            return;
        }
        let thread = self.debug.borrow().thread;
        match (command, thread) {
            ("pause", None) => {
                // Pas encore de thread connu : on suspend le premier.
                self.dap("threads", json!({}), |wb, r| {
                    let first = r.ok().and_then(|v| v.pointer("/threads/0/id").and_then(Value::as_i64));
                    if let Some(t) = first {
                        wb.dap("pause", json!({"threadId": t}), |_, _| {});
                    }
                });
            }
            ("pause", Some(_)) => {}
            (_, Some(t)) => {
                self.clear_stop();
                self.dap(command, json!({"threadId": t}), |wb, r| {
                    if let Err(e) = r {
                        wb.status.set_message(&format!("Débogueur : {e}"));
                    }
                });
            }
            (_, None) => {}
        }
    }

    /// Requête DAP à l'adaptateur de la session.
    fn dap(&self, command: &str, arguments: Value, done: impl Fn(&Workbench, Result<Value, String>) + 'static) {
        let id = self.next_request.get();
        self.next_request.set(id + 1);
        self.pending.borrow_mut().insert(id, Box::new(done));
        self.post_to_mods(json!({"type": "dap", "requestId": id, "command": command, "arguments": arguments}));
    }

    /// Évènement `debug` de l'hôte.
    pub(super) fn on_debug_event(&self, e: &Value) {
        let event = e.get("event").and_then(Value::as_str).unwrap_or_default();
        let body = e.get("body").cloned().unwrap_or(Value::Null);
        match event {
            "resolving" => self.status.set_message("Préparation du débogage…"),
            "started" => {
                {
                    let mut st = self.debug.borrow_mut();
                    st.active = true;
                    st.starting = false;
                    st.no_debug = body.get("noDebug").and_then(Value::as_bool).unwrap_or(false);
                }
                if !self.panel.is_visible() {
                    self.toggle_panel();
                }
                if self.debug.borrow().no_debug {
                    self.panel.show_output();
                } else {
                    self.panel.show_debug();
                }
                self.status.set_message(&format!("Session démarrée : {}", body.get("name").and_then(Value::as_str).unwrap_or("débogage")));
            }
            "stopped" => {
                let thread = body.get("threadId").and_then(Value::as_i64);
                let reason = body.get("reason").and_then(Value::as_str).unwrap_or_default();
                if thread.is_some() {
                    self.debug.borrow_mut().thread = thread;
                }
                self.status.set_message(&format!("Programme suspendu ({})", stop_reason(reason)));
                if let Some(t) = self.debug.borrow().thread {
                    self.load_stack(t);
                }
                self.panel.show_debug();
            }
            "continued" => self.clear_stop(),
            "output" => {
                let category = body.get("category").and_then(Value::as_str).unwrap_or("console");
                if category == "telemetry" {
                    return;
                }
                let text = body.get("output").and_then(Value::as_str).unwrap_or_default();
                for line in text.trim_end_matches(['\n', '\r']).lines() {
                    self.panel.log(&if category == "stderr" { format!("! {line}") } else { line.to_string() });
                }
            }
            "exited" => {
                let code = body.get("exitCode").and_then(Value::as_i64).unwrap_or(0);
                self.panel.log(&format!("Programme terminé (code {code})."));
            }
            "ended" => {
                self.clear_stop();
                let mut st = self.debug.borrow_mut();
                st.active = false;
                st.starting = false;
                st.thread = None;
                drop(st);
                self.status.set_message("Session de débogage terminée.");
            }
            _ => {}
        }
        self.refresh_debug_view();
    }

    /// Le programme repart : plus de ligne courante ni de variables.
    fn clear_stop(&self) {
        let exec = {
            let mut st = self.debug.borrow_mut();
            st.frames.clear();
            st.vars.clear();
            st.frame = None;
            st.exec.take()
        };
        if let Some(e) = exec.and_then(|p| self.editors.editor_for(&p)) {
            e.set_exec_line(None);
        }
        self.refresh_debug_view();
    }

    fn load_stack(&self, thread: i64) {
        self.dap("stackTrace", json!({"threadId": thread, "startFrame": 0, "levels": 64}), |wb, r| {
            let Ok(v) = r else { return };
            let frames: Vec<Frame> = v
                .get("stackFrames")
                .and_then(Value::as_array)
                .into_iter()
                .flatten()
                .map(|f| Frame {
                    id: f.get("id").and_then(Value::as_i64).unwrap_or(0),
                    name: f.get("name").and_then(Value::as_str).unwrap_or("?").to_string(),
                    path: f.pointer("/source/path").and_then(Value::as_str).filter(|p| !p.is_empty()).map(PathBuf::from),
                    line: f.get("line").and_then(Value::as_u64).unwrap_or(1) as usize,
                })
                .collect();
            wb.debug.borrow_mut().frames = frames;
            wb.refresh_debug_view();
            // Premier cadre avec une source du projet.
            let first = wb.debug.borrow().frames.iter().position(|f| f.path.as_ref().is_some_and(|p| p.is_file())).unwrap_or(0);
            wb.select_frame(first);
        });
    }

    fn select_frame(&self, row: usize) {
        let Some(f) = self.debug.borrow().frames.get(row).cloned() else { return };
        if self.debug.borrow().frame == Some(f.id) {
            return;
        }
        self.debug.borrow_mut().frame = Some(f.id);
        if let Some(p) = f.path.filter(|p| p.is_file()) {
            let old = self.debug.borrow_mut().exec.replace(p.clone());
            if let Some(e) = old.filter(|o| *o != p).and_then(|o| self.editors.editor_for(&o)) {
                e.set_exec_line(None);
            }
            self.open(&p);
            if let Some(e) = self.editors.editor_for(&p) {
                let line = f.line.saturating_sub(1);
                e.set_exec_line(Some(line));
                e.goto(Pos::new(line, 0));
            }
        }
        self.dap("scopes", json!({"frameId": f.id}), |wb, r| {
            let Ok(v) = r else { return };
            let rows: Vec<VarRow> = v
                .get("scopes")
                .and_then(Value::as_array)
                .into_iter()
                .flatten()
                .map(|s| VarRow {
                    name: s.get("name").and_then(Value::as_str).unwrap_or("?").to_string(),
                    value: String::new(),
                    kind: String::new(),
                    reference: s.get("variablesReference").and_then(Value::as_i64).unwrap_or(0),
                    depth: 0,
                    expanded: false,
                })
                .collect();
            let expensive: Vec<bool> = v.get("scopes").and_then(Value::as_array).into_iter().flatten().map(|s| s.get("expensive").and_then(Value::as_bool).unwrap_or(false)).collect();
            wb.debug.borrow_mut().vars = rows;
            wb.refresh_debug_view();
            // Les portées peu coûteuses (variables locales) sont dépliées.
            for (i, exp) in expensive.into_iter().enumerate().rev() {
                if !exp {
                    wb.toggle_variable(i);
                }
            }
        });
    }

    /// Déplie (charge les enfants) ou replie une variable.
    fn toggle_variable(&self, row: usize) {
        let Some(v) = self.debug.borrow().vars.get(row).cloned() else { return };
        if v.reference <= 0 {
            return;
        }
        if v.expanded {
            let mut st = self.debug.borrow_mut();
            let end = (row + 1..st.vars.len()).find(|&i| st.vars[i].depth <= v.depth).unwrap_or(st.vars.len());
            st.vars.drain(row + 1..end);
            st.vars[row].expanded = false;
            drop(st);
            self.refresh_debug_view();
            return;
        }
        let frame = self.debug.borrow().frame;
        self.dap("variables", json!({"variablesReference": v.reference}), move |wb, r| {
            let Ok(res) = r else { return };
            if wb.debug.borrow().frame != frame {
                return;
            }
            let children: Vec<VarRow> = res
                .get("variables")
                .and_then(Value::as_array)
                .into_iter()
                .flatten()
                .map(|x| VarRow {
                    name: x.get("name").and_then(Value::as_str).unwrap_or("?").to_string(),
                    value: x.get("value").and_then(Value::as_str).unwrap_or_default().to_string(),
                    kind: x.get("type").and_then(Value::as_str).unwrap_or_default().to_string(),
                    reference: x.get("variablesReference").and_then(Value::as_i64).unwrap_or(0),
                    depth: v.depth + 1,
                    expanded: false,
                })
                .collect();
            let mut st = wb.debug.borrow_mut();
            // La ligne a pu bouger : on la retrouve par référence.
            let Some(at) = st.vars.iter().position(|x| x.reference == v.reference && x.depth == v.depth && !x.expanded) else { return };
            st.vars[at].expanded = true;
            st.vars.splice(at + 1..at + 1, children);
            drop(st);
            wb.refresh_debug_view();
        });
    }

    fn evaluate(&self) {
        let Some(view) = self.debug.borrow().view.clone() else { return };
        let expr = view.eval.text();
        if expr.trim().is_empty() || !self.debug.borrow().active {
            return;
        }
        let frame = self.debug.borrow().frame;
        let mut args = json!({"expression": expr, "context": "repl"});
        if let Some(f) = frame {
            args["frameId"] = json!(f);
        }
        self.dap("evaluate", args, move |wb, r| {
            let text = match r {
                Ok(v) => v.get("result").and_then(Value::as_str).unwrap_or_default().to_string(),
                Err(e) => format!("erreur : {e}"),
            };
            if let Some(view) = wb.debug.borrow().view.clone() {
                view.eval_result.set_text(text.clone());
            }
            wb.panel.log(&format!("> {expr}\n{text}"));
        });
    }

    /// Met à jour la page « Débogage » et l'état des actions.
    fn refresh_debug_view(&self) {
        let st = self.debug.borrow();
        let has_debugger = !st.debuggers.is_empty();
        let suspended = st.active && st.thread.is_some() && !st.frames.is_empty();
        let enabled = |id: &str| match id {
            "run.start" => has_debugger && (!st.active || suspended),
            "run.start_nodebug" | "run.build" => has_debugger && !st.active && !st.starting,
            "run.pause" => st.active && !suspended && !st.no_debug,
            "run.step_over" | "run.step_into" | "run.step_out" => suspended,
            "run.stop" => st.active || st.starting,
            "run.toggle_breakpoint" => true,
            _ => true,
        };
        for id in ["run.start", "run.start_nodebug", "run.build", "run.pause", "run.step_over", "run.step_into", "run.step_out", "run.stop"] {
            self.window.set_action_enabled(id, enabled(id));
        }
        let Some(view) = st.view.clone() else { return };
        for (id, b) in &view.buttons {
            b.set_enabled(enabled(id));
            if *id == "run.start" {
                b.set_text(if st.active { "Continuer" } else { "Démarrer" });
            }
        }
        view.title.set_text(if st.starting {
            "Démarrage…"
        } else if suspended {
            "Suspendu"
        } else if st.active {
            "En cours d'exécution"
        } else {
            "Aucune session de débogage"
        });
        let frames = st
            .frames
            .iter()
            .map(|f| ListItem {
                title: f.name.clone(),
                subtitle: Some(match &f.path {
                    Some(p) => format!("{}:{}", p.file_name().unwrap_or_default().to_string_lossy(), f.line),
                    None => format!("ligne {}", f.line),
                }),
                icon: None,
                indent: 0,
                tint: None,
            })
            .collect();
        view.frames_list.set_items(frames);
        let selected = st.frame.and_then(|id| st.frames.iter().position(|f| f.id == id));
        view.frames_list.set_current_row(selected);
        let vars = st
            .vars
            .iter()
            .map(|v| ListItem {
                title: if v.depth == 0 && v.value.is_empty() {
                    v.name.clone()
                } else {
                    format!("{} = {}", v.name, v.value)
                },
                subtitle: (!v.kind.is_empty()).then(|| v.kind.clone()),
                icon: (v.reference > 0).then_some(if v.expanded { StandardIcon::ChevronDown } else { StandardIcon::ChevronRight }),
                indent: v.depth,
                tint: None,
            })
            .collect();
        view.vars_list.set_items(vars);
        view.vars_list.set_current_row(None);
    }

    /// Construire : commande `buildCommand` du débogueur du fichier courant.
    pub fn run_build(&self) {
        let Some(path) = self.launch_target() else {
            return self.status.set_message("Rien à construire pour ce fichier.");
        };
        let Some(cmd) = self.debugger_for(&path).and_then(|d| d.get("buildCommand").and_then(Value::as_str).map(str::to_string)) else {
            return self.status.set_message("Le Mod de ce langage ne déclare pas de commande de construction.");
        };
        if !self.editors.unsaved().is_empty() {
            self.editors.save_all();
        }
        self.status.set_message("Construction…");
        self.run_mod_command(&cmd, json!([]), |wb, r| match r {
            Ok(_) => wb.status.set_message("Construction terminée."),
            Err(e) => wb.show_error("Échec de la construction", &e),
        });
    }
}

fn stop_reason(r: &str) -> &str {
    match r {
        "breakpoint" => "point d'arrêt",
        "step" => "pas à pas",
        "exception" => "exception",
        "pause" => "pause",
        "entry" => "entrée",
        "function breakpoint" => "point d'arrêt de fonction",
        "data breakpoint" => "point d'arrêt de données",
        other => other,
    }
}
