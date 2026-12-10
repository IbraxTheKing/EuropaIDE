//! Liaisons vers l'API C du Core (core/capi/include/europa_core.h).
//! Ecrites a la main tant qu'elles sont courtes ; bindgen prendra le relais
//! dans une crate europa-core-sys quand l'API grandira.

use std::ffi::{c_char, CStr};

pub const EXPECTED_ABI_VERSION: u32 = 2;

#[repr(C)]
struct RawBuffer {
    _private: [u8; 0],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct RawPos {
    line: u64,
    column: u64,
}

extern "C" {
    fn europa_core_abi_version() -> u32;
    fn europa_core_version() -> *const c_char;
    fn europa_core_selftest() -> i32;

    fn europa_text_new(utf8: *const c_char, len: usize) -> *mut RawBuffer;
    fn europa_text_free(b: *mut RawBuffer);
    fn europa_text_line_count(b: *const RawBuffer) -> u64;
    fn europa_text_line(b: *const RawBuffer, line: u64, len: *mut usize) -> *const c_char;
    fn europa_text_contents(b: *const RawBuffer, len: *mut usize) -> *mut c_char;
    fn europa_text_range(b: *const RawBuffer, from: RawPos, to: RawPos, len: *mut usize) -> *mut c_char;
    fn europa_text_string_free(s: *mut c_char);
    fn europa_text_line_ending(b: *const RawBuffer) -> i32;
    fn europa_text_replace(b: *mut RawBuffer, from: RawPos, to: RawPos, text: *const c_char, len: usize) -> RawPos;
    fn europa_text_undo_boundary(b: *mut RawBuffer);
    fn europa_text_undo(b: *mut RawBuffer, cursor: *mut RawPos) -> i32;
    fn europa_text_redo(b: *mut RawBuffer, cursor: *mut RawPos) -> i32;
    fn europa_text_version(b: *const RawBuffer) -> u64;
    fn europa_text_mark_saved(b: *mut RawBuffer);
    fn europa_text_modified(b: *const RawBuffer) -> i32;
}

pub fn abi_version() -> u32 {
    // SAFETY: fonction C sans argument ni etat partage.
    unsafe { europa_core_abi_version() }
}

pub fn version() -> String {
    // SAFETY: le Core renvoie une chaine statique terminee par zero.
    unsafe { CStr::from_ptr(europa_core_version()) }.to_string_lossy().into_owned()
}

pub fn selftest() -> i32 {
    // SAFETY: fonction C sans argument ; aucune exception ne traverse la frontiere.
    unsafe { europa_core_selftest() }
}

/// Position dans un [`TextBuffer`] : ligne et colonne en octets UTF-8.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug, Default, Hash)]
pub struct Pos {
    pub line: usize,
    pub column: usize,
}

impl Pos {
    pub const fn new(line: usize, column: usize) -> Self {
        Self { line, column }
    }
    fn raw(self) -> RawPos {
        RawPos { line: self.line as u64, column: self.column as u64 }
    }
    fn from_raw(p: RawPos) -> Self {
        Self { line: p.line as usize, column: p.column as usize }
    }
}

/// Fin de ligne d'un document.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum LineEnding {
    Lf,
    CrLf,
}

/// Tampon de texte du Core (`eu::text::TextBuffer`) : lignes, modifications,
/// annuler/rétablir et état enregistré.
pub struct TextBuffer {
    raw: *mut RawBuffer,
}

impl TextBuffer {
    pub fn new(text: &str) -> Self {
        // SAFETY: pointeur et longueur d'une chaine Rust valide.
        let raw = unsafe { europa_text_new(text.as_ptr().cast(), text.len()) };
        assert!(!raw.is_null(), "Core : mémoire épuisée");
        Self { raw }
    }

    pub fn line_count(&self) -> usize {
        // SAFETY: `raw` est valide pendant toute la vie de `self`.
        unsafe { europa_text_line_count(self.raw) as usize }
    }

