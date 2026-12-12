FROM mstorsjo/llvm-mingw:latest

RUN apt-get update \
    && apt-get install -y --no-install-recommends openssh-client \
    && rm -rf /var/lib/apt/lists/*

ARG CMAKE_VERSION=4.5.1

RUN set -eux; \
    case "$(dpkg --print-architecture)" in \
        amd64) CMAKE_ARCH=x86_64 ;; \
        arm64) CMAKE_ARCH=aarch64 ;; \
        *) echo "Unsupported architecture"; exit 1 ;; \
    esac; \
    wget -q \
      "https://cmake.org/files/v4.5/cmake-${CMAKE_VERSION}-linux-${CMAKE_ARCH}.tar.gz" \
      -O /tmp/cmake.tar.gz; \
    tar -xzf /tmp/cmake.tar.gz -C /opt; \
    ln -sf "/opt/cmake-${CMAKE_VERSION}-linux-${CMAKE_ARCH}/bin/cmake" /usr/local/bin/cmake; \
    ln -sf "/opt/cmake-${CMAKE_VERSION}-linux-${CMAKE_ARCH}/bin/ctest" /usr/local/bin/ctest; \
    ln -sf "/opt/cmake-${CMAKE_VERSION}-linux-${CMAKE_ARCH}/bin/cpack" /usr/local/bin/cpack; \
    rm /tmp/cmake.tar.gz

RUN cmake --version

ARG AVIUTL2_CLI_VERSION=0.11.3

RUN apt-get update && \
    apt-get install -y --no-install-recommends \
        ca-certificates \
        curl \
        python3 \
    && curl -fsSL \
        "https://github.com/sevenc-nanashi/aviutl2-cli/releases/download/${AVIUTL2_CLI_VERSION}/au2-v${AVIUTL2_CLI_VERSION}-x86_64-unknown-linux-gnu.tgz" \
        -o /tmp/au2.tgz \
    && tar -xzf /tmp/au2.tgz -C /usr/local/bin au2 \
    && chmod +x /usr/local/bin/au2 \
    && au2 --version \
    && rm -f /tmp/au2.tgz \
    && rm -rf /var/lib/apt/lists/*

RUN git config --system core.autocrlf input
