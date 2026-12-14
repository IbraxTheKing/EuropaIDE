//! Terminal intégré (page « Terminal » du panneau) : le shell de l'OS dans
//! un pseudo-terminal (ConPTY sous Windows, PTY sous Linux et macOS), un
//! émulateur VT (`vt100`) et le rendu sur un canvas NativeUI.
//!
//! Le shell démarre dans le dossier ouvert la première fois que la page est
//! affichée ; à la fin du processus, Entrée en relance un.

use std::cell::{Cell, RefCell};
use std::io::{Read, Write};
use std::num::NonZeroU16;
use std::path::PathBuf;
use std::rc::{Rc, Weak};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

use nativeui::prelude::*;
use portable_pty::{native_pty_system, Child, CommandBuilder, MasterPty, PtySize};

const SCROLLBACK: usize = 5000;
const PAD: f32 = 6.0;

/// Raccourcis gardés par le terminal (contrôle du shell, copier-coller).
const CAPTURED: &[&str] = &[
    "Primary+A", "Primary+B", "Primary+C", "Primary+D", "Primary+E", "Primary+F", "Primary+K", "Primary+L", "Primary+N", "Primary+P", "Primary+R",
    "Primary+U", "Primary+W", "Primary+Z", "Primary+Shift+C", "Primary+Shift+V",
];

struct Session {
    master: Box<dyn MasterPty + Send>,
    writer: Box<dyn Write + Send>,
    child: Box<dyn Child + Send + Sync>,
}

pub struct Terminal {
    pub root: VBoxLayout,
    canvas: Canvas,
    cwd: RefCell<PathBuf>,
    session: RefCell<Option<Session>>,
    parser: RefCell<vt100::Parser>,
    /// Sortie et fin du shell en cours (neufs à chaque démarrage : le fil
    /// de lecture d'un shell arrêté ne touche plus au suivant).
    incoming: RefCell<Arc<Mutex<Vec<u8>>>>,
    exited: RefCell<Arc<AtomicBool>>,
    ended: Cell<bool>,
    timer: Timer,
    size: Cell<(u16, u16)>,
    appearance: Cell<CanvasAppearance>,
    weak: RefCell<Weak<Self>>,
    profiles: Vec<Profile>,
    profile: Cell<usize>,
}

