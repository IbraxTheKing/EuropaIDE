//! Recherche et remplacement dans un document : options (casse, mot entier,
//! expression régulière), occurrences ligne par ligne et texte de
//! remplacement (`$1`… avec une expression régulière).
//!
//! Indépendant de l'éditeur : il lui donne les lignes, reçoit des plages en
//! octets.

use crate::core_ffi::Pos;

/// Au-delà, on arrête de compter (fichiers énormes, motif trop général).
pub const MAX_MATCHES: usize = 20_000;

/// Options de recherche (Alt+C, Alt+W, Alt+R).
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct FindOptions {
    pub case_sensitive: bool,
    pub whole_word: bool,
    pub regex: bool,
}

/// Motif compilé ; `Err` : expression régulière invalide (message).
pub fn compile(query: &str, o: FindOptions) -> Result<Option<regex::Regex>, String> {
    if query.is_empty() {
        return Ok(None);
    }
    let mut pattern = if o.regex { query.to_string() } else { regex::escape(query) };
    if o.whole_word {
        pattern = format!(r"\b(?:{pattern})\b");
    }
    regex::RegexBuilder::new(&pattern)
        .case_insensitive(!o.case_sensitive)
        .multi_line(true)
        .build()
        .map(Some)
        .map_err(|e| e.to_string().lines().last().unwrap_or("expression invalide").trim().to_string())
}

/// Occurrences non vides du motif, dans l'ordre du texte (au plus
/// [`MAX_MATCHES`]). `line(i)` donne la ligne `i` sans fin de ligne.
pub fn find_all<'a>(re: &regex::Regex, line_count: usize, line: impl Fn(usize) -> &'a str) -> Vec<(Pos, Pos)> {
    let mut out = Vec::new();
    for l in 0..line_count {
        for m in re.find_iter(line(l)) {
            if m.start() == m.end() {
                continue;
            }
            out.push((Pos::new(l, m.start()), Pos::new(l, m.end())));
            if out.len() >= MAX_MATCHES {
                return out;
            }
        }
    }
    out
}

/// Indice de la première occurrence qui commence à `at` ou après (la
/// première du document s'il n'y en a plus : on reboucle).
pub fn next_from(matches: &[(Pos, Pos)], at: Pos) -> Option<usize> {
    if matches.is_empty() {
        return None;
    }
    Some(matches.iter().position(|m| m.0 >= at).unwrap_or(0))
}

/// Indice de la dernière occurrence qui commence avant `at` (la dernière du
/// document sinon).
pub fn prev_from(matches: &[(Pos, Pos)], at: Pos) -> Option<usize> {
    if matches.is_empty() {
        return None;
    }
    Some(matches.iter().rposition(|m| m.0 < at).unwrap_or(matches.len() - 1))
}

/// Texte qui remplace `found` : tel quel, ou avec `$1`, `${nom}`… pour une
/// expression régulière.
pub fn replacement(re: &regex::Regex, o: FindOptions, found: &str, with: &str) -> String {
    if !o.regex {
        return with.to_string();
    }
    match re.captures(found) {
        Some(c) => {
            let mut s = String::new();
            c.expand(&unescape(with), &mut s);
            s
        }
        None => with.to_string(),
    }
}

/// `\n` et `\t` dans le texte de remplacement d'une expression régulière.
fn unescape(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    let mut it = s.chars();
    while let Some(c) = it.next() {
        if c != '\\' {
            out.push(c);
            continue;
        }
        match it.next() {
            Some('n') => out.push('\n'),
            Some('t') => out.push('\t'),
            Some('\\') => out.push('\\'),
            Some(o) => {
                out.push('\\');
                out.push(o);
            }
            None => out.push('\\'),
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn lines(s: &str) -> Vec<&str> {
        s.split('\n').collect()
    }

    #[test]
    fn options_change_what_matches() {
        let text = lines("Total total\ntotalement TOTAL");
        let all = |q: &str, o: FindOptions| {
            let re = compile(q, o).unwrap().unwrap();
            find_all(&re, text.len(), |i| text[i]).len()
        };
        assert_eq!(all("total", FindOptions::default()), 4);
        assert_eq!(all("total", FindOptions { case_sensitive: true, ..Default::default() }), 2);
        assert_eq!(all("total", FindOptions { whole_word: true, ..Default::default() }), 3);
        assert_eq!(all("t[a-z]+l\\b", FindOptions { regex: true, case_sensitive: true, ..Default::default() }), 2, "« tal » dans Total, « total »");
        // Les caractères spéciaux sont littéraux sans expression régulière.
        let re = compile("a.b", FindOptions::default()).unwrap().unwrap();
        assert!(re.is_match("a.b") && !re.is_match("axb"));
        assert!(compile("(", FindOptions { regex: true, ..Default::default() }).is_err());
        assert!(compile("", FindOptions::default()).unwrap().is_none());
    }

    #[test]
    fn navigation_wraps_around() {
        let m = vec![(Pos::new(0, 2), Pos::new(0, 3)), (Pos::new(3, 0), Pos::new(3, 1))];
        assert_eq!(next_from(&m, Pos::new(0, 0)), Some(0));
        assert_eq!(next_from(&m, Pos::new(0, 3)), Some(1));
        assert_eq!(next_from(&m, Pos::new(4, 0)), Some(0));
        assert_eq!(prev_from(&m, Pos::new(3, 0)), Some(0));
        assert_eq!(prev_from(&m, Pos::new(0, 1)), Some(1));
        assert_eq!(next_from(&[], Pos::new(0, 0)), None);
    }

    #[test]
    fn regex_replacement_uses_groups() {
        let o = FindOptions { regex: true, ..Default::default() };
        let re = compile(r"(\w+)=(\w+)", o).unwrap().unwrap();
        assert_eq!(replacement(&re, o, "a=b", "$2=$1"), "b=a");
        assert_eq!(replacement(&re, o, "a=b", r"$1\n$2"), "a\nb");
        let plain = compile("a=b", FindOptions::default()).unwrap().unwrap();
        assert_eq!(replacement(&plain, FindOptions::default(), "a=b", "$1"), "$1");
    }
}
