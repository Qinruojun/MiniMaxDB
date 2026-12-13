#include "storage.h"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace minimax {
namespace fs = std::filesystem;
namespace {
constexpr size_t header_size = 8;
using Error = std::runtime_error;

// 磁盘格式只使用显式小端整数，不依赖结构体对齐和主机字节序。
uint32_t read_uint(const unsigned char* data, size_t bytes) {
    uint32_t value = 0;
    for (size_t i = 0; i < bytes; ++i)
        value |= uint32_t(data[i]) << (8 * i);
    return value;
}

void write_uint(unsigned char* data, uint32_t value, size_t bytes) {
    for (size_t i = 0; i < bytes; ++i)
        data[i] = static_cast<unsigned char>(value >> (8 * i));
}

size_t row_width(const Schema& schema) {
    if (schema.empty()) throw Error("empty schema");
    size_t width = 0;
    for (const auto& col : schema) {
        if (col.max_bytes > page_size || width + col.width() > page_size - header_size)
            throw Error("row too wide for a page");
        width += col.width();
    }
    return width;
}

void read_page(std::istream& input, Page& page) {
    if (!input.read(reinterpret_cast<char*>(page.data()), page.size()))
        throw Error("incomplete page or read failure");
}

void write_page(std::ostream& output, const Page& page) {
    output.write(reinterpret_cast<const char*>(page.data()), page.size());
    if (!output.flush()) throw Error("page write failed");
}

size_t row_count(const Page& page, size_t width) {
    const size_t count = read_uint(page.data() + 4, 4);
    if (!std::equal(page.begin(), page.begin() + 4, "DATA") ||
        count > (page_size - header_size) / width)
        throw Error("invalid data page");
    return count;
}

void encode(const Schema& schema, const Row& row, unsigned char* dest) {
    if (row.size() != schema.size()) throw Error("wrong number of values");
    for (size_t i = 0; i < row.size(); ++i) {
        const auto& col = schema[i];
        if (col.is_int() != std::holds_alternative<int32_t>(row[i]))
            throw Error("type mismatch for " + col.name);
        if (col.is_int()) {
            write_uint(dest, static_cast<uint32_t>(std::get<int32_t>(row[i])), 4);
        } else {
            const auto& str = std::get<std::string>(row[i]);
            if (str.size() > col.max_bytes) throw Error("string too long for " + col.name);
            write_uint(dest, str.size(), 2);
            std::copy(str.begin(), str.end(), dest + 2);
        }
        dest += col.width();
    }
}

Row decode(const Schema& schema, const unsigned char* data) {
    Row row;
    for (const auto& col : schema) {
        if (col.is_int()) {
            const int64_t bits = read_uint(data, 4);
            row.emplace_back(static_cast<int32_t>(bits > INT32_MAX ? bits - (1LL << 32) : bits));
        } else {
            const size_t size = read_uint(data, 2);
            if (size > col.max_bytes) throw Error("invalid string length in record");
            row.emplace_back(std::string(reinterpret_cast<const char*>(data + 2), size));
        }
        data += col.width();
    }
    return row;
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

Storage::Storage(fs::path directory) : directory_(std::move(directory)) {
    fs::create_directories(directory_);
}

fs::path Storage::path_for(const std::string& table) const {
    return directory_ / (identifier(table) + ".tbl");
}

void Storage::create(std::string table, Schema schema) const {
    const auto path = path_for(table);
    if (fs::exists(path)) throw Error("table already exists: " + table);
    row_width(schema);
    Page page{'M', 'M', 'D', '1'};
    write_uint(page.data() + 4, schema.size(), 4);
    size_t offset = header_size;
    std::set<std::string> seen;
    for (auto& col : schema) {
        col.name = identifier(col.name);
        if (!seen.insert(col.name).second) throw Error("duplicate column: " + col.name);
        if (offset + 3 + col.name.size() > page_size) throw Error("schema too large");
        page[offset++] = static_cast<unsigned char>(col.name.size());
        write_uint(page.data() + offset, col.max_bytes, 2);
        offset += 2;
        std::copy(col.name.begin(), col.name.end(), page.begin() + offset);
        offset += col.name.size();
    }

    const auto temp = path.string() + ".tmp";
    std::ofstream file(temp, std::ios::binary);
    write_page(file, page);
    file.close();
    if (!file) throw Error("cannot close table file");
    fs::rename(temp, path);
}

Schema Storage::describe(const std::string& table) const {
    const auto path = path_for(table);
    std::ifstream file(path, std::ios::binary);
    if (!file) throw Error("cannot open table: " + table);
    if (fs::file_size(path) % page_size) throw Error("incomplete page in " + table);
    Page page;
    read_page(file, page);
    if (!std::equal(page.begin(), page.begin() + 4, "MMD1"))
        throw Error("unknown table format");
    const size_t count = read_uint(page.data() + 4, 4);
    size_t offset = header_size;
    Schema schema;
    std::set<std::string> seen;
    for (size_t i = 0; i < count; ++i) {
        if (offset + 3 > page_size) throw Error("invalid schema");
        const size_t length = page[offset++];
        const size_t max_bytes = read_uint(page.data() + offset, 2);
        offset += 2;
        if (offset + length > page_size) throw Error("invalid column length");
        std::string name(page.begin() + offset, page.begin() + offset + length);
        if (identifier(name) != name || !seen.insert(name).second) throw Error("invalid column");
        schema.push_back({name, max_bytes});
        offset += length;
    }
    row_width(schema);
    return schema;
}

void Storage::insert(const std::string& table, const Row& row) const {
    const auto schema = describe(table);
    const size_t width = row_width(schema);
    const auto path = path_for(table);
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    if (!file) throw Error("cannot write table: " + table);
    auto offset = fs::file_size(path) - page_size;
    Page page{};
    size_t count = 0;
    if (offset > 0) {
        file.seekg(offset);
        read_page(file, page);
        count = row_count(page, width);
    }
    // 第 0 页只存表结构。尾页满时从新页的第 0 个槽位开始写。
    if (offset == 0 || count == (page_size - header_size) / width) {
        offset += page_size;
        page = Page{'D', 'A', 'T', 'A'};
        count = 0;
    }
    encode(schema, row, page.data() + header_size + count * width);
    write_uint(page.data() + 4, count + 1, 4);
    file.seekp(offset);
    write_page(file, page);
}

Cursor Storage::scan(const std::string& table) const {
    return Cursor(path_for(table), describe(table));
}

Cursor::Cursor(const fs::path& path, Schema schema)
    : input_(path, std::ios::binary), schema_(std::move(schema)), width_(row_width(schema_)) {
    if (!input_.seekg(page_size)) throw Error("cannot start table scan");
}

bool Cursor::next(Row& row) {
    while (slot_ == count_) {
        if (input_.peek() == std::char_traits<char>::eof()) {
            if (input_.bad()) throw Error("table scan failed");
            return false;
        }
        read_page(input_, page_);
        count_ = row_count(page_, width_);
        slot_ = 0;
    }
    row = decode(schema_, page_.data() + header_size + slot_ * width_);
    ++slot_;
    return true;
}
}  // namespace minimax
