# OveredV multiplayer server

Independent MIT-licensed Go implementation of the psnr wire protocol, a private
Live Tactical Pilot Map, and an optional Python Discord webhook publisher.
All application assets are local. Go uses only the standard library; webhook
mode uses only Python's standard library. No accounts, hosted matchmaking,
GeoIP service, CDN, or Discord connection are required to play.

## Build and run offline

Use Go 1.23 or newer, including the system `/usr/bin/go`. No module download is
needed. From this directory:

```sh
GOTOOLCHAIN=local GOPROXY=off /usr/bin/go test -v -race ./...
GOTOOLCHAIN=local GOPROXY=off /usr/bin/go build -trimpath -o overedv-server ./cmd/overedv-server
./overedv-server -data-dir ./data -server-name 'OveredV Community'
```

If your build sandbox has a read-only home, prefix commands with
`GOCACHE=/tmp/overedv-go-cache`. The race detector needs a supported platform and
C compiler. Tests use real TCP/UDP sockets normally. If the OS denies socket
creation with EPERM/EACCES, they explicitly report and exercise the same handlers
using `net.Pipe`, an in-memory listener and bounded datagram transport. This
validates protocol logic but does not validate the host's network configuration.

TCP and UDP bind `:36100`; the map/API bind `127.0.0.1:36101`. The binary embeds
`web/index.html`; `-web-dir ./web` overrides the UI. Use `-http ''` to disable
HTTP entirely. SIGTERM/SIGINT close sockets and stop HTTP cleanly. Scores are
synchronously saved before successful acknowledgements, via temporary file,
fsync, atomic rename and directory fsync. Back up `data/scores.json`.

The server is designed for small VPS hosts: fixed stream buffers, bounded
connections, rooms, queues, rate-limit keys, boards and records. A small idle Go
process targets roughly 15 MB RSS; that is a budget target, not a measured
capacity guarantee. RAM increases with players, TLS, relay traffic and stored
scores. Race builds use much more memory. Optional Caddy/Python add overhead.
Use `GOMEMLIMIT=64MiB GOGC=50` for a modest Go heap target, and set
`-max-connections` for your host. A 1 GB VPS has ample room for a small community;
relay bandwidth and CPU must be sized for actual game traffic.

## Docker Compose

Docker builds need the referenced base images available locally or registry
access; application compilation performs no dependency downloads.

```sh
cp .env.example .env
# Edit .env: server name, domain, optional webhook credential.
chmod 600 .env
docker compose up -d --build overedv-server
docker compose logs --tail 20 overedv-server
curl http://127.0.0.1:36101/api/stats
```

The application image runs as UID/GID 10001. Compose drops capabilities, uses a
read-only root filesystem, stores scores in a named volume and publishes HTTP
on loopback. The score volume is initialized with application ownership by the
image. Do not use `docker compose down -v` unless you intend to erase scores.

Allow inbound **36100/TCP and 36100/UDP** in your host firewall and VPS firewall.
For example, if using UFW, `ufw allow 36100/tcp` and `ufw allow 36100/udp`.
Keep 36101 private. Forward both game protocols if hosting behind a router.
Point your client's custom psnr server at your host and port 36100.

## Domain and TLS

Create an A record for `play.overedv.example` pointing to your VPS (replace the
example domain). For HTTPS on the map/API, allow 80/TCP and 443/TCP, set
`OVEREDV_DOMAIN`, then:

```sh
docker compose --profile tls up -d
```

Caddy automatically obtains the website certificate and proxies HTTP to the
application over the private Compose network. Its logs are discarded to avoid
recording visitor addresses. Caddy's standard image does **not** terminate the
game's TCP or UDP transport. Do not point a raw psnr client at port 443.

For TLS on the psnr control socket, supply a certificate/key directly:

```sh
./overedv-server -tls-cert /path/to/fullchain.pem -tls-key /path/to/privkey.pem
```

In Compose, mount those PEMs read-only into the game container, ensure UID 10001
can read them, and add `-tls-cert /certs/fullchain.pem -tls-key /certs/privkey.pem`
to its command. Restart after certificate renewal. Configure the client's
`PS3_NET_TLS` settings and trusted server name according to its build. TLS is
minimum 1.2. With TLS enabled, plaintext control HELLO is refused. The inspected
C client opens **plaintext** fresh TCP sockets for relay stream legs, even when
control uses TLS; the server recognizes both on port 36100. UDP and raw stream
payloads therefore do not gain encryption from control TLS.

## Privacy and the live map

`-relay-only=true` is the default. HELLO_ACK, every room member endpoint and UDP
PROBE_REPLY use `198.18.((uid>>8)&255).(uid&255):3658`. The HELLO reply has only
an IP field, not a port. Every room join emits ROUTE with flags `0x03` to both
sides for each peer (and a self route for a newly created room). IP identifiers
remain unique among the 65,535 allocatable live user IDs. TCP/UDP relay is always
available. `-relay-only=false` intentionally publishes observed IPv4 endpoints.

