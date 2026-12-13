#pragma once

#include "storage.h"

namespace minimax {
struct Result {
    std::vector<std::string> columns;
    std::vector<Row> rows;
    std::string message;
};

class Engine {
public:
    explicit Engine(const std::filesystem::path& directory) : storage_(directory) {}
    std::vector<Result> execute(const std::string& sql) const;

private:
    Storage storage_;
};

void print_ast(const std::string& sql);
}  // namespace minimax
