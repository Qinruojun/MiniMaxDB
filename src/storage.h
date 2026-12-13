#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

namespace minimax {
using Value = std::variant<int32_t, std::string>;
using Row = std::vector<Value>;

struct Column {
    std::string name;
    size_t max_bytes = 0;  // 0 表示 INT，其余为 VARCHAR 的字节上限。
    bool is_int() const { return max_bytes == 0; }
    size_t width() const { return is_int() ? 4 : 2 + max_bytes; }
};
using Schema = std::vector<Column>;
constexpr size_t page_size = 4096;
using Page = std::array<unsigned char, page_size>;

std::string identifier(std::string name);

class Cursor {
public:
    Cursor(const std::filesystem::path& path, Schema schema);
    bool next(Row& row);

private:
    std::ifstream input_;
    Schema schema_;
    size_t width_;
    Page page_{};
    size_t count_ = 0;
    size_t slot_ = 0;
};

class Storage {
public:
    explicit Storage(std::filesystem::path directory);
    void create(std::string table, Schema schema) const;
    Schema describe(const std::string& table) const;
    void insert(const std::string& table, const Row& row) const;
    Cursor scan(const std::string& table) const;

private:
    std::filesystem::path path_for(const std::string& table) const;
    std::filesystem::path directory_;
};
}  // namespace minimax
