# SPDX-License-Identifier: MIT
# LumaBridge — multi-stage build: compile the engine, ship a slim runtime.
FROM ubuntu:24.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential cmake zlib1g-dev ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY engine/ engine/
# Add ONNX support with:
#   docker build --build-arg WITH_ONNX=ON --build-arg ONNXRUNTIME_DIR=/opt/onnxruntime .
ARG WITH_ONNX=OFF
ARG ONNXRUNTIME_DIR=""
RUN cmake -S engine -B build -DCMAKE_BUILD_TYPE=Release \
      -DLUMABRIDGE_WITH_ONNX=${WITH_ONNX} ${ONNXRUNTIME_DIR:+-DONNXRUNTIME_DIR=${ONNXRUNTIME_DIR}} \
    && cmake --build build -j"$(nproc)" \
    && ./build/lumabridge selftest

FROM ubuntu:24.04
# ffmpeg >= 5.1 with libx265 + prores_ks is required for video (Ubuntu 24.04 ships 6.1)
RUN apt-get update && apt-get install -y --no-install-recommends \
      zlib1g ffmpeg ca-certificates tini curl \
    && rm -rf /var/lib/apt/lists/* \
    && useradd -m -u 1000 lumabridge
COPY --from=build /src/build/lumabridge /usr/local/bin/lumabridge
USER lumabridge
WORKDIR /data
VOLUME ["/data"]
EXPOSE 8099
# The container listens on all interfaces, so an API token is REQUIRED:
#   docker run -e LUMABRIDGE_TOKEN=... ...
HEALTHCHECK --interval=30s --timeout=3s --start-period=5s \
  CMD curl -fsS http://127.0.0.1:8099/api/health || exit 1
ENTRYPOINT ["/usr/bin/tini", "--"]
CMD ["lumabridge", "serve", "--bind", "0.0.0.0", "--port", "8099", "--data-dir", "/data/jobs", "--retention-hours", "168"]
