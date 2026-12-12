//! Fonctions d'un fichier source et commentaires de documentation, pour
//! l'assistant d'IA (« Commenter la fonction », « Commenter le fichier »).
//!
//! Le repérage est volontairement simple et sans serveur de langage : il
//! marche pour les langages à accolades (Java, Kotlin, C, C++, C#, Rust,
//! JavaScript, TypeScript, Go, PHP, Swift…) et pour Python (indentation).
//! Le modèle ne fait que rédiger le texte ; l'insertion se fait ici, sans
//! jamais toucher au code.

/// Fonction repérée dans un fichier (lignes à partir de 0).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FnSpan {
    pub name: String,
    /// Première ligne de la déclaration (annotations et décorateurs compris).
    pub start: usize,
    /// Ligne de la signature (nom et parenthèse ouvrante).
    pub decl: usize,
    /// Ligne qui ouvre le corps (`{`, ou `:` en Python).
    pub header_end: usize,
    /// Dernière ligne du corps.
    pub end: usize,
    /// Indentation de la déclaration.
    pub indent: String,
    /// Une documentation précède déjà la fonction (ou ouvre son corps en Python).
    pub documented: bool,
}

const CONTROL: &[&str] = &[
    "if", "else", "for", "foreach", "while", "switch", "catch", "return", "do", "try", "new", "throw", "case", "when", "match", "loop",
    "using", "lock", "synchronized", "class", "struct", "interface", "enum", "impl", "namespace", "object", "record", "trait", "module",
    "await", "yield", "assert", "print", "println", "sizeof", "typeof", "with", "elif", "except", "import", "package", "include",
    "define", "static_assert", "super", "this", "delete", "goto", "defer", "go", "select",
];

fn is_python(language: &str) -> bool {
    language == "python"
}

fn indent_of(line: &str) -> &str {
    &line[..line.len() - line.trim_start().len()]
}

fn is_ident(c: char) -> bool {
    c.is_alphanumeric() || c == '_' || c == '$'
}

/// Partie de la ligne hors commentaire `//` (approximatif : hors chaînes).
fn code_part(line: &str) -> &str {
    let mut in_str: Option<char> = None;
    let mut prev = ' ';
    for (i, c) in line.char_indices() {
        match in_str {
            Some(q) if c == q && prev != '\\' => in_str = None,
            Some(_) => {}
            None if c == '"' || c == '\'' || c == '`' => in_str = Some(c),
            None if c == '/' && prev == '/' => return &line[..i - 1],
            None => {}
        }
        prev = if prev == '\\' && c == '\\' { ' ' } else { c };
    }
    line
}

/// Nom de la fonction déclarée sur cette ligne, s'il y en a une.
fn declared_name(line: &str) -> Option<String> {
    let t = code_part(line).trim();
    if t.is_empty() || t.starts_with(['}', ')', '.', '@', '#', '*', '/', '"', '\'', '[', '<', '-', '+', '=', '&', '|', '?', ':', ',']) {
        return None;
    }
    let first: String = t.chars().take_while(|&c| is_ident(c)).collect();
    if CONTROL.contains(&first.as_str()) {
        return None;
    }
    if t.ends_with(';') || t.ends_with(',') {
        return None;
    }
    let paren = t.find('(')?;
    let before = t[..paren].trim_end();
    // `x = foo(` est un appel ; `const f = (a) =>` ou `= function(` une fonction.
    if let Some(eq) = before.find('=') {
        let after_eq = t[eq + 1..].trim_start();
        let arrow = t.contains("=>");
        let is_fn = after_eq.starts_with("function") || after_eq.starts_with("async") || (arrow && after_eq.starts_with('('));
        if !is_fn || before[..eq].contains(['(', '.', '[']) {
            return None;
        }
        let lhs = before[..eq].trim_end().trim_end_matches(|c: char| c == ':' || c.is_whitespace());
        let name: String = lhs.chars().rev().take_while(|&c| is_ident(c)).collect::<Vec<_>>().into_iter().rev().collect();
        return (!name.is_empty()).then_some(name);
    }
    let name: String = before.chars().rev().take_while(|&c| is_ident(c)).collect::<Vec<_>>().into_iter().rev().collect();
    if name.is_empty() || name.chars().next().is_some_and(|c| c.is_ascii_digit()) || CONTROL.contains(&name.as_str()) {
        return None;
    }
    // Il faut quelque chose avant le nom (type, mot-clé, modificateur) :
    // sinon c'est un appel (`foo(x) {` n'existe guère hors des macros).
    let head = before[..before.len() - name.len()].trim();
    let keyword = ["fn", "fun", "func", "function", "def", "sub", "proc"].iter().any(|k| head.split_whitespace().any(|w| w == *k));
    if head.is_empty() && !keyword {
        // Constructeur C++/Java sans type de retour : `Foo(int x) {` au
        // niveau d'une classe ; accepté seulement s'il commence par une majuscule.
        if !name.chars().next().is_some_and(char::is_uppercase) {
            return None;
        }
    }
    if head.ends_with(['.', '!', '-', '>', '(']) && !head.ends_with("->") {
        return None;
    }
    Some(name)
}

