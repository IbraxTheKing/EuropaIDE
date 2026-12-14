// Processus enfants sous Linux et macOS : fork + execve.
//
// Tout ce que l'enfant utilise entre fork et execve (argv, envp, chemins) est
// prepare avant fork : seules des fonctions async-signal-safe y sont appelees.

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#if defined(__linux__)
#include <sys/prctl.h>
#endif
#if defined(__APPLE__)
#include <crt_externs.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#define environ (*_NSGetEnviron())
#else
extern char** environ;
#endif

#include "europa/process/process.hpp"

namespace eu::process {

struct Child::Impl {
    pid_t pid = -1;
    int in = -1;
    int out = -1;
    int err = -1;
    std::mutex wait_mutex;
    std::optional<int> status;
    bool group = false;  // enfant chef de son groupe de processus
};

namespace {

void close_fd(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

bool make_pipe(int fds[2]) {
    if (::pipe(fds) != 0) return false;
    ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    return true;
}

int decode_status(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

std::size_t read_fd(int fd, char* buffer, std::size_t size) {
    if (fd < 0) return 0;
    for (;;) {
        const ssize_t n = ::read(fd, buffer, size);
        if (n >= 0) return static_cast<std::size_t>(n);
        if (errno != EINTR) return 0;
    }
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
    close_fd(impl_->out);
    close_fd(impl_->err);
}

Expected<std::unique_ptr<Child>> Child::spawn(const Spec& spec) {
    // Ecrire dans le tube d'un enfant mort ne doit pas tuer l'IDE.
    static std::once_flag sigpipe;
    std::call_once(sigpipe, [] { ::signal(SIGPIPE, SIG_IGN); });

    std::filesystem::path program = spec.program;
    if (!program.has_parent_path()) {
        auto found = find_executable(program.native());
        if (!found) return std::unexpected(found.error());
        program = *found;
    }

    // argv et envp, prepares avant fork.
    std::vector<std::string> args_storage;
    args_storage.push_back(program.string());
    args_storage.insert(args_storage.end(), spec.args.begin(), spec.args.end());
    std::vector<char*> argv;
    for (auto& a : args_storage) argv.push_back(a.data());
    argv.push_back(nullptr);

    std::vector<std::string> env_storage;
    for (char** e = environ; e && *e; ++e) {
        std::string_view entry(*e);
        const auto eq = entry.find('=');
        const auto name = entry.substr(0, eq);
        bool overridden = false;
        for (const auto& [k, v] : spec.env) overridden = overridden || k == name;
        if (!overridden) env_storage.emplace_back(entry);
    }
    for (const auto& [k, v] : spec.env) env_storage.push_back(k + "=" + v);
    std::vector<char*> envp;
    for (auto& e : env_storage) envp.push_back(e.data());
    envp.push_back(nullptr);

    const std::string cwd = spec.cwd.string();
    const std::string path = program.string();

    int in[2], out[2], err[2], status_pipe[2];
    if (!make_pipe(in)) return make_error(ErrorCode::Io, "pipe");
    if (!make_pipe(out)) {
        ::close(in[0]), ::close(in[1]);
        return make_error(ErrorCode::Io, "pipe");
    }
    if (!make_pipe(err)) {
        ::close(in[0]), ::close(in[1]), ::close(out[0]), ::close(out[1]);
        return make_error(ErrorCode::Io, "pipe");
    }
    if (!make_pipe(status_pipe)) {
        for (int fd : {in[0], in[1], out[0], out[1], err[0], err[1]}) ::close(fd);
        return make_error(ErrorCode::Io, "pipe");
    }

#if defined(__linux__)
    const pid_t parent = ::getpid();
#endif
    const pid_t pid = ::fork();
    if (pid < 0) {
        for (int fd : {in[0], in[1], out[0], out[1], err[0], err[1], status_pipe[0], status_pipe[1]}) ::close(fd);
        return make_error(ErrorCode::Io, std::string("fork: ") + std::strerror(errno));
    }
    if (pid == 0) {
        // Enfant.
#if defined(__linux__)
        // L'enfant meurt avec l'IDE.
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (::getppid() != parent) ::_exit(127);
#endif
        ::signal(SIGPIPE, SIG_DFL);
        if (spec.kill_tree) ::setpgid(0, 0);
        ::dup2(in[0], 0);
        ::dup2(out[1], 1);
        ::dup2(err[1], 2);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            const int e = errno;
            [[maybe_unused]] auto n = ::write(status_pipe[1], &e, sizeof e);
            ::_exit(127);
        }
        ::execve(path.c_str(), argv.data(), envp.data());
        const int e = errno;
        [[maybe_unused]] auto n = ::write(status_pipe[1], &e, sizeof e);
        ::_exit(127);
    }

    // Parent.
    ::close(in[0]);
    ::close(out[1]);
    ::close(err[1]);
    ::close(status_pipe[1]);
    int child_errno = 0;
    const std::size_t n = read_fd(status_pipe[0], reinterpret_cast<char*>(&child_errno), sizeof child_errno);
    ::close(status_pipe[0]);
    if (n == sizeof child_errno) {
        int status = 0;
        ::waitpid(pid, &status, 0);
        ::close(in[1]), ::close(out[0]), ::close(err[0]);
        return make_error(child_errno == ENOENT ? ErrorCode::NotFound : ErrorCode::Io,
                          path + " : " + std::strerror(child_errno));
    }

    auto impl = std::make_unique<Impl>();
    impl->pid = pid;
    impl->group = spec.kill_tree;
    if (spec.kill_tree) ::setpgid(pid, pid);  // aussi cote parent : pas de course avec kill()
    impl->in = in[1];
    impl->out = out[0];
    impl->err = err[0];
    return std::unique_ptr<Child>(new Child(std::move(impl)));
}

Expected<void> Child::write(std::string_view data) {
    while (!data.empty()) {
        if (impl_->in < 0) return make_error(ErrorCode::Io, "stdin ferme");
        const ssize_t n = ::write(impl_->in, data.data(), data.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            return make_error(ErrorCode::Io, std::string("write: ") + std::strerror(errno));
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return {};
}

void Child::close_stdin() { close_fd(impl_->in); }

std::size_t Child::read_stdout(char* buffer, std::size_t size) { return read_fd(impl_->out, buffer, size); }

std::size_t Child::read_stderr(char* buffer, std::size_t size) { return read_fd(impl_->err, buffer, size); }

int Child::wait() {
    std::lock_guard lock(impl_->wait_mutex);
    if (impl_->status) return *impl_->status;
    int status = 0;
    while (::waitpid(impl_->pid, &status, 0) < 0) {
        if (errno != EINTR) {
            impl_->status = -1;
            return -1;
        }
    }
    impl_->status = decode_status(status);
    return *impl_->status;
}

std::optional<int> Child::try_wait() {
    std::lock_guard lock(impl_->wait_mutex);
    if (impl_->status) return impl_->status;
    int status = 0;
    const pid_t r = ::waitpid(impl_->pid, &status, WNOHANG);
    if (r == impl_->pid) {
        impl_->status = decode_status(status);
        return impl_->status;
    }
    if (r < 0 && errno != EINTR) {
        impl_->status = -1;
        return impl_->status;
    }
    return std::nullopt;
}

void Child::kill() {
    std::lock_guard lock(impl_->wait_mutex);
    if (impl_->status) return;
    if (impl_->group) ::kill(-impl_->pid, SIGKILL);
    ::kill(impl_->pid, SIGKILL);
}

long Child::pid() const noexcept { return impl_->pid; }

Expected<std::filesystem::path> find_executable(std::string_view name) {
    const std::filesystem::path p(name);
    if (p.has_parent_path()) {
        if (::access(p.c_str(), X_OK) == 0) return p;
        return make_error(ErrorCode::NotFound, std::string(name));
    }
    const char* path_env = std::getenv("PATH");
    std::string_view dirs = path_env ? path_env : "/usr/local/bin:/usr/bin:/bin";
    while (true) {
        const auto colon = dirs.find(':');
        const auto dir = dirs.substr(0, colon);
        if (!dir.empty()) {
            const auto candidate = std::filesystem::path(dir) / p;
            std::error_code ec;
            if (::access(candidate.c_str(), X_OK) == 0 && !std::filesystem::is_directory(candidate, ec)) {
                return candidate;
            }
        }
        if (colon == std::string_view::npos) break;
        dirs.remove_prefix(colon + 1);
    }
    return make_error(ErrorCode::NotFound, std::string(name) + " introuvable dans le PATH");
}

std::optional<std::uint64_t> resident_bytes(long pid) {
    if (pid <= 0) return std::nullopt;
#if defined(__linux__)
    std::ifstream statm("/proc/" + std::to_string(pid) + "/statm");
    std::uint64_t size = 0;
    std::uint64_t resident = 0;
    if (!(statm >> size >> resident)) return std::nullopt;
    const long page = sysconf(_SC_PAGESIZE);
    return resident * static_cast<std::uint64_t>(page > 0 ? page : 4096);
#elif defined(__APPLE__)
    proc_taskinfo info{};
    const int n = proc_pidinfo(static_cast<int>(pid), PROC_PIDTASKINFO, 0, &info, sizeof info);
    if (n != static_cast<int>(sizeof info)) return std::nullopt;
    return static_cast<std::uint64_t>(info.pti_resident_size);
#else
    return std::nullopt;
#endif
}

std::optional<std::string> get_env(std::string_view name) {
    const char* v = std::getenv(std::string(name).c_str());
    if (!v) return std::nullopt;
    return std::string(v);
}

std::filesystem::path current_executable() {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
    std::error_code ec;
    auto p = std::filesystem::canonical(buf.c_str(), ec);
    return ec ? std::filesystem::path(buf.c_str()) : p;
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
}

}  // namespace eu::process
