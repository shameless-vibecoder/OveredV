# psnr wire contract

All integers are big-endian. `blob` means `length:u16 | bytes[length]`;
`fixed[N]` is N bytes padded with zeroes. IDs and counters are unsigned unless
specified. This document describes the implementation and the inspected C
client/callers, including the relay's separate sockets.

TCP frame: `type:u8 | length:u16 | payload[length]`. Length excludes the three
header bytes. Requests and replies begin their payload with `req:u32`; pushes
`0xA0..0xAF` have **no request ID**. Reply request IDs echo the request unchanged.
The layouts below exclude request IDs. Maximum frame payload is 65,535 bytes.
Unknown/malformed operations return ERROR. Unauthenticated regular requests
return NO_HELLO. All room and board access is scoped to the HELLO title ID.

| Request | Body | Reply and body |
|---|---|---|
| HELLO `01` | comm_id:fixed[12], online_id:fixed[16], p2p_port:u16, optionally session:blob | HELLO_ACK `81`: user:u32, public_ip:bytes[4], token:u32, flags:u8 (bit0 = relay available) |
| HEARTBEAT `02` | empty | OK `93`: empty |
| CREATE_ROOM `10` | max:u8, flags:u32, external:blob, internal:blob, member_data:blob | ROOM_JOINED `90` (below) |
| SEARCH_ROOMS `11` | offset:u16 (zero-based), limit:u16 | ROOM_LIST `91`: total:u16, count:u16, entries[count] |
| JOIN_ROOM `12` | room:u64, member_data:blob | ROOM_JOINED `90` |
| LEAVE_ROOM `13` | room:u64 | OK `93` |
| SET_ROOM_DATA `14` | room:u64, which:u8, data:blob | OK `93` |
| ROOM_MESSAGE `15` | room:u64, target_member:u16 (0=broadcast), message:blob | OK `93` |
| KICK_MEMBER `16` | room:u64, target_member:u16 | OK `93` |
| QUERY_PRESENCE `17` | count:u8 (<=64), names:fixed[16][count] | PRESENCE_LIST `97`: count:u8, entries[count] (`name:fixed[16], status:u8 (0=offline,1=online,2=in_room,3=in_match), room:u64, cur:u8, max:u8`) |
| SEND_INVITE `18` | target_name:fixed[16], room:u64, payload:blob (<=256) | OK `93` (pushes INVITE_RECEIVED `A8` to target if online) |
| RECORD_SCORE `20` | board:u32, order:u8 (0=higher, 1=lower), score:s64, comment:blob | SCORE_RECORDED `B0`: current_rank:u32 |
| GET_RANKING `21` | board:u32, start:u32 (one-based), count:u16 | RANKING `B1` (below) |
| GET_RANKING_BY_ID `22` | board:u32, count:u16, names:fixed[16][count] | RANKING `B1`, in requested-name order; missing entries have rank=0 |
| STREAM_CONNECT `30` | from_user:u32, token:u32, to_user:u32, vport:u16 | STREAM_READY `96`: empty, after acceptance |
| STREAM_ACCEPT `31` | user:u32, token:u32, stream:u32 | STREAM_READY `96`: empty |

ROOM_JOINED: `room:u64 | me:u16 | owner_member:u16 | max:u8 | flags:u32 |
external:blob | internal:blob | member_count:u8 | members[member_count]`.

Member: `member:u16 | user:u32 | name:fixed[16] | ip:bytes[4] | port:u16 |
is_owner:u8 | member_data:blob`.

Room list entry: `room:u64 | owner_name:fixed[16] | current:u8 | max:u8 |
flags:u32 | external:blob`. A nonempty ROOM_LIST ends with two zero padding
bytes: the inspected C on_search parser checks for 34 available bytes before
reading an entry whose fixed size is 32. It ignores these trailing bytes; they
ensure the final room is visible even with an empty external blob.

Attribute blobs contain concatenated `id:u16 | kind:u8 | value` entries; kind 0
has `value:u32`, kind 1 has `value:blob`. External/internal updates carry the
complete replacement blob (the C caller merges attributes before sending).
SET_ROOM_DATA which 0=external, 1=internal, 2=flags (exactly four data bytes).
Only the owner may update room data or kick another member. On departure, the
lowest remaining member ID becomes owner. Empty rooms are removed. A connection
may occupy up to eight rooms. Room member IDs are local to each room.