/// Fin d'un bloc à accolades ouvert à partir de `(line, col)`.
fn block_end(lines: &[&str], from: usize) -> Option<(usize, usize)> {
    let mut depth = 0i32;
    let mut opened = false;
    let mut in_block_comment = false;
    for (l, text) in lines.iter().enumerate().skip(from) {
        let mut in_str: Option<char> = None;
        let mut prev = ' ';
        let chars: Vec<char> = text.chars().collect();
        let mut i = 0;
        while i < chars.len() {
            let c = chars[i];
            let next = chars.get(i + 1).copied().unwrap_or(' ');
            if in_block_comment {
                if c == '*' && next == '/' {
                    in_block_comment = false;
                    i += 1;
                }
            } else if let Some(q) = in_str {
                if c == q && prev != '\\' {
                    in_str = None;
                }
            } else if c == '/' && next == '/' {
                break;
            } else if c == '/' && next == '*' {
                in_block_comment = true;
                i += 1;
            } else if c == '"' || c == '`' || (c == '\'' && chars.get(i + 2) == Some(&'\'')) || (c == '\'' && next == '\\') {
                in_str = Some(c);
            } else if c == '{' {
                depth += 1;
                opened = true;
            } else if c == '}' {
                depth -= 1;
                if opened && depth == 0 {
                    return Some((l, i));
                }
            } else if c == ';' && !opened {
                return None;
            }
            prev = if prev == '\\' && c == '\\' { ' ' } else { c };
            i += 1;
        }
        if !opened && l > from + 8 {
            return None;
        }
    }
    None
}

/// Ligne qui ouvre le corps : la première `{` après la déclaration.
fn brace_line(lines: &[&str], from: usize) -> Option<usize> {
    for (l, text) in lines.iter().enumerate().skip(from).take(10) {
        let c = code_part(text);
        if c.contains('{') {
            return Some(l);
        }
        if c.trim_end().ends_with(';') {
            return None;
        }
    }
    None
}

/// Remonte au-dessus des annotations (`@Override`) et décorateurs.
fn first_line(lines: &[&str], decl: usize) -> usize {
    let mut s = decl;
    while s > 0 {
        let t = lines[s - 1].trim();
        if t.starts_with('@') || t.starts_with("#[") || (t.starts_with('[') && t.ends_with(']') && !t.contains('=')) {
            s -= 1;
        } else {
            break;
        }
    }
    s
}

fn doc_above(lines: &[&str], start: usize) -> bool {
    start > 0 && {
        let t = lines[start - 1].trim();
        t.ends_with("*/") || t.starts_with("///") || t.starts_with("//") || t.starts_with('#') && !t.starts_with("#[") || t.starts_with("--")
    }
}