The server never logs or persists client IP addresses, UDP endpoints, tokens or
sessions. Geolocation is a local lookup; only region labels and coordinates
rounded to a 2-degree grid enter telemetry state. Raw lookup input is discarded.
Live sockets and probed UDP destination addresses necessarily remain in memory
for delivery; in relay-only mode no extra real IP copy is kept in pilot state.
Rate-limit keys are process-random HMACs, bounded to 4,096 entries and reclaimed
after inactivity. Network peers, the VPS and any separately configured reverse
proxy can still observe transport source addresses. Disable access logs in your
own proxies. No per-pilot positions or IP fields appear in the public APIs.

Without a CSV, everyone appears at `Relay Region` (0°, 0°). Supply an optional
local file using `-geoip-csv /path/to/ip-blocks.csv`. You can generate a compact
city-stripped, 2°-snapped CSV from [DB-IP City Lite](https://db-ip.com/db/download/ip-to-city-lite)
(CC BY 4.0) with:

```sh
python3 scripts/build_geoip_csv.py dbip-city-lite-YYYY-MM.csv.gz geoip.csv
```

Accepted formats:

```csv
cidr,region,lat,lon
192.0.2.0/24,Example Sector,35.7,139.7
```

Or start/end IPv4 ranges:

```csv
start,end,region,lat,lon
198.51.100.0,198.51.100.255,Example Sector,-33.3,-71.1
```

Use one format per row; a header is optional. First matching row wins. Blank
lines and comment lines beginning with `#` are ignored. Coordinates must be
finite and in range; example coordinates round to (36,140) and (-34,-72).
Tables are loaded into RAM at startup; no geolocation results are written.
Mount your CSV read-only and add the flag when using Compose.

`GET /api/stats` provides server/version/privacy/uptime, pilot/room/match counts,
a room list, and board count. `GET /api/map` provides aggregate region counts.
An open room has spare slots and is not marked as a match; full rooms remain in
the room list. Open-room rings are attributed once to the owner's region.
`in_match` counts unique pilots across rooms. **The psnr protocol has no match
lifecycle opcode.** This server uses room flag bit `0x00000001` as an operator
convention by default. Use `-match-flag 0xMASK` for your title's actual flag, or
`-match-flag 0` to disable match inference. It cannot infer gameplay from opaque
relay bytes; verify your client's flag behavior before relying on match counts.
The UI polls both APIs every 15 seconds and marks stale telemetry on failures.
Its original schematic continent polygons and dark grid need no map service.

## Limits and security model

Defaults: 512 total TCP sockets; 32 active sockets and 32 accepts/second per
source IP; 60 control/HTTP requests/second per IP; 240 UDP packets/second per IP.
Flags: `-max-connections`, `-connections-per-ip`, `-requests-per-second`,
`-udp-per-second`. Limits use one-second windows, not connection identity.
Reverse-proxy requests are limited by the proxy's source address; forwarded
headers are deliberately not trusted. Configure HTTP rate limits at your proxy
if needed. Allow capacity for players sharing a NAT and for relay legs.

Control idle timeout is 90 seconds (the C client heartbeats every 20 seconds).
Initial handshakes take at most 10 seconds, writes at most 5 seconds. Stream
offers expire after 10 seconds; established streams close after 90 seconds of
idle I/O. Both relay endpoints must share a room. UDP requires the random HELLO
token, the control source IP, a successful probe and the probed source endpoint;
datagrams over 1,500 bytes are dropped. At most eight relay streams per pilot
and 128 globally are allowed. Disconnect, kick or room leave closes associated
streams. Slow consumers have a 128 KiB outbound queue cap.

HELLO is anonymous, names are unique per title while online, and optional session
blobs are structurally accepted but are **not** sign-in credentials here. Token
authentication authorizes relay traffic for a live connection; it does not
prove account ownership. Scores are keyed by title/board/name and keep the best
signed 64-bit score (order 0: descending, 1: ascending). There is no anti-cheat,
account recovery or claim to official service authentication. Protect host
access and score backups as you would any community server.

## Optional Discord

See [discord-bot/README.md](discord-bot/README.md). Set a webhook URL privately in
`.env`, then `docker compose --profile discord up -d`. Python polls the local API
and edits one webhook message. No pip packages or Discord Gateway connection are
needed. The Compose state is a temporary filesystem: to reuse a message across
container recreation, set `DISCORD_MESSAGE_ID` or mount a private writable state
directory owned by UID 10001. This feature alone sends aggregate data to Discord.

## Protocol provenance and validation

New server code was written from the observable protocol contract in psnr.h,
psnr.c and the C matching/score callers. No existing server implementation,
proprietary game code, assets or SDK headers were copied. This is an independent
protocol implementation, not a claim of a two-person legal clean-room process.
All new files in this directory are under [MIT](LICENSE).

See [PROTOCOL.md](PROTOCOL.md) for byte layouts, pushes and error values. Tests
cover framing, HELLO, privacy endpoints and route bits, rooms and permissions,
leaderboard restart persistence and failure, UDP relay membership/token/size
checks, TCP bidirectional streams, TLS with raw relay legs, timeouts, limits,
HTTP aggregates and coordinate rounding. End-to-end gameplay and production
network/firewall behavior still require testing with a real game client.
