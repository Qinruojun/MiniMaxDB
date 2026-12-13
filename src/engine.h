#pragma once

#include "storage.h"

namespace minimax {
struct Result {
    std::vector<std::string> columns;
    std::vector<Row> rows;
    std::string message;
    std::string plan{};
};

class Engine {
public:
    explicit Engine(const std::filesystem::path& directory, size_t pages = 64, bool optimize = true)
        : storage_(directory, pages), optimize_(optimize) {}
    CacheStats stats() const { return storage_.stats(); }
    std::vector<Result> execute(const std::string& sql) const;

private:
    Storage storage_;
    bool optimize_;
};

void print_ast(const std::string& sql);
}  // namespace minimax
