#include "storage.h"
#include "record.h"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace minimax {
namespace fs = std::filesystem;
namespace {
using Error = std::runtime_error;

// 先写同目录临时文件，完整关闭后再切换文件名。
struct Replacement {
    fs::path target;
    fs::path temp;
    explicit Replacement(fs::path path) : target(std::move(path)), temp(target.string() + ".tmp") {}
    ~Replacement() {
        std::error_code ignored;
        fs::remove(temp, ignored);
    }
    void publish(BufferPool& pool) const {
        pool.invalidate(target);
        fs::rename(temp, target);
    }
};

void finish(std::ofstream& output) {
    output.close();
    if (!output) throw Error("cannot close table file");
}

fs::path index_path(const fs::path& table, const IndexDef& def) {
    return table.string() + "." + def.name + ".idx";
}

Page header(const TableInfo& info) {
    record::max_width(info.schema);
    Page page{'M','M','D','2'};
    write_uint(page.data() + 4, info.schema.size(), 4);
    size_t pos = 8;
    auto put = [&](const std::string& name, size_t value) {
        if (pos + 3 + name.size() > page_size) throw Error("schema too large");
        page[pos++] = name.size();
        write_uint(page.data() + pos, value, 2);
        pos += 2;
        std::copy(name.begin(), name.end(), page.begin() + pos);
        pos += name.size();
    };
    std::set<std::string> seen;
    for (const auto& col : info.schema) {
        const auto name = identifier(col.name);
        if (!seen.insert(name).second) throw Error("duplicate column: " + name);
        put(name, col.max_bytes);
    }
    for (const auto& index : info.indexes) put(index.name, index.column);
    return page;
}
}  // namespace

std::string identifier(std::string name) {
    if (name.empty() || name.size() > 63) throw Error("identifier must be 1..63 bytes");
    for (char& ch : name) {
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (!(ch >= 'a' && ch <= 'z') && !(ch >= '0' && ch <= '9') && ch != '_')
            throw Error("invalid identifier: " + name);
    }
    if (name.front() >= '0' && name.front() <= '9') throw Error("invalid identifier: " + name);
    return name;
}

// 已提交文件只通过 rename 替换。文件系统不支持硬链接时退回复制。
void pin_file(const fs::path& source, const fs::path& target) {
    std::error_code error;
    fs::create_hard_link(source, target, error);
    if (error) fs::copy_file(source, target);
}

// INSERT 和 CREATE INDEX 会原地写页，先分离共享文件。整表重写天然写到新文件。
static void detach(const fs::path& path, BufferPool& pool) {
    if (fs::hard_link_count(path) == 1) return;
    Replacement file(path);
    fs::copy_file(path, file.temp);
    file.publish(pool);
}

Storage::Storage(fs::path directory, size_t capacity)
    : directory_(std::move(directory)), pool_(std::make_shared<BufferPool>(capacity)) {
    fs::create_directories(directory_);
}

fs::path Storage::path_for(const std::string& table) const {
    const auto file = identifier(table) + ".tbl";
    const auto path = directory_ / file;
    if (!source_.empty() && !fs::exists(path) && fs::exists(source_ / file))
        pin_file(source_ / file, path);
    return path;
}

void Storage::create(std::string table, Schema schema) const {
    const auto path = path_for(table);
    if (fs::exists(path)) throw Error("table already exists: " + table);
    const Page page = header({std::move(schema), {}});
    Replacement file(path);
    std::ofstream output(file.temp, std::ios::binary);
    write_page(output, page);
    finish(output);
    file.publish(*pool_);
    writes_.insert(identifier(table));
    edits_[identifier(table)].ddl = true;
}

