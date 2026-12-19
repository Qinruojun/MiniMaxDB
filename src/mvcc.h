#pragma once

#include "storage.h"

namespace minimax {
// 在数据库锁内验证行版本并准备提交。只改私有文件，正式文件统一交给 WAL。
void prepare_table(const std::filesystem::path& db, const std::filesystem::path& work,
                   const Storage& view, const std::string& name,
                   uint64_t snapshot, uint64_t current);
}  // namespace minimax
