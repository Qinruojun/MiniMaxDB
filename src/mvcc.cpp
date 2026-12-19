#include "mvcc.h"

#include <algorithm>
#include <numeric>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace minimax {
namespace fs = std::filesystem;
namespace {
using Error = std::runtime_error;
using Token = uint64_t;

// 一个版本号只属于一个行版本。即便 UPDATE 后值不变，也会分配新号。
struct Versions {
    uint64_t ddl = 0;
    Token last = 0;
    std::vector<Token> rows;
    Token issue() {
        if (++last == 0) throw Error("row version overflow");
        return last;
    }
};

uint64_t read64(std::istream& in) {
    unsigned char bytes[8];
    if (!in.read(reinterpret_cast<char*>(bytes), 8)) throw Error("truncated row versions");
    return read_uint(bytes, 4) | (uint64_t(read_uint(bytes + 4, 4)) << 32);
}

void write64(std::ostream& out, uint64_t value) {
    unsigned char bytes[8];
    write_uint(bytes, uint32_t(value), 4);
    write_uint(bytes + 4, uint32_t(value >> 32), 4);
    out.write(reinterpret_cast<const char*>(bytes), 8);
}

Versions load(const fs::path& file, uint64_t version) {
    std::ifstream in(file, std::ios::binary);
    char magic[4];
    if (!in.read(magic, 4) || std::string(magic, 4) != "MMR1" || read64(in) != version)
        throw Error("invalid row version header");
    Versions result;
    result.ddl = read64(in);
    result.last = read64(in);
    auto count = read64(in);
    if (result.ddl > version || count > (UINT64_MAX - 36) / 8 ||
        fs::file_size(file) != 36 + count * 8) throw Error("invalid row version count");
    std::unordered_set<Token> seen;
    for (uint64_t i = 0; i < count; ++i) {
        Token token = read64(in);
        if (!token || token > result.last || !seen.insert(token).second)
            throw Error("invalid row version");
        result.rows.push_back(token);
    }
    return result;
}

void save(const fs::path& file, uint64_t version, const Versions& data) {
    std::ofstream out(file, std::ios::binary);
    out.write("MMR1", 4);
    write64(out, version);
    write64(out, data.ddl);
    write64(out, data.last);
    write64(out, data.rows.size());
    for (auto token : data.rows) write64(out, token);
    out.close();
    if (!out) throw Error("cannot write row versions");
}

// v0.7 表没有行版本。由最终行数逆推快照行数，首次写入时初始化。
Versions bootstrap(const Storage& view, const std::string& name, const TableEdits& edits) {
    auto cursor = view.scan(name);
    Row row;
    size_t count = 0;
    while (cursor.next(row)) ++count;
    for (auto op = edits.operations.rbegin(); op != edits.operations.rend(); ++op) {
        if (op->kind == RowEdit::Delete) count += op->positions.size();
        if (op->kind == RowEdit::Insert) {
            if (!count) throw Error("invalid insertion history");
            --count;
        }
    }
    Versions result;
    result.last = count;
    result.rows.resize(count);
    std::iota(result.rows.begin(), result.rows.end(), Token{1});
    return result;
}

struct Origin {
    Token token;  // 0 表示本事务插入的新行。
    bool changed;
};

// 每条语句只记录当时的逻辑行号。重放行号变化，不在新快照上重新执行 WHERE。
std::vector<Origin> trace(const Versions& base, const TableEdits& edits) {
    std::vector<Origin> origins;
    for (auto token : base.rows) origins.push_back({token, false});
    for (const auto& edit : edits.operations) {
        if (edit.kind == RowEdit::Insert) {
            origins.push_back({0, true});
        } else if (edit.kind == RowEdit::Update) {
            for (auto pos : edit.positions) origins.at(pos).changed = true;
        } else {
            size_t dest = 0, next = 0;
            for (size_t i = 0; i < origins.size(); ++i) {
                if (next < edit.positions.size() && edit.positions[next] == i) ++next;
                else origins[dest++] = origins[i];
            }
            if (next != edit.positions.size()) throw Error("invalid deletion history");
            origins.resize(dest);
        }
    }
    return origins;
}

[[noreturn]] void conflict(const std::string& name) {
    throw Error("write conflict on " + name + " (transaction rolled back)");
}

void merge(const Storage& view, const Storage& latest, const std::string& name,
           const Versions& base, const std::vector<Origin>& origins, Versions& current) {
    // 只保留本事务触及的旧版本。空值代表删除，有值代表更新。
    std::unordered_map<Token, std::optional<Row>> changes;
    for (auto token : base.rows) changes.emplace(token, std::nullopt);
    auto local = view.scan(name);
    Row row;
    std::vector<Row> inserts;
    for (const auto& origin : origins) {
        if (!local.next(row)) throw Error("missing local row");
        if (!origin.token) inserts.push_back(std::move(row));
        else if (origin.changed) changes.at(origin.token) = std::move(row);
        else changes.erase(origin.token);
    }
    if (local.next(row)) throw Error("unexpected local row");

    std::vector<Row> result;
    std::vector<Token> tokens;
    auto committed = latest.scan(name);
    for (auto token : current.rows) {
        if (!committed.next(row)) throw Error("missing committed row");
        auto found = changes.find(token);
        if (found == changes.end()) {
            result.push_back(std::move(row));
            tokens.push_back(token);
        } else {
            if (found->second) {
                result.push_back(std::move(*found->second));
                tokens.push_back(current.issue());
            }
            changes.erase(found);
        }
    }
    if (committed.next(row)) throw Error("unexpected committed row");
    if (!changes.empty()) conflict(name);  // 被写的旧版本已被其他事务替换或删除。
    for (auto& added : inserts) {
        result.push_back(std::move(added));
        tokens.push_back(current.issue());
    }
    current.rows = std::move(tokens);
    view.replace_rows(name, result);
}
}  // namespace

void prepare_table(const fs::path& db, const fs::path& work, const Storage& view,
                   const std::string& name, uint64_t snapshot, uint64_t current) {
    const auto& edits = view.edits(name);
    const auto saved = work / (name + ".rows");
    const auto live = db / ".minimax" / (name + ".rows");
    const auto source = snapshot == current ? live : saved;
    if (snapshot != current && (edits.ddl || !fs::exists(live))) conflict(name);
    auto base = fs::exists(source) ? load(source, snapshot) : bootstrap(view, name, edits);
    auto origins = trace(base, edits);
    if (snapshot != current) {
        auto newer = load(live, current);
        if (newer.ddl > snapshot) conflict(name);
        merge(view, Storage(db), name, base, origins, newer);
        base = std::move(newer);
    } else {
        base.rows.clear();
        for (const auto& origin : origins)
            base.rows.push_back(origin.changed ? base.issue() : origin.token);
    }
    if (edits.ddl) base.ddl = current + 1;
    // saved 可能是指向旧版本的硬链接，绝不能截断它。
    save(work / (name + ".new"), current + 1, base);
    fs::rename(work / (name + ".new"), saved);
}
}  // namespace minimax
