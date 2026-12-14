//! Aides à l'écriture : documentation au survol (avec les erreurs sous le
//! pointeur) et Ctrl+Espace, laissé aux Mods (raccourci `ctrl+space` de
//! leurs commandes : menu « Générer » du Mod Java, par exemple).

use std::path::Path;
use std::rc::Rc;

use serde_json::{json, Value};

use super::Workbench;
use crate::core_ffi::Pos;
use crate::lsp;

impl Workbench {
    pub(super) fn wire_hover(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.editors.hover_requested.connect(move |(p, pos)| {
            if let Some(me) = me.upgrade() {
                me.hover_at(p, *pos);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.generate_requested.connect(move |p| {
            if let Some(me) = me.upgrade() {
                if !me.run_editor_key("Primary+Space", p) {
                    me.status.set_message("Ctrl+Espace : aucune commande d'un Mod pour ce fichier.");
                }
            }
        });
        let me = Rc::downgrade(self);
        self.editors.choices_checked.connect(move |(p, picked)| {
            if let Some(me) = me.upgrade() {
                me.on_prompt_checked(p, picked);
            }
        });
    }

    // ── Survol ──

    /// Erreurs sous le pointeur puis documentation du serveur de langage.
    fn hover_at(&self, path: &Path, pos: Pos) {
        let Some(e) = self.editors.editor_for(path) else { return };
        let line = e.line_text(pos.line).unwrap_or_default();
        let ch = lsp::byte_to_utf16(&line, pos.column) as u64;
        let at = |d: &Value, p: &str| (d.pointer(&format!("{p}/line")).and_then(Value::as_u64).unwrap_or(0), d.pointer(&format!("{p}/character")).and_then(Value::as_u64).unwrap_or(0));
        let here = (pos.line as u64, ch);
        let problems: Vec<String> = self
            .raw_diagnostics_at(path, pos.line, pos.line)
            .iter()
            .filter(|d| at(d, "/range/start") <= here && here <= at(d, "/range/end"))
            .filter_map(|d| d.get("message").and_then(Value::as_str).map(|m| format!("⚠ {}", m.lines().next().unwrap_or_default())))
            .collect();
        let params = json!({"position": lsp::from_pos(pos, &line)});
        let p = path.to_path_buf();
        self.lsp_request(path, "textDocument/hover", params, move |wb, r| {
            let doc = r.ok().map(|v| lsp::hover_text(&v)).unwrap_or_default();
            let mut text = problems.join("\n");
            if !doc.trim().is_empty() {
                if !text.is_empty() {
                    text.push_str("\n\n");
                }
                text.push_str(doc.trim());
            }
            if let (false, Some(e)) = (text.is_empty(), wb.editors.editor_for(&p)) {
                e.show_hover(pos, &text);
            }
        });
    }
}