impl Terminal {
    pub fn new(cwd: PathBuf) -> Rc<Self> {
        let root = VBoxLayout::with_spacing(0);
        // Choix du terminal, au-dessus de l'écran.
        let profiles = detect_profiles();
        let bar = HBoxLayout::with_spacing(6);
        bar.set_contents_margins(6, 2, 6, 2);
        let names: Vec<&str> = profiles.iter().map(|p| p.name.as_str()).collect();
        let chooser = ComboBox::new(&names);
        chooser.set_current_index(Some(0));
        chooser.set_tool_tip("Terminal à utiliser");
        bar.add_widget(&chooser);
        let restart = PushButton::new("");
        restart.set_icon(StandardIcon::Refresh);
        restart.set_style(ButtonStyle::Flat);
        restart.set_tool_tip("Relancer le terminal");
        bar.add_widget(&restart);
        bar.add_stretch();
        root.add_widget(&bar);
        let canvas = Canvas::new();
        canvas.set_hexpand(true);
        canvas.set_vexpand(true);
        // Police : règle `Canvas.terminal` de ui/europaide.nuis.
        canvas.add_class("terminal");
        canvas.set_cursor(CursorShape::Text);
        canvas.capture_shortcuts(CAPTURED);
        root.add_widget(&canvas);
        let me = Rc::new(Self {
            root,
            appearance: Cell::new(canvas.appearance()),
            canvas,
            cwd: RefCell::new(cwd),
            session: RefCell::new(None),
            parser: RefCell::new(vt100::Parser::new(nz(24), nz(80), SCROLLBACK)),
            incoming: RefCell::new(Arc::new(Mutex::new(Vec::new()))),
            exited: RefCell::new(Arc::new(AtomicBool::new(false))),
            ended: Cell::new(false),
            timer: Timer::with_interval(30),
            size: Cell::new((24, 80)),
            weak: RefCell::new(Weak::new()),
            profile: Cell::new(0),
            profiles,
        });
        *me.weak.borrow_mut() = Rc::downgrade(&me);
        let w = Rc::downgrade(&me);
        chooser.current_index_changed().connect(move |i| {
            if let (Some(me), Some(i)) = (w.upgrade(), *i) {
                me.profile.set(i);
                me.restart();
            }
        });
        let w = Rc::downgrade(&me);
        restart.clicked().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.restart();
            }
        });
        let w = Rc::downgrade(&me);
        me.timer.timeout().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.poll();
            }
        });
        let w = Rc::downgrade(&me);
        me.canvas.resized().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.fit();
            }
        });
        let w = Rc::downgrade(&me);
        me.canvas.metrics_changed().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.fit();
            }
        });
        let w = Rc::downgrade(&me);
        me.canvas.appearance_changed().connect(move |a| {
            if let Some(me) = w.upgrade() {
                me.appearance.set(*a);
                me.redraw();
            }
        });
        // Thème changé ou feuille rechargée : nouvelles couleurs.
        let w = Rc::downgrade(&me);
        let conn = nativeui::markup::style_changed().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.redraw();
            }
        });
        me.canvas.own(conn);
        let w = Rc::downgrade(&me);
        me.canvas.key_pressed().connect(move |k| {
            if let Some(me) = w.upgrade() {
                me.on_key(k);
            }
        });
        let w = Rc::downgrade(&me);
        me.canvas.text_input().connect(move |t| {
            if let Some(me) = w.upgrade() {
                me.send(t.as_bytes());
            }
        });
        let w = Rc::downgrade(&me);
        me.canvas.scrolled().connect(move |(_, dy)| {
            if let Some(me) = w.upgrade() {
                me.scroll(*dy);
            }
        });
        let w = Rc::downgrade(&me);
        me.canvas.pointer().connect(move |p| {
            if let (Some(me), PointerPhase::Down) = (w.upgrade(), p.phase) {
                me.canvas.set_focus();
            }
        });
        me
    }

    /// Démarre le shell s'il ne tourne pas, et donne le focus.
    pub fn activate(&self) {
        if self.session.borrow().is_none() {
            if let Err(e) = self.start() {
                self.parser.borrow_mut().process(format!("Impossible de démarrer le terminal : {e}\r\n").as_bytes());
            }
            self.redraw();
        }
        self.canvas.set_focus();
    }

    /// Arrête le shell en cours et en démarre un (autre terminal choisi).
    fn restart(&self) {
        if let Some(mut s) = self.session.borrow_mut().take() {
            let _ = s.child.kill();
        }
        self.timer.stop();
        self.ended.set(false);
        self.parser.borrow_mut().process(b"\x1b[0m\x1b[2J\x1b[3J\x1b[H");
        self.activate();
    }

    fn start(&self) -> Result<(), String> {
        let (rows, cols) = self.size.get();
        let pair = native_pty_system()
            .openpty(PtySize { rows, cols, pixel_width: 0, pixel_height: 0 })
            .map_err(|e| e.to_string())?;
        let mut cmd = shell_command(self.profiles.get(self.profile.get()));
        cmd.cwd(self.cwd.borrow().as_os_str());
        cmd.env("TERM", "xterm-256color");
        cmd.env("COLORTERM", "truecolor");
        cmd.env("TERM_PROGRAM", "EuropaIDE");
        let child = pair.slave.spawn_command(cmd).map_err(|e| e.to_string())?;
        drop(pair.slave);
        let mut reader = pair.master.try_clone_reader().map_err(|e| e.to_string())?;
        let writer = pair.master.take_writer().map_err(|e| e.to_string())?;
        let (incoming, exited) = (Arc::new(Mutex::new(Vec::new())), Arc::new(AtomicBool::new(false)));
        *self.incoming.borrow_mut() = incoming.clone();
        *self.exited.borrow_mut() = exited.clone();
        std::thread::spawn(move || {
            let mut buf = [0u8; 8192];
            loop {
                match reader.read(&mut buf) {
                    Ok(0) | Err(_) => break,
                    Ok(n) => incoming.lock().map(|mut v| v.extend_from_slice(&buf[..n])).unwrap_or(()),
                }
            }
            exited.store(true, Ordering::SeqCst);
        });
        *self.session.borrow_mut() = Some(Session { master: pair.master, writer, child });
        self.ended.set(false);
        self.timer.start();
        Ok(())
    }

    /// Réponse du terminal au programme (pas une frappe).
    fn send_raw(&self, bytes: &[u8]) {
        if let Some(s) = self.session.borrow_mut().as_mut() {
            let _ = s.writer.write_all(bytes);
            let _ = s.writer.flush();
        }
    }

    fn send(&self, bytes: &[u8]) {
        if self.ended.get() {
            // Processus terminé : Entrée relance un shell.
            if bytes == b"\r" {
                *self.session.borrow_mut() = None;
                self.parser.borrow_mut().process(b"\x1b[2J\x1b[H");
                self.activate();
            }
            return;
        }
        self.parser.borrow_mut().screen_mut().set_scrollback(0);
        if let Some(s) = self.session.borrow_mut().as_mut() {
            let _ = s.writer.write_all(bytes);
            let _ = s.writer.flush();
        }
    }

    fn on_key(&self, k: &KeyEvent) {
        let m = k.modifiers;
        let app = self.parser.borrow().screen().application_cursor();
        let arrow = |c: char| if app { format!("\x1bO{c}") } else { format!("\x1b[{c}") };
        let seq: String = match k.key {
            Key::Char(c) if m.primary && m.shift && c.eq_ignore_ascii_case(&'v') => return self.paste(),
            Key::Char(c) if m.primary && m.shift && c.eq_ignore_ascii_case(&'c') => {
                nativeui::clipboard::set_text(&self.parser.borrow().screen().contents());
                return;
            }
            Key::Char(c) if m.primary && c.is_ascii_alphabetic() => ((c.to_ascii_lowercase() as u8 - b'a' + 1) as char).to_string(),
            Key::Char(c) if m.alt => format!("\x1b{c}"),
            Key::Char(_) => return,
            Key::Space if m.primary => "\0".into(),
            Key::Space => " ".into(),
            Key::Enter => "\r".into(),
            Key::Backspace if m.alt || m.primary => "\x1b\x7f".into(),
            Key::Backspace => "\x7f".into(),
            Key::Tab if m.shift => "\x1b[Z".into(),
            Key::Tab => "\t".into(),
            Key::Escape => "\x1b".into(),
            Key::Up => arrow('A'),
            Key::Down => arrow('B'),
            Key::Right if m.primary => "\x1b[1;5C".into(),
            Key::Left if m.primary => "\x1b[1;5D".into(),
            Key::Right => arrow('C'),
            Key::Left => arrow('D'),
            Key::Home => arrow('H'),
            Key::End => arrow('F'),
            Key::PageUp if m.shift => return self.scroll(-10.0),
            Key::PageDown if m.shift => return self.scroll(10.0),
            Key::PageUp => "\x1b[5~".into(),
            Key::PageDown => "\x1b[6~".into(),
            Key::Insert => "\x1b[2~".into(),
            Key::Delete => "\x1b[3~".into(),
            Key::F(n @ 1..=4) => format!("\x1bO{}", (b'P' + n - 1) as char),
            Key::F(n) => {
                let code = match n {
                    5 => 15,
                    6 => 17,
                    7 => 18,
                    8 => 19,
                    9 => 20,
                    10 => 21,
                    11 => 23,
                    12 => 24,
                    _ => return,
                };
                format!("\x1b[{code}~")
            }
        };
        self.send(seq.as_bytes());
    }

    fn paste(&self) {
        let bracketed = self.parser.borrow().screen().bracketed_paste();
        let me = self.weak.borrow().clone();
        nativeui::clipboard::request_text(move |t| {
            let (Some(t), Some(me)) = (t, me.upgrade()) else { return };
            let text = t.replace("\r\n", "\r").replace('\n', "\r");
            if bracketed {
                me.send(format!("\x1b[200~{text}\x1b[201~").as_bytes());
            } else {
                me.send(text.as_bytes());
            }
        });
    }

    fn scroll(&self, dy: f32) {
        let mut p = self.parser.borrow_mut();
        let cur = p.screen().scrollback() as i64;
        let lines = (dy * 3.0).round() as i64;
        p.screen_mut().set_scrollback((cur - lines).max(0) as usize);
        drop(p);
        self.redraw();
    }

    /// Taille en cellules d'après le canvas.
    fn fit(&self) {
        let m = self.canvas.metrics();
        let (w, h) = self.canvas.size();
        if m.char_width <= 0.0 || m.line_height <= 0.0 || w <= 0.0 || h <= 0.0 {
            return;
        }
        let cols = (((w - 2.0 * PAD) / m.char_width).floor() as i64).clamp(10, 1000) as u16;
        let rows = (((h - 2.0 * PAD) / m.line_height).floor() as i64).clamp(2, 500) as u16;
        if self.size.get() != (rows, cols) {
            self.size.set((rows, cols));
            self.parser.borrow_mut().screen_mut().set_size(nz(rows), nz(cols));
            if let Some(s) = self.session.borrow().as_ref() {
                let _ = s.master.resize(PtySize { rows, cols, pixel_width: 0, pixel_height: 0 });
            }
        }
        self.redraw();
    }

    fn poll(&self) {
        let incoming = self.incoming.borrow().clone();
        let data = std::mem::take(&mut *incoming.lock().unwrap_or_else(|e| e.into_inner()));
        if !data.is_empty() {
            // Les demandes de position du curseur (ESC [ 6 n) reçoivent une
            // réponse, comme dans un vrai terminal : ConPTY attend celle du
            // démarrage avant d'afficher quoi que ce soit.
            let mut start = 0;
            for at in find_all(&data, b"\x1b[6n") {
                let end = at + 4;
                self.parser.borrow_mut().process(&data[start..end]);
                start = end;
                let (r, c) = self.parser.borrow().screen().cursor_position();
                self.send_raw(format!("\x1b[{};{}R", r + 1, c + 1).as_bytes());
            }
            for at in find_all(&data, b"\x1b[c") {
                let _ = at;
                self.send_raw(b"\x1b[?1;2c");
            }
            let mut parser = self.parser.borrow_mut();
            parser.process(&data[start..]);
            // Nouvelle sortie : toujours montrer la dernière ligne, même si
            // l'historique était remonté.
            parser.screen_mut().set_scrollback(0);
            drop(parser);
            // Réajuste la taille au passage (redimensionnement manqué).
            self.fit();
        }
        let exited = self.exited.borrow().load(Ordering::SeqCst);
        if exited && !self.ended.get() && incoming.lock().map(|v| v.is_empty()).unwrap_or(true) {
            if let Some(s) = self.session.borrow_mut().as_mut() {
                let _ = s.child.try_wait();
            }
            self.ended.set(true);
            self.timer.stop();
            self.parser.borrow_mut().process("\r\n\x1b[2m[processus terminé — Entrée pour relancer]\x1b[0m\r\n".as_bytes());
            self.redraw();
        }
    }

    fn redraw(&self) {
        let m = self.canvas.metrics();
        if m.char_width <= 0.0 {
            return;
        }
        let a = self.appearance.get();
        let pal = Palette::styled(a.dark, &self.canvas);
        let (w, h) = self.canvas.size();
        let mut ops = vec![DrawOp::Rect { x: 0.0, y: 0.0, width: w, height: h, color: pal.bg }];
        let p = self.parser.borrow();
        let screen = p.screen();
        let (rows, cols) = screen.size();
        let (rows, cols) = (rows.get(), cols.get());
        let (cr, cc) = screen.cursor_position();
        let show_cursor = !screen.hide_cursor() && screen.scrollback() == 0 && !self.ended.get();
        // Si le canvas montre moins de lignes que l'écran du terminal (taille
        // pas encore ajustée, panneau réduit), on garde le bas visible : la
        // ligne du curseur, ou la dernière ligne non vide.
        let fits = (((h - 2.0 * PAD) / m.line_height).floor().max(1.0)) as u16;
        let first = if fits < rows {
            let last_used = (0..rows).rev().find(|&r| (0..cols).any(|c| screen.cell(r, c).is_some_and(|x| !x.contents().trim().is_empty()))).unwrap_or(0);
            (cr.max(last_used) + 1).saturating_sub(fits).min(rows - fits)
        } else {
            0
        };
        for r in first..rows {
            let y = PAD + (r - first) as f32 * m.line_height;
            // Fonds, puis texte par plages de même style.
            let mut run = String::new();
            let mut run_start = 0u16;
            let mut run_style: Option<(Color, bool, bool)> = None;
            let flush = |ops: &mut Vec<DrawOp>, run: &mut String, start: u16, style: Option<(Color, bool, bool)>| {
                if let (false, Some((color, bold, italic))) = (run.trim_end().is_empty(), style) {
                    ops.push(DrawOp::Text { x: PAD + start as f32 * m.char_width, y, text: std::mem::take(run), color, bold, italic });
                }
                run.clear();
            };
            for c in 0..cols {
                let Some(cell) = screen.cell(r, c) else { continue };
                if cell.is_wide_continuation() {
                    continue;
                }
                let mut fg = pal.color(cell.fgcolor(), true, cell.bold());
                let mut bg = pal.color(cell.bgcolor(), false, false);
                if cell.inverse() {
                    std::mem::swap(&mut fg, &mut bg);
                }
                if cell.dim() {
                    fg = fg.with_alpha(150);
                }
                let at_cursor = show_cursor && r == cr && c == cc;
                if at_cursor {
                    bg = pal.cursor.unwrap_or(a.accent);
                    fg = pal.bg;
                }
                let width = if cell.is_wide() { 2.0 } else { 1.0 };
                if bg != pal.bg {
                    ops.push(DrawOp::Rect { x: PAD + c as f32 * m.char_width, y, width: width * m.char_width, height: m.line_height, color: bg });
                }
                let style = Some((fg, cell.bold(), cell.italic()));
                if style != run_style {
                    flush(&mut ops, &mut run, run_start, run_style);
                    run_start = c;
                    run_style = style;
                }
                let s = cell.contents();
                if s.is_empty() {
                    run.push(' ');
                } else {
                    run.push_str(s);
                }
                if cell.underline() {
                    ops.push(DrawOp::Rect { x: PAD + c as f32 * m.char_width, y: y + m.line_height - 1.5, width: width * m.char_width, height: 1.0, color: fg });
                }
            }
            flush(&mut ops, &mut run, run_start, run_style);
        }
        if screen.scrollback() > 0 {
            let label = format!(" ↑ {} lignes ", screen.scrollback());
            let lw = label.chars().count() as f32 * m.char_width;
            ops.push(DrawOp::Rect { x: w - lw - PAD, y: PAD, width: lw, height: m.line_height, color: a.accent });
            ops.push(DrawOp::Text { x: w - lw - PAD, y: PAD, text: label, color: pal.bg, bold: false, italic: false });
        }
        drop(p);
        self.canvas.draw(ops);
        self.canvas.set_caret_rect(PAD + cc as f32 * m.char_width, PAD + cr.saturating_sub(first) as f32 * m.line_height, 2.0, m.line_height);
    }
}

