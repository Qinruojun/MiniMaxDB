#pragma once

#include "storage.h"
#include "wal.h"

namespace minimax {
struct Result {
    std::vector<std::string> columns;
    std::vector<Row> rows;
    std::string message;
    std::string plan{};
};

class Engine {
public:
    explicit Engine(const std::filesystem::path& directory, size_t pages = 64, bool optimize = true);
    ~Engine();
    CacheStats stats() const;
    bool in_transaction() const { return transaction_ != nullptr; }
    std::vector<Result> execute(const std::string& sql);

private:
    struct Transaction;
    void begin();
    void commit();
    void rollback();
    Result run(bool read_only, const std::function<Result(const Storage&)>& statement);
    std::filesystem::path directory_;
    size_t pages_;
    bool optimize_;
    Storage committed_;
    wal::Versions cached_versions_;
    CacheStats past_{};
    std::unique_ptr<Transaction> transaction_;
    bool failed_ = false;
};

void print_ast(const std::string& sql);
}  // namespace minimax
