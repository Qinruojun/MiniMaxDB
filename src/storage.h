#pragma once

#include "btree.h"
#include <functional>
#include <memory>
#include <optional>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace minimax {
// 后三种类型只用于查询结果，存储列仍为 INT 和 VARCHAR。
using Value = std::variant<int32_t, std::string, int64_t, double, std::monostate>;
using Row = std::vector<Value>;

struct Column {
    std::string name;
    size_t max_bytes = 0;  // 0 表示 INT，其余为 VARCHAR 的字节上限。
    bool is_int() const { return max_bytes == 0; }
    size_t width() const { return is_int() ? 4 : 2 + max_bytes; }
};
using Schema = std::vector<Column>;
std::string identifier(std::string name);

struct IndexDef {
    std::string name;
    size_t column;
};
struct TableInfo {
    Schema schema;
    std::vector<IndexDef> indexes;
};

class Cursor {
public:
    Cursor(const std::filesystem::path& path, Schema schema,
           std::shared_ptr<BufferPool> pool = std::make_shared<BufferPool>(),
           std::optional<std::vector<RowId>> matches = std::nullopt);
    bool next(Row& row);
    RowId position() const { return current_; }

private:
    std::filesystem::path path_;
    Schema schema_;
    std::shared_ptr<BufferPool> pool_;
    std::optional<std::vector<RowId>> matches_;
    size_t match_ = 0;
    size_t pages_;
    size_t loaded_ = 0;
    size_t count_ = 0;
    RowId current_{};
    Page page_{};
};

using Predicate = std::function<bool(const Row&)>;
using Update = std::function<void(Row&)>;

// 行号以每条语句执行前的扫描顺序为准，提交时再还原为快照中的版本号。
struct RowEdit {
    enum Kind { Insert, Update, Delete } kind;
    std::vector<size_t> positions;
};
struct TableEdits {
    bool ddl = false;
    std::vector<RowEdit> operations;
};

void pin_file(const std::filesystem::path& source, const std::filesystem::path& target);

class Storage {
public:
    explicit Storage(std::filesystem::path directory, size_t capacity = 64);
    // 自动提交只按需复制访问到的表。调用方在整个语句期间持有数据库锁。
    void copy_from(std::filesystem::path source) { source_ = std::move(source); }
    const TableEdits& edits(const std::string& name) const { return edits_.at(name); }
    void replace_rows(const std::string& name, const std::vector<Row>& rows) const;
    const std::set<std::string>& writes() const { return writes_; }
    void create(std::string table, Schema schema) const;
    std::vector<std::string> tables() const;
    TableInfo info(const std::string& table) const;
    Schema describe(const std::string& table) const { return info(table).schema; }
    void insert(const std::string& table, const Row& row) const;
    size_t rewrite(const std::string& table, Predicate matches, Update update) const;
    Cursor scan(const std::string& table) const;
    void create_index(const std::string& table, std::string name, const std::string& column) const;
    Cursor index_scan(const std::string& table, const IndexDef& index, KeyRange range) const;
    CacheStats stats() const { return pool_->stats(); }

private:
    std::filesystem::path path_for(const std::string& table) const;
    void invalidate_indexes(const std::string& table, const TableInfo& info) const;
    void build_index(const std::string& table, const IndexDef& index) const;
    std::filesystem::path directory_;
    std::filesystem::path source_;
    mutable std::set<std::string> writes_;
    mutable std::map<std::string, TableEdits> edits_;
    std::shared_ptr<BufferPool> pool_;
};
}  // namespace minimax
