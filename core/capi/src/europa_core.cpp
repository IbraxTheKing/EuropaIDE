#include "europa_core.h"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <string>

#include "europa/base/path.hpp"
#include "europa/events/event_bus.hpp"
#include "europa/mods/host.hpp"
#include "europa/mods/when.hpp"
#include "europa/text/text_buffer.hpp"

struct europa_text_buffer {
    eu::text::TextBuffer buffer;
};

struct europa_mod_host {
    std::unique_ptr<eu::mods::Host> host;
};

namespace {

struct SelfTestEvent {
    static constexpr std::string_view kName = "core.selftest";
    int value = 0;
};

eu::text::Position pos(europa_text_pos p) {
    return {static_cast<std::size_t>(p.line), static_cast<std::size_t>(p.column)};
}

europa_text_pos cpos(eu::text::Position p) { return {p.line, p.column}; }

// Copie allouee avec malloc (liberee par europa_text_string_free).
char* dup(const std::string& s, size_t* len) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (!out) {
        if (len) *len = 0;
        return nullptr;
    }
    std::memcpy(out, s.data(), s.size());
    out[s.size()] = '\0';
    if (len) *len = s.size();
    return out;
}

}  // namespace

extern "C" {

uint32_t europa_core_abi_version(void) { return EUROPA_CORE_ABI_VERSION; }

const char* europa_core_version(void) { return EUROPA_VERSION_STRING; }

int32_t europa_core_selftest(void) {
    // Aucune exception ne doit traverser la frontiere C.
    try {
        eu::events::EventBus bus;
        int received = 0;
        auto sub = bus.subscribe<SelfTestEvent>([&](const SelfTestEvent& e) { received = e.value; },
                                                eu::events::Delivery::Sync);
        bus.publish(SelfTestEvent{42});
        return received == 42 ? 0 : 1;
    } catch (...) {
        return 2;
    }
}

europa_text_buffer* europa_text_new(const char* utf8, size_t len) {
    try {
        return new europa_text_buffer{eu::text::TextBuffer(std::string_view(utf8 ? utf8 : "", utf8 ? len : 0))};
    } catch (...) {
        return nullptr;
    }
}

void europa_text_free(europa_text_buffer* buffer) { delete buffer; }

uint64_t europa_text_line_count(const europa_text_buffer* buffer) { return buffer->buffer.line_count(); }

const char* europa_text_line(const europa_text_buffer* buffer, uint64_t line, size_t* len) {
    const auto l = buffer->buffer.line(static_cast<std::size_t>(line));
    if (len) *len = l.size();
    return l.data() ? l.data() : "";
}

char* europa_text_contents(const europa_text_buffer* buffer, size_t* len) {
    try {
        return dup(buffer->buffer.text(), len);
    } catch (...) {
        return dup({}, len);
    }
}

char* europa_text_range(const europa_text_buffer* buffer, europa_text_pos from, europa_text_pos to, size_t* len) {
    try {
        return dup(buffer->buffer.text(pos(from), pos(to)), len);
    } catch (...) {
        return dup({}, len);
    }
}

void europa_text_string_free(char* s) { std::free(s); }

int32_t europa_text_line_ending(const europa_text_buffer* buffer) {
    return buffer->buffer.line_ending() == eu::text::LineEnding::CrLf ? EUROPA_TEXT_EOL_CRLF : EUROPA_TEXT_EOL_LF;
}

void europa_text_set_line_ending(europa_text_buffer* buffer, int32_t eol) {
    buffer->buffer.set_line_ending(eol == EUROPA_TEXT_EOL_CRLF ? eu::text::LineEnding::CrLf : eu::text::LineEnding::Lf);
}

europa_text_pos europa_text_replace(europa_text_buffer* buffer, europa_text_pos from, europa_text_pos to,
                                    const char* text, size_t len) {
    try {
        return cpos(buffer->buffer.replace(pos(from), pos(to), std::string_view(text ? text : "", text ? len : 0)));
    } catch (...) {
        return from;
    }
}

void europa_text_undo_boundary(europa_text_buffer* buffer) { buffer->buffer.undo_boundary(); }

int32_t europa_text_undo(europa_text_buffer* buffer, europa_text_pos* cursor) {
    try {
        eu::text::Position c;
        if (!buffer->buffer.undo(&c)) return 0;
        if (cursor) *cursor = cpos(c);
        return 1;
    } catch (...) {
        return 0;
    }
}

int32_t europa_text_redo(europa_text_buffer* buffer, europa_text_pos* cursor) {
    try {
        eu::text::Position c;
        if (!buffer->buffer.redo(&c)) return 0;
        if (cursor) *cursor = cpos(c);
        return 1;
    } catch (...) {
        return 0;
    }
}

uint64_t europa_text_version(const europa_text_buffer* buffer) { return buffer->buffer.version(); }

void europa_text_mark_saved(europa_text_buffer* buffer) { buffer->buffer.mark_saved(); }

int32_t europa_text_modified(const europa_text_buffer* buffer) { return buffer->buffer.modified() ? 1 : 0; }

// ── Hote des Mods ──

europa_mod_host* europa_mods_new(const char* config_json) {
    try {
        const auto j = eu::Json::parse(config_json ? config_json : "{}");
        eu::mods::HostConfig c;
        for (const auto& d : j.value("modDirs", eu::Json::array())) c.mod_dirs.push_back(eu::path_from_utf8(d.get<std::string>()));
        c.workspace = eu::path_from_utf8(j.value("workspace", std::string()));
        for (const auto& f : j.value("folders", eu::Json::array())) c.folders.push_back(eu::path_from_utf8(f.get<std::string>()));
        for (const auto& d : j.value("disabled", eu::Json::array())) c.disabled.push_back(d.get<std::string>());
        c.settings = j.value("settings", eu::Json::object());
        if (auto f = j.find("settingsFiles"); f != j.end() && f->is_object()) {
            c.user_settings_file = eu::path_from_utf8(f->value("user", std::string()));
            c.workspace_settings_file = eu::path_from_utf8(f->value("workspace", std::string()));
        }
        c.core_version = j.value("coreVersion", std::string(EUROPA_VERSION_STRING));
        return new europa_mod_host{std::make_unique<eu::mods::Host>(std::move(c))};
    } catch (...) {
        return nullptr;
    }
}

void europa_mods_free(europa_mod_host* host) { delete host; }

void europa_mods_start(europa_mod_host* host) {
    try {
        host->host->start();
    } catch (...) {
    }
}

void europa_mods_post(europa_mod_host* host, const char* message_json) {
    try {
        auto j = eu::Json::parse(message_json ? message_json : "", nullptr, false);
        if (!j.is_discarded()) host->host->post(std::move(j));
    } catch (...) {
    }
}

char* europa_mods_poll(europa_mod_host* host) {
    try {
        auto e = host->host->poll();
        if (!e) return nullptr;
        return dup(e->dump(-1, ' ', false, eu::Json::error_handler_t::replace), nullptr);
    } catch (...) {
        return nullptr;
    }
}

char* europa_mods_list(europa_mod_host* host) {
    try {
        return dup(host->host->list().dump(-1, ' ', false, eu::Json::error_handler_t::replace), nullptr);
    } catch (...) {
        return dup("[]", nullptr);
    }
}

int32_t europa_when_evaluate(const char* clause, const char* context_json) {
    try {
        const std::string_view c = clause ? clause : "";
        if (!eu::mods::check_when(c).empty()) return -1;
        const auto ctx = eu::Json::parse(context_json ? context_json : "{}", nullptr, false);
        return eu::mods::evaluate_when(c, ctx.is_object() ? ctx : eu::Json::object()) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

void europa_string_free(char* s) { std::free(s); }

}  // extern "C"