RANKING: `total_records:u32 | count:u16 | entries[count]`.
Entry: `rank:u32 | name:fixed[16] | score:s64 | comment:blob | unix_seconds:u64`.
Comments are at most 63 bytes. Queries return at most 100 entries. Scores retain
the best value. Equal values preserve the earlier record; ties across players
sort by timestamp then name. A board's initial order is fixed until its stored
data is reset by the operator.

| Push | Body |
|---|---|
| MEMBER_JOINED `A1` | room:u64, member (layout above) |
| MEMBER_LEFT `A2` | room:u64, departed_member:u16, new_owner_member:u16 |
| ROOM_DATA `A3` | room:u64, which:u8, data:blob |
| ROOM_MSG `A4` | room:u64, from_member:u16, to_member:u16, message:blob |
| KICKED `A5` | room:u64 |
| STREAM_OFFER `A6` | stream:u32, from_user:u32, vport:u16 |
| ROUTE `A7` | room:u64, peer_user:u32, flags:u8 (bit0 stream relay, bit1 UDP relay) |
| INVITE_RECEIVED `A8` | from_user:u32, from_name:fixed[16], room:u64, cur:u8, max:u8, payload:blob |

ROOM_DATA goes to other room members; ROOM_MSG goes to all members for broadcast,
including the sender, or only the target for unicast. On joins ROUTE flags are
`03`, including for direct endpoint mode because relay remains available.
In relay-only mode all serialized member addresses and HELLO public IPs are
`198.18.((uid>>8)&255).(uid&255)` (RFC 2544 non-Internet benchmark block) and all
serialized endpoint ports are 3658. ROUTE pushes precede ROOM_JOINED and
MEMBER_JOINED so clients configure relay routing before signaling fires.

ERROR `8F`: `code:u32`. Values match psnr.h:

| Code | Name |
|---|---|
| 1 | BAD_REQUEST |
| 2 | NOT_FOUND |
| 3 | ROOM_FULL |
| 4 | NOT_OWNER |
| 5 | NOT_IN_ROOM |
| 6 | LIMIT |
| 7 | NO_HELLO |
| 8 | NAME_TAKEN |
| 9 | NO_RELAY |
| 10 | SIGN_IN (reserved; anonymous server does not issue it) |
| 11 | NOT_YOUR_NAME (reserved) |
| 12 | REFUSED (including plaintext control when TLS required) |
| 13 | NOT_INVITED (reserved) |

UDP uses the same numeric port as TCP and begins with ASCII `PSNR`:

* PROBE client→server: `PSNR | 01 | user:u32 | token:u32 | local_ip:bytes[4]`
  (exactly 17 bytes). Local IP is ignored and never reflected.
* PROBE_REPLY server→client: `PSNR | 81 | public_ip:bytes[4] | port:u16`
  (exactly 11 bytes). Relay-only mode returns the synthetic endpoint.
* PUNCH `02` is peer-to-peer control, not forwarded by the server.
* RELAY client→server: `PSNR | 03 | from_user:u32 | token:u32 | to_user:u32 |
  opaque_payload`. The **whole input datagram**, including the 17-byte header,
  must be at most 1,500 bytes. Source must match its probed endpoint and both
  users must share a room.
* Forwarded RELAY: `PSNR | 03 | from_user:u32 | opaque_payload`. No token or
  destination ID is forwarded. Invalid/unauthorized packets are silently dropped.

STREAM_CONNECT/ACCEPT are the **first frames of fresh TCP connections**, not
requests on the main control socket. Both authenticate against a live HELLO
user/token. CONNECT sends STREAM_OFFER to the recipient's main connection. Once
ACCEPT arrives, each leg receives a framed STREAM_READY with its own request ID;
subsequent bytes are raw bidirectional data with no psnr framing. Unaccepted
offers expire after 10 seconds with NO_RELAY. The C implementation uses plaintext
relay legs even when the main control socket uses TLS; port 36100 accepts those
without permitting a plaintext main HELLO when TLS is configured.