    /// Ligne sans fin de ligne (vide hors du texte).
    pub fn line(&self, line: usize) -> &str {
        let mut len = 0usize;
        // SAFETY: le Core renvoie un pointeur vers `len` octets UTF-8 valides
        // jusqu'à la prochaine modification, qui exige `&mut self`.
        unsafe {
            let p = europa_text_line(self.raw, line as u64, &mut len);
            std::str::from_utf8_unchecked(std::slice::from_raw_parts(p.cast::<u8>(), len))
        }
    }

    fn take_string(p: *mut c_char, len: usize) -> String {
        if p.is_null() {
            return String::new();
        }
        // SAFETY: chaine allouee par le Core, `len` octets ; liberee ici.
        unsafe {
            let s = String::from_utf8_lossy(std::slice::from_raw_parts(p.cast::<u8>(), len)).into_owned();
            europa_text_string_free(p);
            s
        }
    }

    /// Texte complet, avec les fins de ligne du document.
    pub fn contents(&self) -> String {
        let mut len = 0usize;
        // SAFETY: voir `take_string`.
        let p = unsafe { europa_text_contents(self.raw, &mut len) };
        Self::take_string(p, len)
    }

    /// Texte de `[from, to)`, avec les fins de ligne du document.
    pub fn range(&self, from: Pos, to: Pos) -> String {
        let mut len = 0usize;
        // SAFETY: voir `take_string`.
        let p = unsafe { europa_text_range(self.raw, from.raw(), to.raw(), &mut len) };
        Self::take_string(p, len)
    }

    pub fn line_ending(&self) -> LineEnding {
        // SAFETY: `raw` valide.
        if unsafe { europa_text_line_ending(self.raw) } == 1 {
            LineEnding::CrLf
        } else {
            LineEnding::Lf
        }
    }

    /// Remplace `[from, to)` par `text` ; renvoie la fin du texte inséré.
    pub fn replace(&mut self, from: Pos, to: Pos, text: &str) -> Pos {
        // SAFETY: `raw` valide, chaine Rust valide.
        Pos::from_raw(unsafe { europa_text_replace(self.raw, from.raw(), to.raw(), text.as_ptr().cast(), text.len()) })
    }

    pub fn undo_boundary(&mut self) {
        // SAFETY: `raw` valide.
        unsafe { europa_text_undo_boundary(self.raw) }
    }

    /// Annule le dernier pas ; renvoie la position du curseur à restaurer.
    pub fn undo(&mut self) -> Option<Pos> {
        let mut c = RawPos::default();
        // SAFETY: `raw` valide, `c` est une sortie.
        (unsafe { europa_text_undo(self.raw, &mut c) } == 1).then(|| Pos::from_raw(c))
    }

    pub fn redo(&mut self) -> Option<Pos> {
        let mut c = RawPos::default();
        // SAFETY: `raw` valide, `c` est une sortie.
        (unsafe { europa_text_redo(self.raw, &mut c) } == 1).then(|| Pos::from_raw(c))
    }

    /// Augmente à chaque modification.
    pub fn version(&self) -> u64 {
        // SAFETY: `raw` valide.
        unsafe { europa_text_version(self.raw) }
    }

    pub fn mark_saved(&mut self) {
        // SAFETY: `raw` valide.
        unsafe { europa_text_mark_saved(self.raw) }
    }

    pub fn modified(&self) -> bool {
        // SAFETY: `raw` valide.
        unsafe { europa_text_modified(self.raw) == 1 }
    }
}

impl Drop for TextBuffer {
    fn drop(&mut self) {
        // SAFETY: `raw` vient de `europa_text_new` et n'est libéré qu'ici.
        unsafe { europa_text_free(self.raw) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn text_buffer_round_trip() {
        let mut b = TextBuffer::new("un\r\ndeux");
        assert_eq!(b.line_count(), 2);
        assert_eq!(b.line(1), "deux");
        assert_eq!(b.line_ending(), LineEnding::CrLf);
        let end = b.replace(Pos::new(1, 0), Pos::new(1, 0), "é\n");
        assert_eq!(end, Pos::new(2, 0));
        assert_eq!(b.contents(), "un\r\né\r\ndeux");
        assert_eq!(b.range(Pos::new(0, 1), Pos::new(1, 2)), "n\r\né");
        assert!(b.modified());
        assert_eq!(b.undo(), Some(Pos::new(1, 0)));
        assert!(!b.modified());
    }
}
