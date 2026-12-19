#include "engine.h"
#include "mvcc.h"

#include <random>
#include <stdexcept>

namespace minimax {
namespace fs = std::filesystem;
namespace {
CacheStats add(CacheStats a, CacheStats b) {
    return {a.hits + b.hits, a.misses + b.misses, a.evictions + b.evictions};
}

fs::path lock_file(const fs::path& db) {
    return db / ".minimax" / "lock";
}

// 创建工作区和回收孤儿工作区时都持有数据库锁。活跃会话一直持有 owner 锁。
struct Workspace {
    fs::path path;
    std::unique_ptr<wal::Lock> owner;

    explicit Workspace(const fs::path& db) {
        std::random_device random;
        do {
            path = db / ".minimax" / ("tx-" + std::to_string(random()));
        } while (!fs::create_directory(path));
        owner = std::make_unique<wal::Lock>(path / "owner");
    }
    ~Workspace() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void collect_orphans(const fs::path& db) {
    for (const auto& entry : fs::directory_iterator(db / ".minimax")) {
        const auto name = entry.path().filename().string();
        if (name.size() <= 3 || name.compare(0, 3, "tx-") ||
            name.find_first_not_of("0123456789", 3) != std::string::npos ||
            entry.symlink_status().type() != fs::file_type::directory) continue;
        try {
            wal::Lock owner(entry.path() / "owner", false);
            if (owner.acquired()) fs::remove_all(entry.path());
        } catch (const std::system_error& error) {
            // 另一个会话可能刚好在结束并移除自己的工作区。
            if (error.code() != std::errc::no_such_file_or_directory) throw;
        }
    }
}
}  // namespace

struct Engine::Transaction {
    Workspace work;
    Storage view;
    wal::Versions snapshot;

    Transaction(const fs::path& db, size_t pages, wal::Versions versions)
        : work(db), view(work.path, pages), snapshot(std::move(versions)) {
        // 在同一把锁下拍摄所有表，避免跨表读到不同提交时刻的数据。
        for (const auto& entry : fs::directory_iterator(db)) {
            if (entry.path().extension() == ".tbl" && entry.is_regular_file())
                pin_file(entry.path(), work.path / entry.path().filename());
        }
        for (const auto& entry : fs::directory_iterator(db / ".minimax")) {
            if (entry.path().extension() == ".rows" && entry.is_regular_file())
                pin_file(entry.path(), work.path / entry.path().filename());
        }
    }
};

Engine::Engine(const fs::path& directory, size_t pages, bool optimize)
    : directory_(fs::absolute(directory)), pages_(pages), optimize_(optimize),
      committed_(directory_, pages) {
    fs::create_directories(directory_ / ".minimax");
    wal::Lock lock(lock_file(directory_));
    cached_versions_ = wal::recover(directory_);
    collect_orphans(directory_);
}

Engine::~Engine() = default;

CacheStats Engine::stats() const {
    auto total = add(past_, committed_.stats());
    return transaction_ ? add(total, transaction_->view.stats()) : total;
}

void Engine::begin() {
    if (transaction_) throw std::runtime_error("transaction already active");
    wal::Lock lock(lock_file(directory_));
    transaction_ = std::make_unique<Transaction>(directory_, pages_, wal::recover(directory_));
}

void Engine::rollback() {
    if (!transaction_) throw std::runtime_error("no active transaction");
    past_ = add(past_, transaction_->view.stats());
    transaction_.reset();
    failed_ = false;
}

void Engine::commit() {
    if (!transaction_) throw std::runtime_error("no active transaction");
    auto tx = std::move(transaction_);
    past_ = add(past_, tx->view.stats());
    if (tx->view.writes().empty()) return;

    wal::Lock lock(lock_file(directory_));
    auto current = wal::recover(directory_);
    for (const auto& name : tx->view.writes())
        prepare_table(directory_, tx->work.path, tx->view, name, tx->snapshot[name], current[name]);
    wal_bytes_ += wal::commit(directory_, tx->work.path, tx->view.writes(), std::move(current));
}

Result Engine::run(bool read_only, const std::function<Result(const Storage&)>& statement) {
    if (transaction_) return statement(transaction_->view);

    // 自动提交把读、改、写放在同一临界区，单条 UPDATE 不会丢失并发增量。
    wal::Lock lock(lock_file(directory_));
    auto current = wal::recover(directory_);
    if (read_only) {
        if (current != cached_versions_) {
            past_ = add(past_, committed_.stats());
            committed_ = Storage(directory_, pages_);
            cached_versions_ = std::move(current);
        }
        return statement(committed_);
    }
    Workspace work(directory_);
    Storage view(work.path, pages_);
    view.copy_from(directory_);
    auto result = statement(view);
    for (const auto& name : view.writes())
        prepare_table(directory_, work.path, view, name, current[name], current[name]);
    past_ = add(past_, view.stats());
    wal_bytes_ += wal::commit(directory_, work.path, view.writes(), std::move(current));
    return result;
}
}  // namespace minimax
