// Processus enfants sous Windows : CreateProcessW.
//
// - Seuls les trois tubes de l'enfant lui sont transmis
//   (PROC_THREAD_ATTRIBUTE_HANDLE_LIST), jamais ceux d'un autre enfant lance
//   en meme temps depuis un autre thread.
// - Pas de fenetre de console (CREATE_NO_WINDOW) : git.exe, docker.exe…
// - Les enfants sont places dans un Job « kill on close » : ils meurent avec
//   l'IDE.
// - Les .cmd/.bat (npm, code…) passent par cmd.exe /d /s /c.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// Apres windows.h.
#include <psapi.h>

#include <algorithm>
#include <cwctype>
#include <mutex>
#include <string>
#include <vector>

#include "europa/base/path.hpp"
#include "europa/process/process.hpp"

namespace eu::process {

struct Child::Impl {
    HANDLE process = nullptr;
    DWORD pid = 0;
    HANDLE in = nullptr;
    HANDLE out = nullptr;
    HANDLE err = nullptr;
    std::mutex mutex;
    std::optional<int> status;
    HANDLE tree = nullptr;  // Job Object propre (Spec::kill_tree)
};

namespace {

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string last_error(const char* what) {
    const DWORD code = GetLastError();
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, reinterpret_cast<wchar_t*>(&msg), 0, nullptr);
    std::string text = std::string(what) + " (" + std::to_string(code) + ")";
    if (msg) {
        text += " : " + narrow(msg);
        LocalFree(msg);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    }
    return text;
}

// Regles de decoupage de CommandLineToArgvW / du CRT Microsoft.
void append_quoted(std::wstring& cmd, const std::wstring& arg) {
    if (!cmd.empty()) cmd += L' ';
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd += L'"';
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            cmd.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            cmd.append(backslashes * 2 + 1, L'\\');
            cmd += L'"';
        } else {
            cmd.append(backslashes, L'\\');
            cmd += *it;
        }
    }
    cmd += L'"';
}

HANDLE job_object() {
    static HANDLE job = [] {
        HANDLE j = CreateJobObjectW(nullptr, nullptr);
        if (j) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
            info.BasicLimitInformation.LimitFlags =
                JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
            SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof info);
        }
        return j;
    }();
    return job;
}

void close_handle(HANDLE& h) {
    if (h) {
        CloseHandle(h);
        h = nullptr;
    }
}

std::wstring lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

std::size_t read_handle(HANDLE h, char* buffer, std::size_t size) {
    if (!h) return 0;
    DWORD n = 0;
    const DWORD want = static_cast<DWORD>(std::min<std::size_t>(size, 1u << 20));
    if (!ReadFile(h, buffer, want, &n, nullptr)) return 0;  // ERROR_BROKEN_PIPE = fin
    return n;
}

}  // namespace

