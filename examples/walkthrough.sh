#!/usr/bin/env bash
set -euo pipefail
binary=${1:-./build/minimaxdb}
examples=$(dirname "$0")
db=$(mktemp -d)
trap 'rm -rf -- "$db"' EXIT

echo '1. Create tables, update Bob, remove one enrollment and index scores'
"$binary" --db "$db" < "$examples/setup.sql"
"$binary" --db "$db" < "$examples/changes.sql"
"$binary" --db "$db" -c 'SELECT * FROM student ORDER BY id;'
echo '2. Show the parsed query'
"$binary" --ast < "$examples/trace.sql"
echo '3. Baseline: scan both tables, then filter'
"$binary" --db "$db" --no-opt --plan --stats < "$examples/trace.sql"
echo '4. Optimized: range scan, filter and hash join'
"$binary" --db "$db" --plan --stats < "$examples/trace.sql"
echo '5. Reuse the same pages twice in one process'
"$binary" --db "$db" --plan --stats -c 'SELECT name FROM student WHERE score = 85; SELECT name FROM student WHERE score = 85;'
