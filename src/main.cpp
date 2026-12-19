#include "engine.h"

#include <iostream>
#include <iomanip>
#include <type_traits>
#include <iterator>
#include <optional>
#include <unistd.h>

namespace {
void print_result(const minimax::Result& result) {
    if (!result.message.empty()) {
        std::cout << result.message << '\n';
        return;
    }
    for (size_t i = 0; i < result.columns.size(); ++i)
        std::cout << (i ? " | " : "") << result.columns[i];
    std::cout << '\n';
    for (const auto& row : result.rows) {
        for (size_t i = 0; i < row.size(); ++i) {
            if (i) std::cout << " | ";
            std::visit([](const auto& value) {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, std::monostate>) std::cout << "NULL";
                else if constexpr (std::is_same_v<T, double>) std::cout << std::setprecision(15) << value;
                else std::cout << value;
            }, row[i]);
        }
        std::cout << '\n';
    }
    std::cout << "(" << result.rows.size() << " rows)\n";
}

void run(int argc, char** argv) {
    std::string directory = "data";
    std::optional<std::string> command;
    bool ast = false, plan = false, stats = false, optimize = true;
    size_t pages = 64;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--db" && i + 1 < argc) directory = argv[++i];
        else if (arg == "-c" && i + 1 < argc) command = argv[++i];
        else if (arg == "--ast") ast = true;
        else if (arg == "--plan") plan = true;
        else if (arg == "--stats") stats = true;
        else if (arg == "--no-opt") optimize = false;
        else if (arg == "--pages" && i + 1 < argc) {
            const std::string value = argv[++i];
            if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
                throw std::runtime_error("expected a positive number of pages");
            pages = std::stoull(value);
        } else if (arg == "--help") {
            std::cout << "minimaxdb [--db DIR] [--ast] [--plan] [--stats] [--pages N] [--no-opt] [-c SQL]\n"
                         "Without -c, read a SQL script from stdin or use the interactive prompt.\n";
            return;
        } else throw std::runtime_error("invalid option or missing argument: " + arg);
    }

    std::optional<minimax::Engine> engine;
    if (!ast) engine.emplace(directory, pages, optimize);
    auto submit = [&](const std::string& sql) {
        if (sql.find_first_not_of(" \t\r\n") == std::string::npos) return;
        if (ast) {
            minimax::print_ast(sql);
            return;
        }
        const auto before = engine->stats();
        const auto wal_before = engine->wal_bytes();
        for (const auto& result : engine->execute(sql)) {
            if (plan && !result.plan.empty()) std::cout << "Plan: " << result.plan << '\n';
            print_result(result);
        }
        if (stats) {
            const auto after = engine->stats();
            std::cout << "BufferPool hits=" << after.hits - before.hits
                      << " misses=" << after.misses - before.misses
                      << " evictions=" << after.evictions - before.evictions
                      << " wal_bytes=" << engine->wal_bytes() - wal_before << '\n';
        }
    };
    auto batch = [&](const std::string& sql) {
        submit(sql);
        if (engine && engine->in_transaction())
            throw std::runtime_error("unfinished transaction rolled back at end of input");
    };
    if (command) return batch(*command);
    if (!isatty(STDIN_FILENO)) {
        std::string script(std::istreambuf_iterator<char>(std::cin), {});
        if (std::cin.bad()) throw std::runtime_error("could not read SQL script");
        return batch(script);
    }

    std::cout << "MiniMaxDB | End SQL with ;   .clear to reset   .quit to exit\n";
    std::string line, buffer;
    auto prompt = [&] {
        if (!buffer.empty()) return "     ... ";
        return engine && engine->in_transaction() ? "minimax*> " : "minimax> ";
    };
    while (std::cout << prompt() && std::getline(std::cin, line)) {
        if (line == ".quit") {
            buffer.clear();
            break;
        }
        if (line == ".clear") {
            buffer.clear();
            continue;
        }
        const auto end = line.find_last_not_of(" \t\r");
        if (end == std::string::npos) continue;
        buffer += line + '\n';
        if (line[end] != ';') continue;
        try {
            submit(buffer);
        } catch (const std::exception& error) {
            std::cerr << "Error: " << error.what() << '\n';
        }
        buffer.clear();
    }
    submit(buffer);
    if (engine && engine->in_transaction()) std::cerr << "Uncommitted transaction rolled back.\n";
}
}  // namespace

int main(int argc, char** argv) {
    try {
        run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}