impl Drop for Terminal {
    fn drop(&mut self) {
        if let Some(s) = self.session.get_mut().as_mut() {
            let _ = s.child.kill();
        }
    }
}

fn find_all(hay: &[u8], needle: &[u8]) -> Vec<usize> {
    hay.windows(needle.len()).enumerate().filter(|(_, w)| *w == needle).map(|(i, _)| i).collect()
}

fn nz(n: u16) -> NonZeroU16 {
    NonZeroU16::new(n.max(1)).unwrap_or(NonZeroU16::MIN)
}

/// Terminal proposé dans la liste : nom affiché, programme et arguments.
#[derive(Clone, Debug, PartialEq)]
pub struct Profile {
    pub name: String,
    pub program: PathBuf,
    pub args: Vec<String>,
}

fn find_in_path(name: &str) -> Option<PathBuf> {
    let path = std::env::var_os("PATH")?;
    std::env::split_paths(&path).map(|d| d.join(name)).find(|p| p.is_file())
}

/// Terminaux disponibles : PowerShell, PowerShell 7, Invite de commandes,
/// WSL et Git Bash sous Windows ; le shell de l'utilisateur puis bash, zsh
/// et fish ailleurs. Le premier est celui par défaut.
pub fn detect_profiles() -> Vec<Profile> {
    let mut out = Vec::new();
    let mut add = |name: &str, program: Option<PathBuf>, args: &[&str]| {
        if let Some(program) = program {
            if !out.iter().any(|p: &Profile| p.program == program) {
                out.push(Profile { name: name.into(), program, args: args.iter().map(|a| a.to_string()).collect() });
            }
        }
    };
    if cfg!(windows) {
        add("PowerShell", find_in_path("powershell.exe").or_else(|| Some(PathBuf::from("powershell.exe"))), &["-NoLogo"]);
        add("PowerShell 7", find_in_path("pwsh.exe"), &["-NoLogo"]);
        add("Invite de commandes", find_in_path("cmd.exe").or_else(|| Some(PathBuf::from("cmd.exe"))), &[]);
        add("WSL", find_in_path("wsl.exe"), &[]);
        let git_bash = ["ProgramFiles", "ProgramW6432", "LOCALAPPDATA"]
            .iter()
            .filter_map(std::env::var_os)
            .flat_map(|d| [PathBuf::from(&d).join("Git").join("bin").join("bash.exe"), PathBuf::from(&d).join("Programs").join("Git").join("bin").join("bash.exe")])
            .find(|p| p.is_file());
        add("Git Bash", git_bash, &["--login", "-i"]);
    } else {
        if let Some(sh) = std::env::var_os("SHELL").map(PathBuf::from).filter(|p| p.is_file()) {
            let name = sh.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| "shell".into());
            add(&name, Some(sh), &[]);
        }
        for name in ["bash", "zsh", "fish", "sh"] {
            add(name, find_in_path(name), &[]);
        }
    }
    out
}

