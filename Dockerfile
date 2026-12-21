FROM ubuntu:26.04

ENV DEBIAN_FRONTEND=noninteractive

RUN sed -i -E 's#https?://(archive|security)\.ubuntu\.com/ubuntu/?#http://mirrors.pku.edu.cn/ubuntu/#g' /etc/apt/sources.list.d/ubuntu.sources

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    ninja-build \
    git \
    pkg-config \
    python3 \
    gdb \
    ca-certificates \
    llvm \
    llvm-dev \
    clang \
    libclang-dev \
    clang-tools \
    lld \
    zlib1g-dev \
    libzstd-dev \
    libxml2-dev \
    libedit-dev \
    libcurl4-openssl-dev \
    nlohmann-json3-dev \
    libgtest-dev \
    cppcheck \
    graphviz \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
CMD ["/bin/bash"]