/// Toutes les fonctions du fichier (méthodes comprises), dans l'ordre.
pub fn functions(text: &str, language: &str) -> Vec<FnSpan> {
    let lines: Vec<&str> = text.split('\n').map(|l| l.strip_suffix('\r').unwrap_or(l)).collect();
    if is_python(language) {
        return python_functions(&lines);
    }
    let mut out = Vec::new();
    let mut l = 0;
    while l < lines.len() {
        let Some(name) = declared_name(lines[l]) else {
            l += 1;
            continue;
        };
        let Some(open) = brace_line(&lines, l) else {
            l += 1;
            continue;
        };
        // La signature ne doit pas contenir de corps d'instruction
        // (`if (x) {` sur la ligne suivante, etc.).
        let Some((end, _)) = block_end(&lines, open) else {
            l += 1;
            continue;
        };
        let start = first_line(&lines, l);
        out.push(FnSpan {
            name,
            start,
            decl: l,
            header_end: open,
            end,
            indent: indent_of(lines[l]).to_string(),
            documented: doc_above(&lines, start),
        });
        // Les fonctions imbriquées (lambdas, fonctions locales) sont
        // ignorées : on reprend après le corps.
        l = end + 1;
    }
    // Méthodes d'une classe : le corps de la classe n'est pas une
    // fonction, donc ses méthodes sont trouvées au premier passage.
    out
}

fn python_functions(lines: &[&str]) -> Vec<FnSpan> {
    let mut out: Vec<FnSpan> = Vec::new();
    for (l, line) in lines.iter().enumerate() {
        let t = line.trim_start();
        let rest = t.strip_prefix("async ").unwrap_or(t);
        let Some(sig) = rest.strip_prefix("def ") else { continue };
        let name: String = sig.chars().take_while(|&c| is_ident(c)).collect();
        if name.is_empty() {
            continue;
        }
        let indent = indent_of(line).to_string();
        // Fonction imbriquée dans une autre : ignorée.
        if out.iter().any(|f| f.decl < l && l <= f.end && f.indent.len() < indent.len()) {
            continue;
        }
        let mut header_end = l;
        while header_end < lines.len() && !code_part(lines[header_end]).trim_end().ends_with(':') && header_end < l + 10 {
            header_end += 1;
        }
        if header_end >= lines.len() {
            continue;
        }
        let mut end = header_end;
        for (k, text) in lines.iter().enumerate().skip(header_end + 1) {
            if text.trim().is_empty() {
                continue;
            }
            if indent_of(text).len() <= indent.len() {
                break;
            }
            end = k;
        }
        let documented = lines
            .iter()
            .skip(header_end + 1)
            .find(|t| !t.trim().is_empty())
            .is_some_and(|t| t.trim_start().starts_with("\"\"\"") || t.trim_start().starts_with("'''"));
        out.push(FnSpan { name, start: first_line(lines, l), decl: l, header_end, end, indent, documented });
    }
    out
}

/// Fonction qui contient la ligne `line` (la plus intérieure).
pub fn function_at(text: &str, language: &str, line: usize) -> Option<FnSpan> {
    let mut all = functions(text, language);
    // Méthodes de classes Python ou fonctions à accolades : la plus courte
    // qui contient la ligne.
    all.retain(|f| f.start <= line && line <= f.end);
    all.into_iter().min_by_key(|f| f.end - f.start)
}

/// Code d'une fonction (lignes start..=end).
pub fn span_text(text: &str, f: &FnSpan) -> String {
    text.split('\n').skip(f.start).take(f.end + 1 - f.start).collect::<Vec<_>>().join("\n")
}

/// Commentaire de documentation à insérer, et la ligne où l'insérer (le
/// texte se termine par un saut de ligne ; il s'insère en colonne 0).
pub fn doc_insertion(text: &str, language: &str, f: &FnSpan) -> (usize, String) {
    if is_python(language) {
        let lines: Vec<&str> = text.split('\n').collect();
        let body_indent = lines
            .iter()
            .skip(f.header_end + 1)
            .find(|t| !t.trim().is_empty())
            .map(|t| indent_of(t).to_string())
            .filter(|i| i.len() > f.indent.len())
            .unwrap_or_else(|| format!("{}    ", f.indent));
        return (f.header_end + 1, body_indent);
    }
    (f.start, f.indent.clone())
}

fn split_tag(line: &str) -> Option<(&str, &str, &str)> {
    let t = line.trim();
    if let Some(rest) = t.strip_prefix("@param") {
        let rest = rest.trim_start();
        let name: String = rest.chars().take_while(|&c| is_ident(c)).collect();
        let desc = rest[name.len()..].trim_start_matches([' ', ':', '-', '—', '–']).trim();
        return Some(("param", &rest[..name.len()], desc));
    }
    for tag in ["@return", "@returns"] {
        if let Some(rest) = t.strip_prefix(tag) {
            return Some(("return", "", rest.trim_start_matches([' ', ':', '-', '—', '–', 's']).trim()));
        }
    }
    if let Some(rest) = t.strip_prefix("@throws").or_else(|| t.strip_prefix("@exception")) {
        return Some(("throws", "", rest.trim()));
    }
    None
}