fn shell_command(profile: Option<&Profile>) -> CommandBuilder {
    match profile {
        Some(p) => {
            let mut c = CommandBuilder::new(&p.program);
            for a in &p.args {
                c.arg(a);
            }
            c
        }
        None => CommandBuilder::new_default_prog(),
    }
}

/// Couleurs du terminal (16 couleurs ANSI, puis cube 256 et RVB).
struct Palette {
    bg: Color,
    fg: Color,
    /// Couleur du curseur (sinon l'accent).
    cursor: Option<Color>,
    ansi: [Color; 16],
}

impl Palette {
    /// Couleurs du thème (`--terminal-*`, ui/themes/) ; celles qu'il ne
    /// donne pas restent par défaut.
    fn styled(dark: bool, w: &impl WidgetExt) -> Self {
        let mut p = Self::new(dark);
        if let Some(c) = w.style_color("--terminal-background") {
            p.bg = c;
        }
        if let Some(c) = w.style_color("--terminal-text") {
            p.fg = c;
        }
        p.cursor = w.style_color("--terminal-cursor");
        for (i, slot) in p.ansi.iter_mut().enumerate() {
            if let Some(c) = w.style_color(&format!("--terminal-ansi-{i}")) {
                *slot = c;
            }
        }
        p
    }

