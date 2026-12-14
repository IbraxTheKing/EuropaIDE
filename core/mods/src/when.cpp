#include "europa/mods/when.hpp"

#include <cctype>
#include <regex>
#include <stdexcept>
#include <vector>

namespace eu::mods {

namespace {

struct Token {
    enum class Kind { Word, String, Number, Regex, Op, End } kind;
    std::string text;
    std::string flags;  // regex
};

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

bool word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-' || c == ':' || c == '/' || c == '$' ||
           static_cast<unsigned char>(c) >= 0x80;
}

std::vector<Token> lex(std::string_view s) {
    std::vector<Token> out;
    std::size_t i = 0;
    bool expect_operand = true;  // apres =~ : une /regex/
    while (i < s.size()) {
        const char c = s[i];
        if (c == ' ' || c == '\t' || c == '\n') {
            ++i;
            continue;
        }
        if (c == '\'' || c == '"') {
            const auto end = s.find(c, i + 1);
            if (end == std::string_view::npos) throw ParseError("chaine non terminee");
            out.push_back({Token::Kind::String, std::string(s.substr(i + 1, end - i - 1)), {}});
            i = end + 1;
            expect_operand = false;
            continue;
        }
        if (c == '/' && expect_operand && !out.empty() && out.back().kind == Token::Kind::Op && out.back().text == "=~") {
            std::string re;
            std::size_t j = i + 1;
            for (; j < s.size() && s[j] != '/'; ++j) {
                if (s[j] == '\\' && j + 1 < s.size()) re += s[j++];
                re += s[j];
            }
            if (j >= s.size()) throw ParseError("expression reguliere non terminee");
            std::string flags;
            for (++j; j < s.size() && std::isalpha(static_cast<unsigned char>(s[j])); ++j) flags += s[j];
            out.push_back({Token::Kind::Regex, re, flags});
            i = j;
            expect_operand = false;
            continue;
        }
        static constexpr std::string_view ops[] = {"&&", "||", "==", "!=", "<=", ">=", "=~", "!", "(", ")", "<", ">"};
        bool matched = false;
        for (auto op : ops) {
            if (s.substr(i, op.size()) == op) {
                out.push_back({Token::Kind::Op, std::string(op), {}});
                i += op.size();
                matched = true;
                expect_operand = op != ")";
                break;
            }
        }
        if (matched) continue;
        if (!word_char(c)) throw ParseError(std::string("caractere inattendu : ") + c);
        std::size_t j = i;
        while (j < s.size() && word_char(s[j])) ++j;
        std::string w(s.substr(i, j - i));
        const bool number = !w.empty() && (std::isdigit(static_cast<unsigned char>(w[0])) || (w[0] == '-' && w.size() > 1)) &&
                            w.find_first_not_of("0123456789.-") == std::string::npos;
        out.push_back({number ? Token::Kind::Number : Token::Kind::Word, std::move(w), {}});
        i = j;
        expect_operand = false;
    }
    out.push_back({Token::Kind::End, {}, {}});
    return out;
}

// Valeur d'un operande : cle du contexte ou litteral.
struct Value {
    Json json;  // null = absent
};

bool truthy(const Json& v) {
    if (v.is_null()) return false;
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number()) return v.get<double>() != 0.0;
    if (v.is_string()) return !v.get_ref<const std::string&>().empty();
    if (v.is_array() || v.is_object()) return !v.empty();
    return false;
}

std::string as_text(const Json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_null()) return {};
    return v.dump();
}

class Parser {
public:
    Parser(std::vector<Token> tokens, const Json* context) : t_(std::move(tokens)), ctx_(context) {}

    bool parse() {
        const bool v = parse_or();
        if (peek().kind != Token::Kind::End) throw ParseError("element en trop : " + peek().text);
        return v;
    }

private:
    const Token& peek() const { return t_[pos_]; }
    bool is_op(std::string_view op) const { return peek().kind == Token::Kind::Op && peek().text == op; }
    Token next() { return t_[pos_ < t_.size() - 1 ? pos_++ : pos_]; }

    bool parse_or() {
        bool v = parse_and();
        while (is_op("||")) {
            next();
            const bool r = parse_and();
            v = v || r;
        }
        return v;
    }

