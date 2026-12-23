# syntax=docker/dockerfile:1
#
# tessera.limilind.com: the viewer built with Emscripten, served by a small prism server. The context is
# the root of the repository:
#   docker build -f web/Dockerfile -t tessera .

# ---------- the page (C++ to WebAssembly) ----------
FROM emscripten/emsdk:7.0.1 AS page
RUN pip3 install --break-system-packages --no-cache-dir cmake ninja
WORKDIR /src
COPY CMakeLists.txt LICENSE ./
COPY cmake/ cmake/
COPY src/ src/
COPY examples/ examples/
# Not web/ whole: a change to the server need not build the page again.
COPY web/credits.html web/favicon.svg web/fonts-license.txt web/index.html web/site.cmake web/worker_pre.js web/
COPY web/fonts/ web/fonts/
ARG TESSERA_WEB_HEIGHTS=https://limilind-public.s3.eu-north-1.amazonaws.com/tessera/norway-dtm10-20261219
RUN --mount=type=cache,target=/root/.cache/cmake-dep \
    emcmake cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMDEP_LOCKED=ON -DTESSERA_WEB_HEIGHTS="$TESSERA_WEB_HEIGHTS" \
 && cmake --build /build

# ---------- the server ----------
FROM ubuntu:24.04 AS server
ENV DEBIAN_FRONTEND=noninteractive CC=gcc-14 CXX=g++-14
RUN apt-get update && apt-get install -y --no-install-recommends \
      g++-14 ninja-build git ca-certificates python3-pip \
 && pip3 install --break-system-packages cmake \
 && rm -rf /var/lib/apt/lists/*
COPY web/server/ /src/server/
RUN --mount=type=cache,target=/root/.cache/cmake-dep \
    cmake -S /src/server -B /build -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMDEP_LOCKED=ON \
      -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" \
 && cmake --build /build --target tessera_server

# ---------- what runs ----------
FROM ubuntu:24.04
ENV TESSERA_SITE=/app/site TESSERA_HOST=0.0.0.0 TESSERA_PORT=8080
COPY --from=server /build/tessera_server /usr/local/bin/tessera_server
COPY --from=page   /build/site           /app/site
RUN useradd --system --uid 10001 --user-group app
USER app
EXPOSE 8080
ENTRYPOINT ["/usr/local/bin/tessera_server"]
