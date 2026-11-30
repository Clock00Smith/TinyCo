# syntax=docker/dockerfile:1

# ---------------------------------------------------------------- 构建阶段
FROM ubuntu:24.04 AS builder
ARG DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential cmake pkg-config \
      protobuf-compiler libprotobuf-dev \
      libssl-dev libpqxx-dev libpq-dev rapidjson-dev \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

# 只编服务入口，测试/示例不参与镜像构建
RUN cmake -B build -DCMAKE_BUILD_TYPE=Release \
 && cmake --build build -j"$(nproc)" --target slg_ws

# ---------------------------------------------------------------- 运行阶段
FROM ubuntu:24.04
ARG DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
      libprotobuf32t64 libpqxx-7.8t64 libpq5 libssl3t64 libstdc++6 ca-certificates \
 && rm -rf /var/lib/apt/lists/*

# 目录布局要和宿主机一致：程序在 build/ 下，配置在旁边的 conf/，
# 代码里读的是 "../conf/map.json"。
WORKDIR /app/build
COPY --from=builder /src/build/slg_ws /app/build/slg_ws
COPY --from=builder /src/conf /app/conf

ENV TINYCO_WS_IP=0.0.0.0 \
    TINYCO_WS_PORT=8081 \
    TINYCO_PG_DSN="host=slg-pg port=5432 dbname=game user=postgres password=dev" \
    TZ=Asia/Shanghai

EXPOSE 8081
ENTRYPOINT ["/app/build/slg_ws"]
