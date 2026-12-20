#!/bin/bash
# 开发期一键重建：删容器 + 删数据卷 + 重新初始化
# 用法: ./reset.sh
set -u

cd "$(dirname "$0")" || exit 1

echo "=== down -v（会删掉 pgdata 卷里的所有数据）"
docker compose -f docker-compose.slg.yml down -v 2>&1 | grep -v '^$' || true

echo "=== up -d"
docker compose -f docker-compose.slg.yml up -d slg-pg 2>&1 | tail -3

echo "=== 等 healthy"
for i in $(seq 1 40); do
  st=$(docker inspect --format '{{.State.Health.Status}}' slg-pg 2>/dev/null)
  if [ "$st" = "healthy" ]; then
    echo "  healthy（约 $((i*2)) 秒）"
    break
  fi
  sleep 2
done

echo
echo "=== 表"
docker exec slg-pg psql -U postgres -d game -c '\dt'

echo "=== 行数"
docker exec slg-pg psql -U postgres -d game -c \
  "select 'roles' as table, count(*) from roles union all select 'cities', count(*) from cities;"

echo
echo "就绪：docker compose exec pg psql -U postgres -d game"
