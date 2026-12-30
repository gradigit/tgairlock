# Linux development and test image for tgk (Ubuntu 24.04).
#   docker build -t tgk-linux-dev linux
#   docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD:/src" -w /src tgk-linux-dev \
#     sh -c "sh check.sh && sh native/build.sh"
FROM ubuntu:24.04 AS base
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      build-essential cmake ninja-build gperf zlib1g-dev libssl-dev \
      libsqlite3-dev libsimdjson-dev libfido2-dev \
      acl openssh-client python3 curl ca-certificates git \
    && rm -rf /var/lib/apt/lists/*

# OpenSSH's software security key (regress/misc/sk-dummy), for testing
# security-key signatures without hardware. Same version as the client.
FROM base AS skdummy
RUN curl -fsSL -o /tmp/openssh.tar.gz https://cdn.openbsd.org/pub/OpenBSD/OpenSSH/portable/openssh-9.6p1.tar.gz \
 && echo "910211c07255a8c5ad654391b40ee59800710dd8119dd5362de09385aa7a777c  /tmp/openssh.tar.gz" | sha256sum -c - \
 && tar -xzf /tmp/openssh.tar.gz -C /tmp && cd /tmp/openssh-9.6p1 \
 && ./configure --without-zlib-version-check >/dev/null \
 && make -j4 libssh.a openbsd-compat/libopenbsd-compat.a >/dev/null \
 && make regress/misc/sk-dummy/sk-dummy.so >/dev/null \
 && cp regress/misc/sk-dummy/sk-dummy.so /usr/local/lib/

FROM base
COPY --from=skdummy /usr/local/lib/sk-dummy.so /usr/local/lib/sk-dummy.so
