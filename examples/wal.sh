#!/usr/bin/env bash
set -euo pipefail
bin=${1:-./build/minimaxdb}
db=$(mktemp -d)
trap 'rm -rf -- "$db"' EXIT

# 3000 字节的字符串使每个数据页只能容纳一行。
printf -v payload '%03000d' 0
{
    echo 'BEGIN; CREATE TABLE wide (id INT, payload VARCHAR(3000));'
    for ((i=0; i<32; ++i)); do
        printf "INSERT INTO wide VALUES (%d,'%s');\n" "$i" "$payload"
    done
    echo 'COMMIT;'
} | "$bin" --db "$db" > /dev/null

printf 'wide.tbl bytes=%s\n' "$(wc -c < "$db/wide.tbl")"
for sql in 'UPDATE wide SET id=100 WHERE id=10;' \
           'UPDATE wide SET id=id+1;' \
           'UPDATE wide SET id=0 WHERE id=-1;'; do
    echo "$sql"
    "$bin" --db "$db" --stats -c "$sql"
done
