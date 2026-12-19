#include "aggregate.h"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace minimax {
namespace {
using Error = std::runtime_error;

struct State {
    int64_t count = 0;
    int64_t sum = 0;
    Value extreme = std::monostate{};
    std::set<Value> seen;

    void add(const Aggregate& spec, const Row& row) {
        if (spec.column) {
            const auto& v = row.at(*spec.column);
            if (std::holds_alternative<std::monostate>(v)) return;
            if (spec.distinct && !seen.insert(v).second) return;
            if (spec.function == "sum" || spec.function == "avg") {
                int64_t n = std::get<int32_t>(v);
                if ((n > 0 && sum > INT64_MAX - n) || (n < 0 && sum < INT64_MIN - n))
                    throw Error("aggregate sum out of range");
                sum += n;
            } else if (spec.function == "min" && (!count || v < extreme)) extreme = v;
            else if (spec.function == "max" && (!count || v > extreme)) extreme = v;
        }
        ++count;
    }

    Value finish(const Aggregate& spec) const {
        if (spec.function == "count") return count;
        if (!count) return std::monostate{};
        if (spec.function == "avg") return static_cast<double>(sum) / count;
        if (spec.function == "sum") return sum;
        return extreme;
    }
};

class GroupAggregate final : public Operator {
public:
    GroupAggregate(Plan input, const std::vector<size_t>& keys, std::vector<Aggregate> functions)
        : functions_(std::move(functions)) {
        // 无 GROUP BY 时即便输入为空也存在一个全局组。
        if (keys.empty()) groups_.try_emplace(Row{}, functions_.size());
        Row row;
        while (input->next(row)) {
            Row key;
            for (auto index : keys) key.push_back(row.at(index));
            auto& states = groups_.try_emplace(std::move(key), functions_.size()).first->second;
            for (size_t i = 0; i < states.size(); ++i) states[i].add(functions_[i], row);
        }
    }

    bool next(Row& row) override {
        if (groups_.empty()) return false;
        auto group = groups_.extract(groups_.begin());
        row = std::move(group.key());
        for (size_t i = 0; i < functions_.size(); ++i)
            row.push_back(group.mapped()[i].finish(functions_[i]));
        return true;
    }
private:
    std::vector<Aggregate> functions_;
    std::map<Row, std::vector<State>> groups_;
};
}  // namespace

Grouping::Grouping(const Fields& fields, const hsql::SelectStatement& stmt) : fields_(fields) {
    for (auto* item : *stmt.selectList)
        if (item->type == hsql::kExprFunctionRef) active_ = true;
    if (stmt.groupBy) {
        active_ = true;
        if (stmt.groupBy->columns)
            for (auto* key : *stmt.groupBy->columns) keys_.push_back(resolve(fields, *key));
        if (stmt.groupBy->having)
            having_ = bind_condition(*stmt.groupBy->having, [&](const hsql::Expr& e) { return operand(e); });
    }
}

size_t Grouping::bind(const hsql::Expr& expr) {
    if (!active_) return resolve(fields_, expr);
    if (expr.type == hsql::kExprColumnRef) {
        auto column = resolve(fields_, expr);
        auto found = std::find(keys_.begin(), keys_.end(), column);
        if (found == keys_.end()) throw Error("column must appear in GROUP BY: " + std::string(expr.name));
        return found - keys_.begin();
    }
    if (expr.type != hsql::kExprFunctionRef || expr.schema || expr.windowDescription ||
        !expr.exprList || expr.exprList->size() != 1) throw Error("expected a group key or aggregate");
    auto name = identifier(expr.name);
    if (name != "count" && name != "sum" && name != "avg" && name != "min" && name != "max")
        throw Error("unsupported aggregate: " + name);
    const auto& arg = *expr.exprList->front();
    std::optional<size_t> column;
    std::string label = "*";
    if (arg.type == hsql::kExprStar) {
        if (name != "count" || expr.distinct || arg.table) throw Error("only COUNT(*) accepts star");
    } else {
        column = resolve(fields_, arg);
        if ((name == "sum" || name == "avg") && !fields_[*column].column.is_int())
            throw Error(name + " requires an INT column");
        label = (arg.table ? identifier(arg.table) + "." : "") + identifier(arg.name);
    }
    for (size_t i = 0; i < functions_.size(); ++i) {
        const auto& f = functions_[i];
        if (f.function == name && f.column == column && f.distinct == expr.distinct)
            return keys_.size() + i;
    }
    functions_.push_back({name, column, expr.distinct,
                          name + "(" + (expr.distinct ? "distinct " : "") + label + ")"});
    return keys_.size() + functions_.size() - 1;
}

std::string Grouping::label(size_t index) const {
    if (index < keys_.size()) return fields_.at(keys_[index]).column.name;
    return functions_.at(index - keys_.size()).label;
}

Operand Grouping::operand(const hsql::Expr& expr) {
    if (expr.type == hsql::kExprLiteralFloat) return {std::nullopt, expr.fval, true};
    if (expr.type == hsql::kExprLiteralInt && !expr.isBoolLiteral)
        return {std::nullopt, int64_t(expr.ival), true};
    if (expr.type == hsql::kExprOperator && expr.opType == hsql::kOpUnaryMinus && expr.expr &&
        expr.expr->type == hsql::kExprLiteralFloat) return {std::nullopt, -expr.expr->fval, true};
    if (expr.type == hsql::kExprLiteralString || expr.type == hsql::kExprOperator)
        return {std::nullopt, literal(expr), expr.type != hsql::kExprLiteralString};
    auto index = bind(expr);
    if (index < keys_.size()) return {index, {}, fields_[keys_[index]].column.is_int()};
    const auto& spec = functions_[index - keys_.size()];
    return {index, {}, spec.function == "count" || fields_.at(*spec.column).column.is_int()};
}

Plan Grouping::apply(Plan input, std::string& plan) const {
    if (!active_) return input;
    plan += " -> GroupAggregate";
    Plan result = std::make_unique<GroupAggregate>(std::move(input), keys_, functions_);
    if (having_) {
        plan += " -> Having";
        result = filter(std::move(result), having_);
    }
    return result;
}
}  // namespace minimax
