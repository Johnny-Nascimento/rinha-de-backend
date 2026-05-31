FROM gcc:14-bookworm AS build
RUN apt-get update && apt-get install -y --no-install-recommends cmake zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt .
COPY src ./src
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build --parallel
COPY resources /resources
RUN mkdir /data \
    && if [ -f /resources/references.json.gz ]; then \
         build/rinha preprocess /resources/references.json.gz /data/references.bin; \
       else \
         echo "resources/references.json.gz ausente: imagem criada sem indice"; \
       fi

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends zlib1g \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/build/rinha /usr/local/bin/rinha
COPY --from=build /resources/normalization.json /resources/normalization.json
COPY --from=build /resources/mcc_risk.json /resources/mcc_risk.json
COPY --from=build /data /data
ENTRYPOINT ["rinha"]