    bool parse_and() {
        bool v = parse_unary();
        while (is_op("&&")) {
            next();
            const bool r = parse_unary();
            v = v && r;
        }
        return v;
    }

    bool parse_unary() {
        if (is_op("!")) {
            next();
            return !parse_unary();
        }
        if (is_op("(")) {
            next();
            const bool v = parse_or();
            if (!is_op(")")) throw ParseError("parenthese fermante attendue");
            next();
            return v;
        }
        return parse_comparison();
    }

    Json lookup(const std::string& key) const {
        if (!ctx_ || !ctx_->is_object()) return nullptr;
        auto it = ctx_->find(key);
        return it == ctx_->end() ? Json() : *it;
    }

    // Operande gauche : cle (mot) ou litteral.
    Json operand(bool literal_words) {
        Token tok = next();
        switch (tok.kind) {
            case Token::Kind::String: return tok.text;
            case Token::Kind::Number: {
                try {
                    return std::stod(tok.text);
                } catch (...) {
                    return tok.text;
                }
            }
            case Token::Kind::Word:
                if (tok.text == "true") return true;
                if (tok.text == "false") return false;
                return literal_words ? Json(tok.text) : lookup(tok.text);
            default: throw ParseError("operande attendu" + (tok.text.empty() ? std::string() : " avant « " + tok.text + " »"));
        }
    }

    static bool equal(const Json& a, const Json& b) {
        if (a.is_number() && b.is_number()) return a.get<double>() == b.get<double>();
        if (a.is_boolean() || b.is_boolean()) return truthy(a) == truthy(b);
        if (a.is_null() || b.is_null()) return a.is_null() && b.is_null();
        return as_text(a) == as_text(b);
    }

    static double number(const Json& v) {
        if (v.is_number()) return v.get<double>();
        try {
            return std::stod(as_text(v));
        } catch (...) {
            return 0.0;
        }
    }

    bool parse_comparison() {
        const Json left = operand(false);
        if (peek().kind == Token::Kind::Op) {
            const std::string op = peek().text;
            if (op == "==" || op == "!=") {
                next();
                const Json right = operand(true);
                return equal(left, right) == (op == "==");
            }
            if (op == "<" || op == "<=" || op == ">" || op == ">=") {
                next();
                const double a = number(left), b = number(operand(true));
                return op == "<" ? a < b : op == "<=" ? a <= b : op == ">" ? a > b : a >= b;
            }
            if (op == "=~") {
                next();
                Token re = next();
                if (re.kind != Token::Kind::Regex) throw ParseError("/expression/ attendue apres =~");
                auto flags = std::regex::ECMAScript;
                if (re.flags.find('i') != std::string::npos) flags |= std::regex::icase;
                try {
                    return std::regex_search(as_text(left), std::regex(re.text, flags));
                } catch (const std::regex_error&) {
                    throw ParseError("expression reguliere invalide : " + re.text);
                }
            }
        }
        if (peek().kind == Token::Kind::Word && peek().text == "in") {
            next();
            Token key = next();
            if (key.kind != Token::Kind::Word) throw ParseError("cle attendue apres in");
            const Json container = lookup(key.text);
            const std::string needle = as_text(left);
            if (container.is_array()) {
                for (const auto& e : container) {
                    if (as_text(e) == needle) return true;
                }
                return false;
            }
            if (container.is_object()) return container.contains(needle);
            return false;
        }
        return truthy(left);
    }

    std::vector<Token> t_;
    std::size_t pos_ = 0;
    const Json* ctx_;
};

}  // namespace

bool evaluate_when(std::string_view clause, const Json& context) {
    if (clause.find_first_not_of(" \t\n") == std::string_view::npos) return true;
    try {
        return Parser(lex(clause), &context).parse();
    } catch (const ParseError&) {
        return false;
    }
}

std::string check_when(std::string_view clause) {
    if (clause.find_first_not_of(" \t\n") == std::string_view::npos) return {};
    try {
        (void)Parser(lex(clause), nullptr).parse();
        return {};
    } catch (const ParseError& e) {
        return e.what();
    }
}

}  // namespace eu::mods