    fn new(dark: bool) -> Self {
        let hex = |s: &str| Color::hex(s);
        if dark {
            Self {
                bg: hex("#1e1f22"),
                fg: hex("#d4d4d4"),
                cursor: None,
                ansi: [
                    hex("#3b3b3b"), hex("#f0645d"), hex("#5fc15f"), hex("#e5c07b"), hex("#5c9ded"), hex("#c678dd"), hex("#4cc2c2"), hex("#d4d4d4"),
                    hex("#7a7a7a"), hex("#ff7b72"), hex("#7ee787"), hex("#f2d58b"), hex("#79b8ff"), hex("#d2a8ff"), hex("#76e3ea"), hex("#ffffff"),
                ],
            }
        } else {
            Self {
                bg: hex("#ffffff"),
                fg: hex("#1f2328"),
                cursor: None,
                ansi: [
                    hex("#1f2328"), hex("#c4302b"), hex("#1a7f37"), hex("#9a6700"), hex("#0a5bd6"), hex("#8250df"), hex("#1b7c83"), hex("#6e7781"),
                    hex("#57606a"), hex("#e5534b"), hex("#2da44e"), hex("#bf8700"), hex("#218bff"), hex("#a475f9"), hex("#3192aa"), hex("#8c959f"),
                ],
            }
        }
    }