Child::Child(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Child::~Child() {
    if (!impl_) return;
    close_stdin();
    if (!try_wait()) {
        kill();
        wait();
    }
    close_handle(impl_->out);
    close_handle(impl_->err);
    close_handle(impl_->process);
    close_handle(impl_->tree);
}

Expected<std::unique_ptr<Child>> Child::spawn(const Spec& spec) {
    std::filesystem::path program = spec.program;
    if (!program.has_parent_path()) {
        auto found = find_executable(narrow(program.wstring()));
        if (!found) return std::unexpected(found.error());
        program = *found;
    }
    // Les chemins \\?\ (std::filesystem::canonical, Rust canonicalize) ne
    // tolerent pas les « / » : separateurs natifs partout.
    program.make_preferred();

    std::wstring cmd;
    append_quoted(cmd, program.wstring());
    for (const auto& a : spec.args) append_quoted(cmd, widen(a));
    std::wstring application = program.wstring();
    const auto ext = lower(program.extension().wstring());
    if (ext == L".cmd" || ext == L".bat") {
        wchar_t system_dir[MAX_PATH];
        GetSystemDirectoryW(system_dir, MAX_PATH);
        application = std::wstring(system_dir) + L"\\cmd.exe";
        cmd = L"cmd.exe /d /s /c \"" + cmd + L"\"";
    }

    // Bloc d'environnement : environnement courant + surcharges.
    std::vector<std::wstring> vars;
    if (wchar_t* block = GetEnvironmentStringsW()) {
        for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
            std::wstring entry(p);
            const auto eq = entry.find(L'=', 1);  // "=C:=C:\..." commence par '='
            const auto name = lower(entry.substr(0, eq));
            bool overridden = false;
            for (const auto& [k, v] : spec.env) overridden = overridden || lower(widen(k)) == name;
            if (!overridden) vars.push_back(std::move(entry));
        }
        FreeEnvironmentStringsW(block);
    }
    for (const auto& [k, v] : spec.env) vars.push_back(widen(k) + L"=" + widen(v));
    std::wstring env_block;
    for (const auto& v : vars) {
        env_block += v;
        env_block += L'\0';
    }
    env_block += L'\0';

    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr, err_r = nullptr, err_w = nullptr;
    auto cleanup = [&] {
        for (HANDLE* h : {&in_r, &in_w, &out_r, &out_w, &err_r, &err_w}) close_handle(*h);
    };
    if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0) ||
        !CreatePipe(&err_r, &err_w, &sa, 0)) {
        auto e = last_error("CreatePipe");
        cleanup();
        return make_error(ErrorCode::Io, e);
    }
    // Les extremites du parent ne sont pas heritees.
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<unsigned char> attr_storage(attr_size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data());
    HANDLE inherited[3] = {in_r, out_w, err_w};
    if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) ||
        !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr,
                                   nullptr)) {
        auto e = last_error("ProcThreadAttribute");
        cleanup();
        return make_error(ErrorCode::Io, e);
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in_r;
    si.StartupInfo.hStdOutput = out_w;
    si.StartupInfo.hStdError = err_w;
    si.lpAttributeList = attrs;

    PROCESS_INFORMATION pi{};
    const std::wstring cwd = std::filesystem::path(spec.cwd).make_preferred().wstring();
    const BOOL ok = CreateProcessW(application.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT |
                                       CREATE_SUSPENDED,
                                   env_block.data(), cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(attrs);
    close_handle(in_r);
    close_handle(out_w);
    close_handle(err_w);
    if (!ok) {
        const DWORD code = GetLastError();
        auto e = last_error("CreateProcess");
        cleanup();
        return make_error(code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? ErrorCode::NotFound
                                                                                      : ErrorCode::Io,
                          narrow(program.wstring()) + " : " + e);
    }
    if (HANDLE job = job_object()) AssignProcessToJobObject(job, pi.hProcess);
    // Job imbrique (Windows 8+) : les sous-processus y entrent aussi.
    HANDLE tree = nullptr;
    if (spec.kill_tree) {
        tree = CreateJobObjectW(nullptr, nullptr);
        if (tree && !AssignProcessToJobObject(tree, pi.hProcess)) close_handle(tree);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    auto impl = std::make_unique<Impl>();
    impl->process = pi.hProcess;
    impl->pid = pi.dwProcessId;
    impl->in = in_w;
    impl->out = out_r;
    impl->err = err_r;
    impl->tree = tree;
    return std::unique_ptr<Child>(new Child(std::move(impl)));
}

Expected<void> Child::write(std::string_view data) {
    while (!data.empty()) {
        if (!impl_->in) return make_error(ErrorCode::Io, "stdin ferme");
        DWORD n = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 20));
        if (!WriteFile(impl_->in, data.data(), want, &n, nullptr)) return make_error(ErrorCode::Io, last_error("WriteFile"));
        data.remove_prefix(n);
    }
    return {};
}

void Child::close_stdin() { close_handle(impl_->in); }

