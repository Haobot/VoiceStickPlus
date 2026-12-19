# syntax=docker/dockerfile:1

# ---- build ----
FROM golang:1.24-alpine AS build
WORKDIR /src
ENV CGO_ENABLED=0 GOOS=linux
COPY go.mod go.sum ./
RUN go mod download
COPY . .
RUN go build -trimpath -ldflags="-s -w" -o /out/voicestick-api .

# ---- runtime ----
FROM alpine:3.20
RUN adduser -D -u 10001 app
COPY --from=build /out/voicestick-api /usr/local/bin/voicestick-api
USER app
# 微信云托管要求容器监听端口与控制台「服务设置 → 监听端口」一致，默认 80。
EXPOSE 80
ENTRYPOINT ["/usr/local/bin/voicestick-api"]
