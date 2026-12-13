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