std::size_t Child::read_stdout(char* buffer, std::size_t size) { return read_handle(impl_->out, buffer, size); }

std::size_t Child::read_stderr(char* buffer, std::size_t size) { return read_handle(impl_->err, buffer, size); }

int Child::wait() {
    WaitForSingleObject(impl_->process, INFINITE);
    return *try_wait();
}

std::optional<int> Child::try_wait() {
    std::lock_guard lock(impl_->mutex);
    if (impl_->status) return impl_->status;
    if (WaitForSingleObject(impl_->process, 0) != WAIT_OBJECT_0) return std::nullopt;
    DWORD code = 0;
    GetExitCodeProcess(impl_->process, &code);
    impl_->status = static_cast<int>(code);
    return impl_->status;
}

void Child::kill() {
    std::lock_guard lock(impl_->mutex);
    if (impl_->status) return;
    if (impl_->tree) TerminateJobObject(impl_->tree, 137);
    TerminateProcess(impl_->process, 137);
}

long Child::pid() const noexcept { return static_cast<long>(impl_->pid); }

Expected<std::filesystem::path> find_executable(std::string_view name) {
    const std::filesystem::path p = std::filesystem::path(widen(name));
    std::vector<std::wstring> exts{L""};
    if (!p.has_extension()) {
        exts.clear();
        std::wstring pathext = L".COM;.EXE;.BAT;.CMD";
        if (auto v = get_env("PATHEXT")) pathext = widen(*v);
        std::size_t start = 0;
        while (start <= pathext.size()) {
            const auto semi = pathext.find(L';', start);
            auto e = pathext.substr(start, semi == std::wstring::npos ? std::wstring::npos : semi - start);
            if (!e.empty()) exts.push_back(lower(e));
            if (semi == std::wstring::npos) break;
            start = semi + 1;
        }
    }
    auto try_path = [&](const std::filesystem::path& base) -> std::optional<std::filesystem::path> {
        for (const auto& e : exts) {
            auto c = base;
            if (!e.empty()) c += e;
            std::error_code ec;
            if (std::filesystem::is_regular_file(c, ec)) return c;
        }
        return std::nullopt;
    };
    if (p.has_parent_path()) {
        if (auto c = try_path(p)) return *c;
        return make_error(ErrorCode::NotFound, std::string(name));
    }
    const std::wstring dirs = widen(get_env("PATH").value_or(""));
    std::size_t start = 0;
    while (start <= dirs.size()) {
        const auto semi = dirs.find(L';', start);
        auto dir = dirs.substr(start, semi == std::wstring::npos ? std::wstring::npos : semi - start);
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') dir = dir.substr(1, dir.size() - 2);
        if (!dir.empty()) {
            if (auto c = try_path(std::filesystem::path(dir) / p)) return *c;
        }
        if (semi == std::wstring::npos) break;
        start = semi + 1;
    }
    return make_error(ErrorCode::NotFound, std::string(name) + " introuvable dans le PATH");
}

std::optional<std::uint64_t> resident_bytes(long pid) {
    if (pid <= 0) return std::nullopt;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return std::nullopt;
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof counters;
    const BOOL ok = K32GetProcessMemoryInfo(h, &counters, sizeof counters);
    CloseHandle(h);
    if (!ok) return std::nullopt;
    return static_cast<std::uint64_t>(counters.WorkingSetSize);
}

std::optional<std::string> get_env(std::string_view name) {
    const std::wstring wname = widen(name);
    const DWORD n = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (n == 0) return std::nullopt;
    std::wstring value(n, L'\0');
    const DWORD m = GetEnvironmentVariableW(wname.c_str(), value.data(), n);
    value.resize(m);
    return narrow(value);
}

std::filesystem::path current_executable() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n < buf.size()) {
            buf.resize(n);
            return std::filesystem::path(buf);
        }
        buf.resize(buf.size() * 2);
    }
}

}  // namespace eu::process
