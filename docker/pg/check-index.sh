#!/bin/bash
cd "$(dirname "$0")" || exit 1
PSQL="docker exec pg psql -U postgres -d game"

echo "=== 强制不用 seq scan，看 GIN 索引是否可用"
$PSQL -c "SET enable_seqscan = off; EXPLAIN SELECT uid FROM role WHERE data @> '{\"vip\": true}';"

echo "=== role 表结构"
docker exec pg psql -U postgres -d game -c "\d role"

echo "=== 索引清单"
$PSQL -c "select tablename, indexname, indexdef from pg_indexes where schemaname = 'public' order by tablename, indexname;"
