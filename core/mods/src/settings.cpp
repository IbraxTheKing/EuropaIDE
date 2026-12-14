#include "europa/mods/settings.hpp"

#include <regex>

namespace eu::mods {

namespace {

bool type_matches(std::string_view type, const Json& v) {
    if (type == "string") return v.is_string();
    if (type == "integer") return v.is_number_integer() || (v.is_number_float() && v.get<double>() == static_cast<double>(static_cast<long long>(v.get<double>())));
    if (type == "number") return v.is_number();
    if (type == "boolean") return v.is_boolean();
    if (type == "array") return v.is_array();
    if (type == "object") return v.is_object();
    if (type == "null") return v.is_null();
    return true;
}

std::string number_text(double d) {
    std::string s = std::to_string(d);
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s;
}

const Json* property(const Json& schema, std::string_view key) {
    if (!schema.is_object()) return nullptr;
    auto props = schema.find("properties");
    if (props == schema.end() || !props->is_object()) return nullptr;
    auto it = props->find(key);
    return it == props->end() ? nullptr : &*it;
}

}  // namespace

Json settings_defaults(const Json& schema) {
    Json out = Json::object();
    if (!schema.is_object()) return out;
    auto props = schema.find("properties");
    if (props == schema.end() || !props->is_object()) return out;
    for (const auto& [key, prop] : props->items()) {
        if (!prop.is_object()) continue;
        if (auto d = prop.find("default"); d != prop.end()) {
            out[key] = *d;
        } else if (prop.value("type", std::string()) == "object" && prop.contains("properties")) {
            Json nested = settings_defaults(prop);
            if (!nested.empty()) out[key] = std::move(nested);
        }
    }
    return out;
}

std::string validate_setting(const Json& schema, const Json& v) {
    if (!schema.is_object()) return {};
    if (auto t = schema.find("type"); t != schema.end()) {
        bool ok = false;
        std::string expected;
        if (t->is_string()) {
            ok = type_matches(t->get<std::string>(), v);
            expected = t->get<std::string>();
        } else if (t->is_array()) {
            for (const auto& one : *t) {
                if (!one.is_string()) continue;
                ok = ok || type_matches(one.get<std::string>(), v);
                expected += (expected.empty() ? "" : " ou ") + one.get<std::string>();
            }
        } else {
            ok = true;
        }
        if (!ok) return "type attendu : " + expected;
    }
    if (auto e = schema.find("enum"); e != schema.end() && e->is_array()) {
        bool found = false;
        for (const auto& x : *e) found = found || x == v;
        if (!found) return "valeur non autorisee (choix : " + e->dump() + ")";
    }
    if (auto c = schema.find("const"); c != schema.end() && *c != v) return "valeur attendue : " + c->dump();
    if (v.is_number()) {
        const double d = v.get<double>();
        auto num = [&](const char* k) -> const Json* {
            auto it = schema.find(k);
            return it != schema.end() && it->is_number() ? &*it : nullptr;
        };
        if (auto m = num("minimum"); m && d < m->get<double>()) return "doit etre >= " + number_text(m->get<double>());
        if (auto m = num("maximum"); m && d > m->get<double>()) return "doit etre <= " + number_text(m->get<double>());
        if (auto m = num("exclusiveMinimum"); m && d <= m->get<double>()) return "doit etre > " + number_text(m->get<double>());
        if (auto m = num("exclusiveMaximum"); m && d >= m->get<double>()) return "doit etre < " + number_text(m->get<double>());
    }
    if (v.is_string()) {
        const auto& s = v.get_ref<const std::string&>();
        if (auto m = schema.find("minLength"); m != schema.end() && m->is_number_unsigned() && s.size() < m->get<std::size_t>()) {
            return "au moins " + std::to_string(m->get<std::size_t>()) + " caracteres";
        }
        if (auto m = schema.find("maxLength"); m != schema.end() && m->is_number_unsigned() && s.size() > m->get<std::size_t>()) {
            return "au plus " + std::to_string(m->get<std::size_t>()) + " caracteres";
        }
        if (auto p = schema.find("pattern"); p != schema.end() && p->is_string()) {
            try {
                if (!std::regex_search(s, std::regex(p->get<std::string>(), std::regex::ECMAScript))) return "ne respecte pas le motif " + p->get<std::string>();
            } catch (const std::regex_error&) {
            }
        }
    }
    if (v.is_array()) {
        if (auto m = schema.find("minItems"); m != schema.end() && m->is_number_unsigned() && v.size() < m->get<std::size_t>()) {
            return "au moins " + std::to_string(m->get<std::size_t>()) + " elements";
        }
        if (auto m = schema.find("maxItems"); m != schema.end() && m->is_number_unsigned() && v.size() > m->get<std::size_t>()) {
            return "au plus " + std::to_string(m->get<std::size_t>()) + " elements";
        }
        if (auto items = schema.find("items"); items != schema.end() && items->is_object()) {
            for (std::size_t i = 0; i < v.size(); ++i) {
                auto err = validate_setting(*items, v[i]);
                if (!err.empty()) return "element " + std::to_string(i) + " : " + err;
            }
        }
    }
    if (v.is_object()) {
        if (auto req = schema.find("required"); req != schema.end() && req->is_array()) {
            for (const auto& r : *req) {
                if (r.is_string() && !v.contains(r.get<std::string>())) return "propriete requise : " + r.get<std::string>();
            }
        }
        if (auto props = schema.find("properties"); props != schema.end() && props->is_object()) {
            for (const auto& [k, sub] : v.items()) {
                if (auto p = props->find(k); p != props->end()) {
                    auto err = validate_setting(*p, sub);
                    if (!err.empty()) return k + " : " + err;
                }
            }
        }
    }
    return {};
}

bool setting_scope_allows(const Json& schema, std::string_view key, std::string_view target) {
    const Json* p = property(schema, key);
    if (!p || !p->is_object()) return true;
    const std::string scope = p->value("scope", std::string("any"));
    return scope == "any" || scope == target;
}

Json effective_settings(const Json& schema, const Json& user, const Json& workspace, std::vector<std::string>* warnings) {
    Json out = settings_defaults(schema);
    auto layer = [&](const Json& values, std::string_view target, std::string_view label) {
        if (!values.is_object()) return;
        for (const auto& [key, value] : values.items()) {
            const Json* p = property(schema, key);
            if (p) {
                if (!setting_scope_allows(schema, key, target)) {
                    if (warnings) warnings->push_back(key + " (" + std::string(label) + ") : ne peut pas etre defini ici");
                    continue;
                }
                auto err = validate_setting(*p, value);
                if (!err.empty()) {
                    if (warnings) warnings->push_back(key + " (" + std::string(label) + ") : " + err);
                    continue;
                }
            }
            out[key] = value;  // cles hors schema : gardees telles quelles
        }
    };
    layer(user, "user", "utilisateur");
    layer(workspace, "workspace", "projet");
    return out;
}

}  // namespace eu::mods
