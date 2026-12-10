#include <thread>

#include "europa/process/process.hpp"

namespace eu::process {

Expected<Output> run(const Spec& spec, std::string_view input) {
    auto child = Child::spawn(spec);
    if (!child) return std::unexpected(child.error());
    Child& c = **child;
    Output result;
    // stderr est lu en parallele : un enfant bavard sur les deux flux ne doit
    // pas se bloquer sur un tube plein.
    std::thread err_reader([&] {
        char buf[4096];
        while (const auto n = c.read_stderr(buf, sizeof buf)) result.err.append(buf, n);
    });
    // stdin aussi : l'enfant peut ecrire avant d'avoir tout lu.
    std::thread in_writer([&] {
        if (!input.empty()) (void)c.write(input);
        c.close_stdin();
    });
    char buf[8192];
    while (const auto n = c.read_stdout(buf, sizeof buf)) result.out.append(buf, n);
    in_writer.join();
    err_reader.join();
    result.exit_code = c.wait();
    return result;
}

}  // namespace eu::process
