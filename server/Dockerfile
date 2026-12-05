FROM golang:1.23-alpine AS build
WORKDIR /src
COPY go.mod ./
COPY cmd ./cmd
COPY internal ./internal
COPY web ./web
RUN CGO_ENABLED=0 GOTOOLCHAIN=local GOPROXY=off go build -trimpath -ldflags='-s -w' -o /overedv-server ./cmd/overedv-server

FROM alpine:3.21
RUN addgroup -g 10001 overedv && adduser -D -H -u 10001 -G overedv overedv && mkdir /data && chown 10001:10001 /data
COPY --from=build /overedv-server /overedv-server
USER 10001:10001
EXPOSE 36100/tcp 36100/udp 36101/tcp
VOLUME /data
ENTRYPOINT ["/overedv-server"]
CMD ["-data-dir", "/data", "-http", "0.0.0.0:36101"]
