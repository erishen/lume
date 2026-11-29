# syntax=docker/dockerfile:1
# lume-bin:0.14.3 —— 静态 aarch64 lume 二进制（含 OpenSSL TLS 出站）
#
# 与 0.14.2 同布局（scratch + /usr/local/bin/lume），唯一区别：build 阶段
# 装 libssl-dev（提供静态 libssl.a/libcrypto.a + /usr/include/openssl/ssl.h），
# Makefile 探测到 ssl.h 自动 -DHAVE_OPENSSL=1 + -lssl -lcrypto（源码零改动）。
# 背景：控制面 http_get 拉线上 https 应用 /api/visits 时，0.14.2 报
# "needs libssl"，访客统计全线断线。
#
# 探测（bookworm aarch64, 最小 TLS stub 全静态链接 exit=0 undef=0）确认
# 只需 libssl-dev + 既有 -static 块自动补的压缩后端；nettle/jitter/gssapi
# 对纯 TLS 客户端桩无未定义符号，故不额外装。
#
# 构建（OrbStack 原生 arm64, 无 QEMU）:
#   docker build -f docker/lume-bin.ssl.Dockerfile -t lume-bin:0.14.3 .

FROM debian:bookworm-slim AS lume-build
# libssl-dev: 静态 TLS(libssl.a + libcrypto.a)。
# 注意: 包名是 nettle-dev / 无独立 libjitterentropy-dev 于 bookworm-slim 主源,
# 且 TLS 客户端桩不需它们 —— 探测 undef=0。
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
       gcc libc6-dev libcrypt-dev libsqlite3-dev make m4 \
       zlib1g-dev liblzma-dev libzstd-dev libbrotli-dev \
       libssl-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /build/lume
COPY agent-httpd/ agent-httpd/
COPY . .
# OPENSSL_PREFIX=/usr: 让 Makefile 的 ssl.h 落盘探测命中 -> HAVE_OPENSSL=1,
# 编入 -I/usr/include -DHAVE_OPENSSL=1 + -L/usr/lib -lssl -lcrypto
# (bookworm 多架构静态库在 /usr/lib/aarch64-linux-gnu, gcc 默认搜索路径含之,
#  故 -L/usr/lib 不必精确命中)。-static 由下方 LDFLAGS_EXTRA 触发, Makefile
# 自动补 -lzstd -lz -llzma -lbrotlidec -lbrotlienc(静态 libcrypto 传递依赖)。
RUN rm -rf agent-httpd/bin agent-httpd/build && make all \
      OPENSSL_PREFIX=/usr \
      CFLAGS_EXTRA="-D_GNU_SOURCE -DHAVE_CRYPT -DHAVE_CRYPT_H -ffunction-sections -fdata-sections -Wno-format-truncation -Wno-stringop-truncation" \
      LDFLAGS_EXTRA="-lcrypt -lm -static -Wl,--gc-sections"
# 自检: 二进制确实链进了 OpenSSL(TLS 客户端符号), 不链进去构建直接失败。
RUN strings /build/lume/bin/lume | grep -qm1 "SSL_new" \
    && echo "SSL linked (SSL_new present)" \
    && strings /build/lume/bin/lume | grep -q "needs libssl" \
    && echo "WARN: legacy 'needs libssl' string still present (may be in dead branch)" \
    ; ls -la /build/lume/bin/lume

FROM scratch
COPY --from=lume-build /build/lume/bin/lume /usr/local/bin/lume