    fn color(&self, c: vt100::Color, fg: bool, bold: bool) -> Color {
        match c {
            vt100::Color::Default => {
                if fg {
                    self.fg
                } else {
                    self.bg
                }
            }
            vt100::Color::Idx(i) if i < 8 && bold && fg => self.ansi[i as usize + 8],
            vt100::Color::Idx(i) if i < 16 => self.ansi[i as usize],
            vt100::Color::Idx(i) if i < 232 => {
                let i = i - 16;
                let level = |v: u8| if v == 0 { 0 } else { 55 + v * 40 };
                Color::rgb(level(i / 36), level((i / 6) % 6), level(i % 6))
            }
            vt100::Color::Idx(i) => {
                let g = 8 + (i - 232) * 10;
                Color::rgb(g, g, g)
            }
            vt100::Color::Rgb(r, g, b) => Color::rgb(r, g, b),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn palette_maps_indexed_and_rgb_colors() {
        let p = Palette::new(false);
        assert_eq!(p.color(vt100::Color::Default, true, false), p.fg);
        assert_eq!(p.color(vt100::Color::Idx(1), true, true), p.ansi[9]);
        assert_eq!(p.color(vt100::Color::Idx(16), true, false), Color::rgb(0, 0, 0));
        assert_eq!(p.color(vt100::Color::Idx(231), true, false), Color::rgb(255, 255, 255));
        assert_eq!(p.color(vt100::Color::Rgb(1, 2, 3), false, false), Color::rgb(1, 2, 3));
    }
}