std::vector<std::string> Storage::tables() const {
    std::vector<std::string> names;
    for (const auto& entry : fs::directory_iterator(directory_)) {
        if (entry.path().extension() == ".tbl" && entry.is_regular_file())
            names.push_back(entry.path().stem().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

TableInfo Storage::info(const std::string& table) const {
    const auto path = path_for(table);
    if (!fs::exists(path)) throw Error("cannot open table: " + table);
    const auto bytes = fs::file_size(path);
    if (!bytes || bytes % page_size || bytes / page_size > UINT32_MAX)
        throw Error("invalid table size or incomplete page in " + table);
    const auto page = pool_->read(path, 0);
    if (!std::equal(page.begin(), page.begin() + 3, "MMD") || (page[3] != '1' && page[3] != '2'))
        throw Error("unknown table format");
    size_t pos = 8;
    auto get = [&]() {
        if (pos + 3 > page_size) throw Error("invalid schema");
        const size_t length = page[pos++];
        const size_t value = read_uint(page.data() + pos, 2);
        pos += 2;
        if (pos + length > page_size) throw Error("invalid name length");
        std::string name(page.begin() + pos, page.begin() + pos + length);
        if (identifier(name) != name) throw Error("invalid name");
        pos += length;
        return std::make_pair(name, value);
    };
    TableInfo result;
    std::set<std::string> seen;
    const size_t count = read_uint(page.data() + 4, 4);
    for (size_t i = 0; i < count; ++i) {
        auto [name, width] = get();
        if (!seen.insert(name).second) throw Error("duplicate column");
        result.schema.push_back({name, width});
    }
    record::max_width(result.schema);
    while (page[3] == '2' && pos < page_size && page[pos]) {
        auto [name, column] = get();
        if (column >= count || !result.schema[column].is_int()) throw Error("invalid index column");
        result.indexes.push_back({name, column});
    }
    return result;
}

void Storage::invalidate_indexes(const std::string& table, const TableInfo& meta) const {
    for (const auto& index : meta.indexes) {
        const auto path = index_path(path_for(table), index);
        pool_->invalidate(path);
        fs::remove(path);
    }
}

void Storage::insert(const std::string& table, const Row& row) const {
    const auto meta = info(table);
    const auto path = path_for(table);
    size_t number = fs::file_size(path) / page_size - 1;
    Page page = number ? pool_->read(path, number) : record::empty_page();
    if (!number) number = 1;
    if (!record::append(page, meta.schema, row)) {
        ++number;
        page = record::empty_page();
        if (!record::append(page, meta.schema, row)) throw Error("row too wide");
    }
    invalidate_indexes(table, meta);
    detach(path, *pool_);
    pool_->write(path, number, page);
    edits_[identifier(table)].operations.push_back({RowEdit::Insert, {}});
    writes_.insert(identifier(table));
}

size_t Storage::rewrite(const std::string& table, Predicate matches, Update update) const {
    const auto meta = info(table);
    auto cursor = scan(table);
    Replacement file(path_for(table));
    std::ofstream output(file.temp, std::ios::binary);
    write_page(output, header(meta));
    auto page = record::empty_page();
    RowEdit edit{update ? RowEdit::Update : RowEdit::Delete, {}};
    size_t ordinal = 0;
    Row row;
    while (cursor.next(row)) {
        ++ordinal;
        if (matches(row)) {
            edit.positions.push_back(ordinal - 1);
            if (!update) continue;  // DELETE 跳过命中行，UPDATE 写回新值。
            update(row);
        }
        if (!record::append(page, meta.schema, row)) {
            write_page(output, page);
            page = record::empty_page();
            if (!record::append(page, meta.schema, row)) throw Error("row too wide");
        }
    }
    const auto changed = edit.positions.size();
    if (!changed) return 0;
    if (record::count(page, meta.schema)) write_page(output, page);
    finish(output);
    invalidate_indexes(table, meta);
    file.publish(*pool_);
    writes_.insert(identifier(table));
    edits_[identifier(table)].operations.push_back(std::move(edit));
    return changed;
}

// 提交合并时一次性生成完整的新表，保留表头和索引定义。
void Storage::replace_rows(const std::string& name, const std::vector<Row>& rows) const {
    const auto meta = info(name);
    Replacement file(path_for(name));
    std::ofstream output(file.temp, std::ios::binary);
    write_page(output, header(meta));
    auto page = record::empty_page();
    for (const auto& row : rows) {
        if (record::append(page, meta.schema, row)) continue;
        write_page(output, page);
        page = record::empty_page();
        if (!record::append(page, meta.schema, row)) throw Error("row too wide");
    }
    if (!rows.empty()) write_page(output, page);
    finish(output);
    invalidate_indexes(name, meta);
    file.publish(*pool_);
}

void Storage::build_index(const std::string& table, const IndexDef& index) const {
    auto cursor = scan(table);
    std::vector<IndexEntry> entries;
    Row row;
    while (cursor.next(row))
        entries.push_back({std::get<int32_t>(row.at(index.column)), cursor.position()});
    Replacement file(index_path(path_for(table), index));
    BPlusTree::build(file.temp, std::move(entries));
    file.publish(*pool_);
}

void Storage::create_index(const std::string& table, std::string name, const std::string& column) const {
    auto meta = info(table);
    name = identifier(name);
    const auto key = identifier(column);
    size_t pos = 0;
    while (pos < meta.schema.size() && meta.schema[pos].name != key) ++pos;
    if (pos == meta.schema.size()) throw Error("unknown column: " + key);
    if (!meta.schema[pos].is_int()) throw Error("index requires an INT column");
    for (const auto& def : meta.indexes)
        if (def.name == name || def.column == pos) throw Error("index already exists");
    meta.indexes.push_back({name, pos});
    const auto page = header(meta);
    build_index(table, meta.indexes.back());
    detach(path_for(table), *pool_);
    pool_->write(path_for(table), 0, page);
    edits_[identifier(table)].ddl = true;
    writes_.insert(identifier(table));
}

Cursor Storage::index_scan(const std::string& table, const IndexDef& index, KeyRange range) const {
    const auto path = path_for(table);
    const auto meta = info(table);
    const auto declared = [&](const IndexDef& item) {
        return item.name == index.name && item.column == index.column;
    };
    if (std::none_of(meta.indexes.begin(), meta.indexes.end(), declared))
        throw Error("unknown index: " + index.name);
    const auto file = index_path(path, index);
    if (!fs::exists(file)) build_index(table, index);
    auto ids = BPlusTree::search(*pool_, file, range);
    return Cursor(path, meta.schema, pool_, std::move(ids));
}

Cursor Storage::scan(const std::string& table) const {
    return Cursor(path_for(table), describe(table), pool_);
}

Cursor::Cursor(const fs::path& path, Schema schema, std::shared_ptr<BufferPool> pool,
               std::optional<std::vector<RowId>> matches)
    : path_(path), schema_(std::move(schema)), pool_(std::move(pool)),
      matches_(std::move(matches)), pages_(fs::file_size(path) / page_size) {}

bool Cursor::next(Row& row) {
    RowId target;
    if (matches_) {
        if (match_ == matches_->size()) return false;
        target = matches_->at(match_++);
        if (!target.page || target.page >= pages_) throw Error("invalid index row id");
    } else {
        target = current_;
        if (!loaded_ || size_t(target.slot) + 1 == count_) {
            if (loaded_ + 1 >= pages_) return false;
            target = {uint32_t(loaded_ + 1), 0};
        } else ++target.slot;
    }
    if (loaded_ != target.page) {
        page_ = pool_->read(path_, target.page);
        loaded_ = target.page;
        count_ = record::count(page_, schema_);
    }
    row = record::decode(page_, schema_, target.slot);
    current_ = target;
    return true;
}
}  // namespace minimax
