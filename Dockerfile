# syntax=docker/dockerfile:1

# Build the dependency-free C++17/20 console and numerical core.
FROM gcc:12-bookworm AS builder
WORKDIR /build
COPY src/ ./src/
RUN g++ -std=c++20 -O3 -ffast-math -fno-finite-math-only \
    -static-libstdc++ -static-libgcc \
    -Wall -Wextra -Wno-unused-parameter \
    -o /out/flow-console src/main.cpp

# Small runtime image; the solver and HTTP server are one statically
# C++-runtime-linked executable.
FROM debian:bookworm-slim AS runtime
WORKDIR /app
COPY --from=builder /out/flow-console /usr/local/bin/flow-console
COPY web/ ./web/
RUN mkdir -p /data && chown nobody:nogroup /data
ENV PORT=8080 \
    WEB_ROOT=/app/web \
    STATE_FILE=/data/state.bin
EXPOSE 8080
VOLUME ["/data"]
ENTRYPOINT ["/usr/local/bin/flow-console", "serve"]
