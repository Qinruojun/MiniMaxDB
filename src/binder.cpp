#include "planner.h"
#include <optional>
#include <stdexcept>

namespace minimax {
using Error = std::runtime_error;

Value literal(const hsql::Expr& expr) {
    if (expr.type == hsql::kExprLiteralString) return std::string(expr.name);
    const bool negative = expr.type == hsql::kExprOperator && expr.opType == hsql::kOpUnaryMinus;
    const auto& number = negative ? *expr.expr : expr;
    if (number.type != hsql::kExprLiteralInt || number.isBoolLiteral)
        throw Error("expected an integer or string literal");
    if (number.ival < INT32_MIN || number.ival > int64_t(INT32_MAX) + negative)
        throw Error("INT out of range");
    const auto value = negative ? -number.ival : number.ival;
    if (value > INT32_MAX) throw Error("INT out of range");
    return static_cast<int32_t>(value);
}

// 绑定阶段将列名解析为行内下标。空表上的错误查询也会被拒绝。
size_t resolve(const Fields& fields, const hsql::Expr& expr) {
    if (expr.type != hsql::kExprColumnRef) throw Error("expected column reference");
    const auto name = identifier(expr.name);
    const auto table = expr.table ? identifier(expr.table) : "";
    std::optional<size_t> found;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (!table.empty() && table != fields[i].table) continue;
        if (name != fields[i].column.name) continue;
        if (found) throw Error("ambiguous column: " + name);
        found = i;
    }
    if (!found) throw Error("unknown column: " + (table.empty() ? name : table + "." + name));
    return *found;
}

struct Operand {
    std::optional<size_t> index;
    Value constant;
    bool is_int;
    const Value& get(const Row& row) const { return index ? row.at(*index) : constant; }
};

Operand bind_operand(const Fields& fields, const hsql::Expr& expr) {
    if (expr.type == hsql::kExprColumnRef) {
        auto index = resolve(fields, expr);
        return {index, {}, fields[index].column.is_int()};
    }
    auto value = literal(expr);
    return {std::nullopt, value, std::holds_alternative<int32_t>(value)};
}

Predicate bind_predicate(const Fields& fields, const hsql::Expr& expr) {
    using namespace hsql;
    if (expr.type != kExprOperator || !expr.expr) throw Error("expected a predicate");
    const auto op = expr.opType;
    if (op == kOpNot) {
        auto child = bind_predicate(fields, *expr.expr);
        return [child](const Row& row) { return !child(row); };
    }
    if (!expr.expr2) throw Error("expected a binary predicate");
    if (op == kOpAnd || op == kOpOr) {
        auto left = bind_predicate(fields, *expr.expr);
        auto right = bind_predicate(fields, *expr.expr2);
        return [left, right, op](const Row& row) {
            return op == kOpAnd ? left(row) && right(row) : left(row) || right(row);
        };
    }
    auto left = bind_operand(fields, *expr.expr);
    auto right = bind_operand(fields, *expr.expr2);
    if (left.is_int != right.is_int) throw Error("comparison type mismatch");
    using Compare = bool (*)(const Value&, const Value&);
    Compare compare;
    switch (op) {
        case kOpEquals: compare = [](const Value& a, const Value& b) { return a == b; }; break;
        case kOpNotEquals: compare = [](const Value& a, const Value& b) { return a != b; }; break;
        case kOpLess: compare = [](const Value& a, const Value& b) { return a < b; }; break;
        case kOpLessEq: compare = [](const Value& a, const Value& b) { return a <= b; }; break;
        case kOpGreater: compare = [](const Value& a, const Value& b) { return a > b; }; break;
        case kOpGreaterEq: compare = [](const Value& a, const Value& b) { return a >= b; }; break;
        default: throw Error("unsupported comparison operator");
    }
    return [left, right, compare](const Row& row) { return compare(left.get(row), right.get(row)); };
}

std::function<Value(const Row&)> assignment(const Fields& fields, const hsql::Expr& expr,
                                             const Column& target) {
    using namespace hsql;
    if (expr.type == kExprOperator && (expr.opType == kOpPlus || expr.opType == kOpMinus)) {
        auto left = bind_operand(fields, *expr.expr);
        auto right = bind_operand(fields, *expr.expr2);
        if (!left.is_int || !right.is_int || !target.is_int()) throw Error("type mismatch in SET");
        return [left, right, op = expr.opType](const Row& row) -> Value {
            int64_t a = std::get<int32_t>(left.get(row));
            int64_t b = std::get<int32_t>(right.get(row));
            const auto value = op == kOpPlus ? a + b : a - b;
            if (value < INT32_MIN || value > INT32_MAX) throw Error("INT out of range");
            return static_cast<int32_t>(value);
        };
    }
    auto operand = bind_operand(fields, expr);
    if (target.is_int() != operand.is_int) throw Error("type mismatch in SET");
    if (!operand.index && !operand.is_int && std::get<std::string>(operand.constant).size() > target.max_bytes)
        throw Error("string too long for " + target.name);
    return [operand](const Row& row) { return operand.get(row); };
}

}  // namespace minimax
