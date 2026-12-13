#!/usr/bin/env bash
set -euo pipefail
binary=${1:-./build/minimaxdb}
examples=$(dirname "$0")
db=$(mktemp -d)
trap 'rm -rf -- "$db"' EXIT

echo '1. Show AST'
"$binary" --ast < "$examples/query.sql"
echo '2. Create and populate two tables'
"$binary" --db "$db" < "$examples/setup.sql"
echo '3. Start a new process and query the stored records'
"$binary" --db "$db" < "$examples/query.sql"
