# Implementacao C++

## Arquivos de dados

Coloque o dataset oficial em:

```text
resources/references.json.gz
```

Os arquivos `resources/mcc_risk.json` e `resources/normalization.json` ja estao
incluidos. Durante o build, o dataset gzipado e convertido para
`/data/references.bin`, um indice compacto usado pelas duas instancias da API.

## Executar

```sh
docker compose up --build
```

A API fica disponivel em `http://localhost:9999`.

```sh
curl http://localhost:9999/ready
curl -X POST http://localhost:9999/fraud-score \
  -H 'content-type: application/json' \
  --data-binary @tests/legit-request.json
```

## Estrutura

- `src/main.cpp`: parser JSON, vetorizacao, IVF com 2048 clusters e caixas
  delimitadoras, servidor HTTP e pre-processador.
- `Dockerfile`: compila o binario e gera o indice durante o build.
- `docker-compose.yml`: duas APIs e HAProxy round-robin.
- `haproxy.cfg`: configuracao do load balancer.

Para a submissao, publique a imagem gerada para `linux/amd64` e substitua
`build: .` no `docker-compose.yml` pelo nome da imagem publica.

## Clusters IVF exatos

O pre-processamento quantiza as 14 dimensoes para `int16`, ordena as
referencias por uma projecao espacial e divide o indice em 2048 clusters.
Cada cluster armazena centroide e os valores minimo e maximo das 14 dimensoes.

Na consulta, o vetor JSON tambem e quantizado para `int16`. O cluster com
centroide mais proximo e escaneado primeiro. Os demais sao ordenados pela
menor distancia matematicamente possivel ate o payload. Um cluster so e
ignorado quando essa distancia e maior que a do quinto vizinho encontrado.
Portanto, a poda reduz trabalho sem transformar a busca em aproximada.

## Hot path

A consulta nao aloca memoria dentro do KNN: usa arrays fixos para os 2048
clusters e para o top 5. O parser mantem IDs e timestamps como `string_view`,
respostas validas sao pre-montadas e a vetorizacao ja produz `int16`.

No caminho comum, `known_merchants` usa 8 slots fixos sem alocacao. O dataset
local de 54.100 requisicoes e os exemplos usam no maximo 5. Payloads maiores
usam um vetor auxiliar para preservar o contrato da API sem overflow.
