#!/usr/bin/env bash
set -euo pipefail
binary=$1
examples=$2
db=$(mktemp -d)
trap 'rm -rf -- "$db"' EXIT

"$binary" --db "$db" --ast < "$examples/setup.sql" > "$db/ast.txt"
grep -q 'CreateStatement' "$db/ast.txt"
grep -q 'InsertStatement' "$db/ast.txt"
test ! -e "$db/student.tbl"
"$binary" --ast < "$examples/query.sql" > "$db/query-ast.txt"
grep -q 'Join Table' "$db/query-ast.txt"

# 两次独立启动，验证文件中的表结构和数据均可恢复。
"$binary" --db "$db" < "$examples/setup.sql"
"$binary" --db "$db" < "$examples/query.sql" > "$db/result.txt"
diff -u - "$db/result.txt" <<'EXPECTED'
id | name | score
1 | Alice | 85
2 | Bob | 55
3 | Chen | 92
4 | Dora | 72
(4 rows)
name
Chen
Alice
Dora
(3 rows)
name | course | score
Chen | Algorithms | 92
Alice | Databases | 85
Alice | Systems | 85
(3 rows)
EXPECTED

"$binary" --db "$db" < "$examples/reports.sql" > "$db/reports"
"$binary" --db "$db" --no-opt < "$examples/reports.sql" > "$db/reports-baseline"
diff -u "$db/reports" "$db/reports-baseline"
diff -u - "$db/reports" <<'EXPECTED'
course | students | lowest | highest | total_score | mean_score
Algorithms | 1 | 92 | 92 | 92 | 92
Systems | 1 | 85 | 85 | 85 | 85
Databases | 2 | 55 | 85 | 140 | 70
(3 rows)
course | mean_score
Algorithms | 92
Systems | 85
(2 rows)
name | courses
Alice | 2
Bob | 1
Chen | 1
Dora | 0
(4 rows)
name
Dora
(1 rows)
course
Databases
Systems
(2 rows)
EXPECTED

if "$binary" --db "$db" -c "SELECT missing FROM student" 2> "$db/error.txt"; then
    exit 1
fi
grep -q 'unknown column' "$db/error.txt"

"$binary" --db "$db" < "$examples/changes.sql"
"$binary" --db "$db" --plan --stats --pages 2 < "$examples/trace.sql" > "$db/optimized"
"$binary" --db "$db" --plan --no-opt < "$examples/trace.sql" > "$db/baseline"
grep -q 'IndexScan.*Filter.*HashJoin' "$db/optimized"
grep -q 'BufferPool hits=' "$db/optimized"
grep -q 'NestedLoopJoin' "$db/baseline"
diff -u <(sed '/^Plan:/d; /^BufferPool /d' "$db/optimized") <(sed '/^Plan:/d' "$db/baseline")
grep -q '^(2 rows)' "$db/optimized"

"$binary" --ast -c "BEGIN; COMMIT; ROLLBACK;" > "$db/tx-ast"
grep -q 'ROLLBACK' "$db/tx-ast"
if "$binary" --db "$db" -c "BEGIN; DELETE FROM student;" 2> "$db/unfinished"; then
    exit 1
fi
grep -q 'unfinished transaction' "$db/unfinished"
"$binary" --db "$db" -c "BEGIN; DELETE FROM student; ROLLBACK; SELECT * FROM student;" > "$db/rollback"
grep -q '^(4 rows)' "$db/rollback"

# Independent CLI processes must serialize each read-modify-write.
"$binary" --db "$db" -c "CREATE TABLE counter (n INT); INSERT INTO counter VALUES (0);"
pids=()
for i in 1 2 3 4; do
    "$binary" --db "$db" -c "UPDATE counter SET n=n+1; UPDATE counter SET n=n+1;" &
    pids+=("$!")
done
for pid in "${pids[@]}"; do
    wait "$pid"
done
"$binary" --db "$db" -c "SELECT n FROM counter;" > "$db/count"
grep -qx '8' "$db/count"

"$binary" --db "$db" < "$examples/transactions.sql" > "$db/transfer"
"$binary" --db "$db" -c "SELECT * FROM wallet; SELECT * FROM savings;" > "$db/balances"
diff -u - "$db/balances" <<'EXPECTED'
balance
90
(1 rows)
balance
30
(1 rows)
EXPECTED