/// Met le texte du modèle (« résumé », « @param x … ») dans la syntaxe de
/// documentation du langage, avec l'indentation `indent`.
pub fn format_doc(doc: &str, language: &str, indent: &str, file_header: bool) -> String {
    let lines: Vec<&str> = doc.lines().map(str::trim_end).collect();
    let mut out = String::new();
    let mut push = |s: &str| {
        out.push_str(indent);
        out.push_str(s);
        out.push('\n');
    };
    match language {
        "python" => {
            push("\"\"\"");
            for l in &lines {
                match split_tag(l) {
                    Some(("param", n, d)) => push(&format!(":param {n}: {d}")),
                    Some(("return", _, d)) => push(&format!(":return: {d}")),
                    Some((_, _, d)) => push(&format!(":raises: {d}")),
                    None => push(l),
                }
            }
            push("\"\"\"");
        }
        "rust" => {
            let p = if file_header { "//!" } else { "///" };
            for l in &lines {
                match split_tag(l) {
                    Some(("param", n, d)) => push(&format!("{p} * `{n}` : {d}")),
                    Some(("return", _, d)) => push(&format!("{p} Renvoie {d}")),
                    Some((_, _, d)) => push(&format!("{p} Erreur : {d}")),
                    None if l.is_empty() => push(p),
                    None => push(&format!("{p} {l}")),
                }
            }
        }
        "csharp" if !file_header => {
            let summary: Vec<&&str> = lines.iter().filter(|l| split_tag(l).is_none() && !l.is_empty()).collect();
            push("/// <summary>");
            for l in summary {
                push(&format!("/// {l}"));
            }
            push("/// </summary>");
            for l in &lines {
                match split_tag(l) {
                    Some(("param", n, d)) => push(&format!("/// <param name=\"{n}\">{d}</param>")),
                    Some(("return", _, d)) => push(&format!("/// <returns>{d}</returns>")),
                    Some((_, _, d)) => push(&format!("/// <exception>{d}</exception>")),
                    None => {}
                }
            }
        }
        "go" | "shellscript" | "yaml" | "toml" | "cmake" | "dockerfile" | "ruby" | "perl" | "r" => {
            let p = if language == "go" { "//" } else { "#" };
            for l in &lines {
                if l.is_empty() {
                    push(p);
                } else {
                    push(&format!("{p} {l}"));
                }
            }
        }
        _ => {
            push(if file_header { "/*" } else { "/**" });
            for l in &lines {
                if l.is_empty() {
                    push(" *");
                } else {
                    push(&format!(" * {l}"));
                }
            }
            push(" */");
        }
    }
    out
}

/// Ligne où mettre le commentaire d'en-tête d'un fichier : après le shebang
/// et l'encodage Python ; `None` si un commentaire ouvre déjà le fichier.
pub fn header_line(text: &str, language: &str) -> Option<usize> {
    let lines: Vec<&str> = text.split('\n').collect();
    let mut l = 0;
    while l < lines.len() && (lines[l].starts_with("#!") || (is_python(language) && lines[l].starts_with("# -*-"))) {
        l += 1;
    }
    let first = lines.iter().skip(l).find(|t| !t.trim().is_empty())?.trim_start();
    let commented = ["/*", "//", "#", "\"\"\"", "'''", "<!--", "--"].iter().any(|m| first.starts_with(m)) && !first.starts_with("#include") && !first.starts_with("#[") && !first.starts_with("#!");
    (!commented).then_some(l)
}

#[cfg(test)]
mod tests {
    use super::*;

    const JAVA: &str = "package a;\n\npublic class Calc {\n    private int total;\n\n    @Override\n    public int add(int a, int b) {\n        if (a > 0) {\n            return a + b;\n        }\n        return b;\n    }\n\n    /** Déjà documentée. */\n    void reset() { total = 0; }\n\n    abstract void x();\n}\n";

