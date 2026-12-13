#include "engine.h"

#include <iostream>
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
            std::visit([](const auto& value) { std::cout << value; }, row[i]);
        }
        std::cout << '\n';
    }
    std::cout << "(" << result.rows.size() << " rows)\n";
}

void run(int argc, char** argv) {
    std::string directory = "data";
    std::optional<std::string> command;
    bool ast = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--db" && i + 1 < argc) directory = argv[++i];
        else if (arg == "-c" && i + 1 < argc) command = argv[++i];
        else if (arg == "--ast") ast = true;
        else if (arg == "--help") {
            std::cout << "minimaxdb [--db DIR] [--ast] [-c SQL]\n"
                         "Without -c, read a SQL script from stdin or use the interactive prompt.\n";
            return;
        } else throw std::runtime_error("invalid option or missing argument: " + arg);
    }

    std::optional<minimax::Engine> engine;
    if (!ast) engine.emplace(directory);
    auto submit = [&](const std::string& sql) {
        if (sql.find_first_not_of(" \t\r\n") == std::string::npos) return;
        if (ast) {
            minimax::print_ast(sql);
            return;
        }
        for (const auto& result : engine->execute(sql)) print_result(result);
    };
    if (command) return submit(*command);
    if (!isatty(STDIN_FILENO)) {
        std::string script(std::istreambuf_iterator<char>(std::cin), {});
        if (std::cin.bad()) throw std::runtime_error("could not read SQL script");
        return submit(script);
    }

    std::cout << "MiniMaxDB | End SQL with ;   .clear to reset   .quit to exit\n";
    std::string line, buffer;
    while (std::cout << (buffer.empty() ? "minimax> " : "     ... ") && std::getline(std::cin, line)) {
        if (line == ".quit") return;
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
