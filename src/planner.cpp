#include "planner.h"

#include <algorithm>
#include <map>
#include <optional>

namespace minimax {
namespace {
using namespace hsql;
using Terms = std::vector<const Expr*>;

// 只拆顶层 AND，拆开 OR 的两个分支会改变查询语义。
void conjuncts(const Expr* expr, Terms& output) {
    if (!expr) return;
    if (expr->type == kExprOperator && expr->opType == kOpAnd) {
        conjuncts(expr->expr, output);
        conjuncts(expr->expr2, output);
    } else output.push_back(expr);
}

// 左表为 1，右表为 2，两侧都引用为 3，常量为 0。
int sources(const Fields& fields, size_t split, const Expr* expr) {
    if (!expr) return 0;
    if (expr->type == kExprColumnRef) return resolve(fields, *expr) < split ? 1 : 2;
    int sides = sources(fields, split, expr->expr) | sources(fields, split, expr->expr2);
    if (expr->exprList)
        for (auto* item : *expr->exprList) sides |= sources(fields, split, item);
    return sides;
}

std::optional<std::pair<size_t, size_t>> join_keys(const Fields& fields, size_t split,
                                                  const Expr* condition) {
    Terms terms;
    conjuncts(condition, terms);
    for (auto* expr : terms) {
        if (expr->opType != kOpEquals || expr->expr->type != kExprColumnRef ||
            expr->expr2->type != kExprColumnRef) continue;
        auto a = resolve(fields, *expr->expr);
        auto b = resolve(fields, *expr->expr2);
        if (a > b) std::swap(a, b);
        if (a < split && b >= split) return std::make_pair(a, b - split);
    }
    return std::nullopt;
}

std::optional<std::pair<IndexDef, KeyRange>> choose_index(
        const Fields& fields, const Terms& terms, const std::vector<IndexDef>& indexes) {
    std::map<size_t, KeyRange> ranges;
    for (auto* term : terms) {
        const auto op = term->opType;
        if (op != kOpEquals && op != kOpLess && op != kOpLessEq &&
            op != kOpGreater && op != kOpGreaterEq) continue;
        const Expr* col = term->expr;
        const Expr* value = term->expr2;
        const bool reversed = col->type != kExprColumnRef;
        if (reversed) std::swap(col, value);
        if (col->type != kExprColumnRef || value->type == kExprColumnRef) continue;
        auto index = resolve(fields, *col);
        if (!fields[index].column.is_int()) continue;
        const int64_t n = std::get<int32_t>(literal(*value));
        auto& bounds = ranges[index];
        // 用 64 位闭区间表示严格不等号，防止 INT 极值加减 1 溢出。
        if (op == kOpEquals) {
            bounds.low = std::max(bounds.low, n);
            bounds.high = std::min(bounds.high, n);
        } else {
            const bool less = op == kOpLess || op == kOpLessEq;
            const bool strict = op == kOpLess || op == kOpGreater;
            if (less != reversed) bounds.high = std::min(bounds.high, n - strict);
            else bounds.low = std::max(bounds.low, n + strict);
        }
    }
    std::optional<std::pair<IndexDef, KeyRange>> best;
    for (const auto& index : indexes) {
        const auto it = ranges.find(index.column);
        if (it == ranges.end()) continue;
        auto bounds = it->second;
        if (!best || bounds.low >= bounds.high) best = std::make_pair(index, bounds);
    }
    return best;
}

Plan scan_input(const Storage& storage, const std::string& table, const Fields& fields,
                const Terms& terms, std::string& description) {
    const auto choice = choose_index(fields, terms, storage.info(table).indexes);
    Plan input;
    if (choice) {
        const auto& [index, range] = *choice;
        description += "IndexScan(" + table + "." + index.name + ", " +
                       std::to_string(range.low) + ".." + std::to_string(range.high) + ")";
        input = table_scan(storage.index_scan(table, index, range));
    } else {
        description += "TableScan(" + table + ")";
        input = table_scan(storage.scan(table));
    }
    for (auto* term : terms) {
        input = filter(std::move(input), bind_predicate(fields, *term));
        description += " -> Filter";
    }
    return input;
}
}  // namespace

Plan plan_sources(const Storage& storage, const hsql::SelectStatement& stmt, const Fields& fields,
                  size_t split, bool optimize, std::string& description) {
    auto* join = stmt.fromTable->join;
    auto* left = join ? join->left : stmt.fromTable;
    Terms left_terms, right_terms, remaining;
    if (stmt.whereClause) {
        bind_predicate(fields, *stmt.whereClause);  // 完整绑定，先检查歧义及类型。
        Terms terms;
        conjuncts(stmt.whereClause, terms);
        for (auto* term : terms) {
            const int side = optimize ? sources(fields, split, term) : 0;
            if (side == 1) left_terms.push_back(term);
            // 外连接的右侧过滤必须在补 NULL 后执行。
            else if (side == 2 && join->type != kJoinLeft) right_terms.push_back(term);
            else remaining.push_back(term);
        }
    }
    Predicate condition;
    if (join) condition = bind_predicate(fields, *join->condition);
    Fields left_fields(fields.begin(), fields.begin() + split);
    auto input = scan_input(storage, left->name, left_fields, left_terms, description);
    if (join) {
        Fields right_fields(fields.begin() + split, fields.end());
        description = "[" + description + "] + [";
        auto right = scan_input(storage, join->right->name, right_fields, right_terms, description);
        auto keys = optimize ? join_keys(fields, split, join->condition) : std::nullopt;
        if (join->type == kJoinLeft) {
            description += "] -> LeftJoin";
            input = left_join(std::move(input), std::move(right), right_fields.size(), std::move(condition));
        } else if (keys) {
            description += "] -> HashJoin";
            input = hash_join(std::move(input), std::move(right), keys->first, keys->second,
                              std::move(condition));
        } else {
            description += "] -> NestedLoopJoin";
            input = nested_loop_join(std::move(input), std::move(right), std::move(condition));
        }
    }
    for (auto* term : remaining) {
        input = filter(std::move(input), bind_predicate(fields, *term));
        description += " -> Filter";
    }
    return input;
}
}  // namespace minimax