    #[test]
    fn finds_java_methods_with_annotations() {
        let f = functions(JAVA, "java");
        let names: Vec<&str> = f.iter().map(|f| f.name.as_str()).collect();
        assert_eq!(names, ["add", "reset"]);
        assert_eq!((f[0].start, f[0].decl, f[0].header_end, f[0].end), (5, 6, 6, 11));
        assert_eq!(f[0].indent, "    ");
        assert!(!f[0].documented);
        assert!(f[1].documented);
        assert_eq!(function_at(JAVA, "java", 8).unwrap().name, "add");
        assert_eq!(function_at(JAVA, "java", 3), None);
    }

    #[test]
    fn finds_rust_kotlin_js_and_cpp_functions() {
        let rs = "fn main() {\n    let x = foo(1);\n    if x {\n    }\n}\n\npub async fn foo(\n    a: u32,\n) -> u32 {\n    a\n}\n";
        let names: Vec<String> = functions(rs, "rust").into_iter().map(|f| f.name).collect();
        assert_eq!(names, ["main", "foo"]);
        let kt = "class A {\n    fun greet(name: String): String {\n        return \"Hi $name\"\n    }\n}\n";
        assert_eq!(functions(kt, "kotlin")[0].name, "greet");
        let js = "const add = (a, b) => {\n  return a + b;\n};\nfunction mul(a, b) {\n  return a * b; // }\n}\nfoo(1, 2);\n";
        let f = functions(js, "javascript");
        assert_eq!(f.iter().map(|f| f.name.as_str()).collect::<Vec<_>>(), ["add", "mul"]);
        assert_eq!(f[1].end, 5);
        let cpp = "#include <x>\nint Calc::add(int a, int b) const\n{\n    return a + b;\n}\nint proto(int);\n";
        let f = functions(cpp, "cpp");
        assert_eq!(f.len(), 1);
        assert_eq!((f[0].name.as_str(), f[0].header_end, f[0].end), ("add", 2, 4));
    }

    #[test]
    fn finds_python_functions_and_docstrings() {
        let py = "import os\n\n@cache\ndef add(a,\n        b):\n    return a + b\n\nclass A:\n    def m(self):\n        \"\"\"Doc.\"\"\"\n        def inner():\n            pass\n        return 1\n";
        let f = functions(py, "python");
        assert_eq!(f.iter().map(|f| f.name.as_str()).collect::<Vec<_>>(), ["add", "m"]);
        assert_eq!((f[0].start, f[0].decl, f[0].header_end, f[0].end), (2, 3, 4, 5));
        assert!(f[1].documented);
        assert_eq!(function_at(py, "python", 11).unwrap().name, "m");
        let (at, indent) = doc_insertion(py, "python", &f[0]);
        assert_eq!((at, indent.as_str()), (5, "    "));
    }

    #[test]
    fn formats_docs_per_language() {
        let doc = "Additionne deux entiers.\n@param a premier terme\n@param b: second terme\n@return la somme";
        assert_eq!(
            format_doc(doc, "java", "    ", false),
            "    /**\n     * Additionne deux entiers.\n     * @param a premier terme\n     * @param b: second terme\n     * @return la somme\n     */\n"
        );
        assert_eq!(
            format_doc(doc, "python", "    ", false),
            "    \"\"\"\n    Additionne deux entiers.\n    :param a: premier terme\n    :param b: second terme\n    :return: la somme\n    \"\"\"\n"
        );
        assert_eq!(format_doc(doc, "rust", "", false), "/// Additionne deux entiers.\n/// * `a` : premier terme\n/// * `b` : second terme\n/// Renvoie la somme\n");
        assert!(format_doc(doc, "csharp", "", false).contains("/// <param name=\"a\">premier terme</param>"));
        assert_eq!(format_doc("Rôle.", "cpp", "", true), "/*\n * Rôle.\n */\n");
    }

    #[test]
    fn header_goes_after_shebang_unless_already_commented() {
        assert_eq!(header_line("#!/usr/bin/env python\nimport os\n", "python"), Some(1));
        assert_eq!(header_line("// Licence MIT\nint x;\n", "cpp"), None);
        assert_eq!(header_line("#include <x>\n", "cpp"), Some(0));
        assert_eq!(header_line("\"\"\"Module.\"\"\"\n", "python"), None);
    }
}
