#!/bin/bash
# 演示混合模型：热字段列 vs JSONB，各自该在什么场景用
cd "$(dirname "$0")" || exit 1

PSQL="docker exec pg psql -U postgres -d game"

echo "=== 1) 原子扣资源（列存的理由）"
$PSQL -c "UPDATE role SET balance = balance - 100 WHERE uid = 10086 AND balance >= 100 RETURNING uid, balance;"

echo "=== 2) 扣不动的时候（余额不足，0 行受影响，不会写出负数）"
$PSQL -c "UPDATE role SET balance = balance - 999999999999999 WHERE uid = 10087 AND balance >= 999999999999999 RETURNING uid, balance;"

echo "=== 3) 排行榜：按列排序，走索引"
$PSQL -c "SELECT uid, nick_name, level, exp FROM role ORDER BY level DESC, exp DESC;"

echo "=== 4) JSONB 里取字段"
$PSQL -c "SELECT uid, data->>'vip' AS vip, data->'settings'->>'lang' AS lang FROM role;"

echo "=== 5) 按 JSONB 内容筛（走 GIN 索引）"
$PSQL -c "SELECT uid, nick_name FROM role WHERE data @> '{\"vip\": true}';"

echo "=== 6) 只改 JSONB 里一个字段，不整块覆盖"
$PSQL -c "UPDATE role SET data = jsonb_set(data, '{settings,lang}', '\"ja\"') WHERE uid = 10086 RETURNING uid, data->'settings';"

echo "=== 7) 关联查询：一个人和他的城"
$PSQL -c "SELECT r.uid, r.nick_name, c.city_id, c.name, c.level FROM role r JOIN role_city c ON c.uid = r.uid ORDER BY r.uid, c.city_id;"

echo "=== 8) 表达式索引能用上吗？（EXPLAIN）"
$PSQL -c "EXPLAIN SELECT uid FROM role WHERE data @> '{\"vip\": true}';"
