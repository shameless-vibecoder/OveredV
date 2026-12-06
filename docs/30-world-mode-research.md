# Armored Core V (`BLUS30516` v01.03) — World Mode, Teams, Territory War & Mercenaries Research

> **Clean-room research note:** This document summarizes architectural findings from read-only static analysis of a locally owned `BLUS30516` v01.03 binary and configuration metadata. No copyrighted game bytes, keys, or assets are included.

---

## 1. Executive Summary

Armored Core V splits online play across **two completely separate network planes**:

| Plane | Transport & APIs | What It Powers | OveredV Status (`v0.2.0-beta`) |
|---|---|---|---|
| **Plane A: PSN / RPCN** | `sceNp`, `sceNp2` (`sceNpMatching2`), `sceNpScore`, `sceNpBasic`, `cellVoice`, `sys_net` `SOCK_DGRAM_P2P` (vports `7003, 7013, 6001, 6003, 6004`) | Sign-in identity, Friends/Invites, Free Battle (Ranked & Player Match), Leaderboards (Board `1`), Voice queues, P2P match transport | **Live & verified** (including live OveredV ↔ RPCS3 `0.0.43` crossplay on `v.overed.link:31313`) |
| **Plane B: `ACVSV` Game Server** | Raw TCP (`sys_net` `socket`/`connect`/`send`/`recv`) + statically linked **OpenSSL 0.9.8o** (RSA-2048 + AES-CBC) + **Google Protobuf 2.3.0** (`ACVRequestMessage` / `ACVStructMessage`) | World Mode, Teams (Squads), Team Level & Shared Bank/Shop/Emblems, Territory Ownership & Defense Customizations, Conquest / Invasion Matchmaking, Mercenaries, Co-op Rendezvous, Mock Battle, Extra / World Bosses, Dynamic Regulations | **Disabled in v01.03** by FromSoftware's 2014 End-of-Service patch; client stack is still compiled inside `EBOOT.elf` |

**Three major technical discoveries from `BLUS30516` v01.03:**

1. **No HTTP/HTTPS or Sony TUS dependency:** `EBOOT.elf` imports **zero** `cellHttp`, `cellHttps`, `cellSsl`, or `sceNpTus` functions. Its entire World Mode backend speaks a self-contained **Protobuf 2.3.0 over raw TCP** protocol (`ACVSV`) secured with statically linked OpenSSL 0.9.8o — the same architectural lineage FromSoftware later evolved for *Armored Core: Verdict Day* and *Dark Souls II/III*.
2. **Runtime-loaded server address & RSA public key (zero disc patching needed):**
   - Server host, port, environment ID, and dummy-server toggle are read from `sys_ps3_network.properties` (`ACVGameServer.IP`, `ACVGameServer.Port`, `Network.EnvironmentID`, `ACVGameServer.UseDummy`), with fallback defaults in `EBOOT.elf` (`acv-ps3-us.fromsoftware.jp:50011`, overridden to port `50017` on the US retail disc).
   - The server's 2048-bit RSA public key is loaded at runtime from `game_bind:/system/PublicKey.pem` (a standard SubjectPublicKeyInfo PEM file), **not** hardcoded into `EBOOT.elf`.
   - OveredV's existing VFS open/stat hooks (`patches/0051-fs-stat-open-hooks.patch`) can transparently redirect both `sys_ps3_network.properties` and `PublicKey.pem` to a community World Server without touching a single disc file.
3. **The full `ACVSV` client & all 382 Protobuf schemas are still inside `EBOOT.elf` v01.03:**
   - All **329 `ACVRequestMessage.*`** classes (155 RPC requests/commands) and **53 `ACVStructMessage.*`** regulation/parts parameter structs remain compiled into v01.03, alongside `AcvServerInterface.cpp`, `TerritoryMatchJob.cpp`, `MercenarySession.cpp`, `MercenaryEmployerScene.cpp`, `MercenaryEntryScene.cpp`, `AcPartsBuyerServerImpl.cpp`, and `WorldMenuSceneContextImpl.cpp`.
   - Patch `01.03` disabled World Mode via end-of-service gates — most visibly hardcoding the Lua bridge `Scr_IsServerConnected` (`OPD 0x01C5E1F8` → `func_006EACCC`) to `return 0;` (`li r3, 0; blr`), routing World Menu into `WorldMenuSceneContextFakeImpl` / `ServerlessWorldMissionSelectScene` and graying out `@grayout_Conquest`, `@grayout_Mercenary`, `@grayout_Practice`, `@grayout_Join`, `@grayout_Enlist`, `@grayout_Trade`, `@grayout_Chat`, and `@grayout_Operation`.

---

## 2. Network Import Inventory (`BLUS30516` v01.03)

Static inspection of the PS3 PRX import stub table in `EBOOT.elf` shows only **five** network-related modules:

- **`sys_net`** (30 imports, stubs at `0x01909460..0x0190AAC0`): BSD TCP/UDP/P2P sockets (`socket`, `connect`, `bind`, `listen`, `accept`, `send`, `sendto`, `recv`, `recvfrom`, `socketpoll`, `socketselect`, `gethostbyname`, `gethostbyaddr`, `inet_addr`, `inet_ntoa`, etc.).
- **`sceNp`** (61 imports, stubs at `0x01909880..0x0190BBA0`): NP manager & ticket (`sceNpManagerRequestTicket2`, `sceNpManagerGetTicket`, `sceNpManagerGetNpId`, `sceNpManagerGetOnlineName`, `sceNpManagerGetNetworkTime`), `sceNpBasic` (friends, block list, invites, presence, players history), `sceNpLookup`, `sceNpScore` (leaderboards), `sceNpProfileCallGui`, `sceNpDrmIsAvailable*`.
- **`sceNp2`** (35 imports, stubs at `0x0190B1E0..0x0190B620`): `sceNpMatching2` rooms, lobbies, attributes, room ownership, kickout, and P2P signaling status/ping.
- **`cellNetCtl`** (9 imports): Network interface connection state & IP info.
- **`sceNpCommerce2`** (2 imports): DLC / Compatibility Pack store checks.

Notably **absent**: `cellHttp`, `cellHttps`, `cellSsl`, `sceNpTus`, `sceNpSns`.

### Leaderboard Configuration (`nr2_ranking_ps3.properties`)
ACV uses a single Sony `sceNpScore` board for Free Battle rankings:
- Board ID `1` (`WRITE_AC5_TOTAL` / `READ_AC5_TOTAL`), 16 columns (`I64` primary score + 15 × `I32` metadata fields).
- Team, Area, and Mercenary leaderboards live on the `ACVSV` game server (`RequestGetAreaRanking`, `RequestGetTeamAreaRanking`, `RequestGetMercenaryRankingInfoList`), **not** on `sceNpScore`.

---

## 3. `ACVSV` Client Architecture & Key Addresses

### 3.1 Configuration Loading (`func_0024D960`)
`func_0024D960` (called by `func_0021FF78`) populates the Dantelion2 property store with defaults from TOC offsets `-0x7D20` through `-0x7D08` before overlaying `sys_ps3_network.properties`:

| Property Key | Default in `EBOOT.elf` | Retail US `sys_ps3_network.properties` |
|---|---|---|
| `ACVGameServer.IP` | `acv-ps3-us.fromsoftware.jp` | `ec2-50-18-136-254.us-west-1.compute.amazonaws.com` |
| `ACVGameServer.Port` | `50011` | `50017` |
| `Network.EnvironmentID` | `0` | `0` |
| `ACVGameServer.UseDummy` | `false` | `false` |

There is also a built-in developer dummy-server hook (`ACVGameServer.UseDummy = true`, referencing `dummyserverdata:/User.xml`), which is worth testing in isolation as a local UI/scene harness during Phase 0.

### 3.2 Transport, Crypto & Auth Entrypoints (`0x018B0000..0x01909000`)
Tracing direct callers of `sys_net` and `sceNp` import stubs locates the compiled `ACVSV` client library:

- **TCP Socket & Connect Layer (`ppu_recomp_054.cpp`):**
  - `socket` (`0x01909680`) → `func_018DAB68`
  - `connect` (`0x019095A0`) → `func_018DAD90` ← `func_018DAD8C` ← `func_018DAD08` ← `func_018DAC70` ← `func_018DAC64` ← `func_018DAC34`
- **DNS Resolution (`ppu_recomp_053.cpp` / `074.cpp`):**
  - `gethostbyname` (`0x019095E0`) → `func_018BF0CC` / `func_018BF0D8` ← `func_018BEA68` ← `func_018BEA24` ← `func_018BE848` ← `func_018BE838` ← `func_018BE830`
- **PSN Auth Ticket Exchange (`ppu_recomp_053.cpp`):**
  - `sceNpManagerRequestTicket2` (`0x019098E0`) + `sceNpManagerGetTicket` (`0x01909880`) → `func_018B3730` ← `func_018B372C` ← `func_018B32A8` ← `func_018B2B9C` ← `func_018B22DC` ← `func_018B2128`
- **Crypto Stack:**
  - Statically linked **OpenSSL 0.9.8o** (`rsa_eay`, `rsa_oaep`, `rsa_pk1`, `e_aes` AES-128/192/256-CBC, `camellia`, `sha256`, `md_rand`, `x509`/`pem`) plus a Dantelion2 `NullCipher` class (`0x0198D148`).
  - Loads server RSA-2048 public key from `game_bind:/system/PublicKey.pem` to protect the session-key/auth handshake before switching to symmetric AES encryption for framed Protobuf RPCs.
- **Two-Stage Port Handoff:**
  - Presence of `GetServiceStatus` / `GetServiceStatusResponse` and `GetConnectGameServerPortIdResponse` confirms the classic FromSoftware two-stage login flow:
    1. Connect to **Login / Gate Server** (`ACVGameServer.IP:50017`), verify service status & PSN ticket (`sceNpManagerGetTicket`), perform RSA-2048 key exchange, and receive the assigned **Game Server port** (`GetConnectGameServerPortIdResponse`).
    2. Connect to the **Game Server** on that port, establish the encrypted Protobuf RPC session (plus `RequestGetSALTForACOPAuthentication` / `RequestACOPAuthentication` where used), and exchange `ACVRequestMessage` RPCs.
- **Peer-to-Peer Session Layer (`FSDP` + `sceNpMatching2`):**
  - Dantelion2's `FSDPChannel` / `FSDPInputStream` / `FSDPOutputStream` (`0x019929C0..0x01992BD8`) and `SquadMatchSessionInteraction` / `MissionSessionManager` / `CorpsSession` / `MercenarySession` run on top of `sceNpMatching2` rooms + `sys_net` `SOCK_DGRAM_P2P` once the Game Server assigns match participants, map/territory metadata, and session keys (`RequestCreateBattleSession`, `RequestLockBattleSession`, `ArbitrationBattleSessionKey`).

### 3.3 The Patch `v01.03` End-of-Service Gate
In `BLUS30516` v01.03:
- `Scr_IsServerConnected` (`OPD 0x01C5E1F8` → `func_006EACCC`) is compiled as an unconditional `return 0;` (`ctx->gpr[3] = 0; return;`), causing Lua UI scripts to lock out server-backed World Menu entries (`@grayout_Conquest`, `@grayout_Mercenary`, `@grayout_Practice`, `@grayout_Join`, `@grayout_Enlist`, `@grayout_Trade`, `@grayout_Chat`, `@grayout_Operation`).
- World Menu instantiates `WorldMenuSceneContextFakeImpl` / `ServerlessWorldMissionSelectScene` instead of `WorldMenuSceneContextImpl`, and the boot flow skips `AcvServerInterface` login and shows the `"Notice of Online Service Termination"` page (`welcometips.fmg` IDs `8` / `1008`).
- **Open Phase 0 verification item:** Audit all callers of `AcvServerInterface` and `WorldMenuSceneContextImpl` in `work/recomp/` (and compare against v01.02 behavior if needed) to enumerate **every** v01.03 end-of-service short-circuit beyond `func_006EACCC`, confirming whether re-enabling `WorldMenuSceneContextImpl` and `AcvServerInterface::Connect` requires only targeted PPU hooks in `port/` (just like OveredV's existing `acv_welcome` and `acv_fps` hooks).

---

## 4. Complete RPC Domain Taxonomy (`ACVRequestMessage.*`)

`EBOOT.elf` embeds **329 `ACVRequestMessage.*`** symbols (**155 distinct request/command RPCs**) plus **53 `ACVStructMessage.*`** regulation/balance structs. Grouping them by gameplay feature clarifies how much of the server is needed for each revival milestone:

### 4.1 Core Session, Auth, Time & Regulations (~14 RPCs)
- `GetServiceStatus` / `GetServiceStatusResponse`, `GetConnectGameServerPortIdResponse`
- `RequestGetSALTForACOPAuthentication`, `RequestACOPAuthentication`
- `RequestCheckValidPlayer`, `RequestRegisterPlayer`, `CreateUserInfo`, `GetUserInfo`, `GetUserInfoByPlayerID`, `GetUserInfoList`, `GetUserInfoListByPlayerID`
- `ServerPing`, `GetServerDateTime` (`ServerTime`)
- `RequestCheckRegulationData`, `RequestGetRegulationData` (delivers `ACVStructMessage.*` balance/parts tables)
- `RequestSyncOfflineData`, `RequestSyncMoney`, `RequestReportDisconnected`

### 4.2 World Map, Areas, Districts, Sections & Territory Blocks (~19 RPCs)
- Hierarchy: **World → Area → District → Section → Block (Territory)**
- `RequestGetWorldIDList`, `RequestGetWorldInfo`, `RequestGetWorldDataForAreaMenu`
- `RequestGetAreaIDList`, `RequestGetAreaDataForAreaMenu`, `GetAreaInfo`, `GetAreaInfoList`, `GetMilitaryInfo`, `GetMilitaryInfoList`
- `RequestGetDistrictIDList`, `RequestGetDistrictInfoList`, `RequestGetSectionIDList`, `RequestGetSectionInfoList`
- `RequestGetBlockIDList`, `RequestGetBlockStaticInfoList`, `RequestGetBlockDynamicInfoList`, `RequestGetTeamOwnBlockInfoList`
- `RequestGetBlockLandData`, `RequestUpdateBlockLandData` (custom defense emplacements: turrets, jammers, drones, choppers)
- `RequestUpdateChangableBlockDynamicInfo`, `RequestCheckAttackableBlock`, `RequestGetAttackableNPCBlock`, `RequestGetAvailableCannonList`

### 4.3 Teams (Squads), Rosters, Emblems, AC Data & Trading (~28 RPCs)
- `CreateTeam`, `GetTeamInfo`, `GetTeamInfoList`, `RequestSearchTeamIDList`, `GetJoiningTeamStatus`
- `RequestJoinTeam`, `RequestJoinTeamForAutoType`, `RequestJoinTeamForPasswordType`, `RequestLeaveTeam`, `RequestMoveTeam`, `AddTeamMember`, `CancelJoinTeam`
- `RequestUpdateMemberTeamInfo`, `RequestVoteKickTeamRequest`, `RequestGetVoteKickMember`, `GetOwnTeamVoteStatus`
- `RequestGetTeamRecord`, `RequestGetTeamAreaRanking`, `RequestGetAreaRanking`
- `RequestRegisterEmblem`, `RequestCheckValidUGCID`, `RequestReportBadUGCForEmblem`
- `RequestGetPlayerEmblem`, `RequestSetPlayerEmblem`, `RequestSetPlayerEmblemByUGCID`
- `RequestGetTeamEmblem`, `RequestSetTeamEmblem`, `RequestSetTeamEmblemByUGCID`
- `RequestGetACData`, `RequestRegisterACData`, `RequestGetGarageCustomInfo`, `RequestRegisterGarageCustomInfo`, `RequestGetGarageLineupInfo`
- `RequestTeamMemberTradeMoney`, `RequestTeamMemberTradeParts`

### 4.4 Mercenary System (~14 RPCs)
- `RequestRegisterMercenary`, `RequestUnregisterMercenary`, `RequestContinueMercenaryRegistrationTask`
- `RequestRegisterMercenaryData`, `RequestGetMercenaryData`, `RequestGetMercenaryInfoList`, `RequestSearchMercenary`
- `RequestSendMessageToMercenary`, `GetMercenaryMessageInfo`, `GetMercenaryMessageInfoList`, `RequestGetMercenaryMessageList`
- `RequestGetMercenaryRank`, `RequestGetMercenaryRankingInfoList`, `RequestGetSelfMercenaryRankingInfo`, `RequestGetUsableNpcMercenaryList`

### 4.5 Conquest, Territory Battles, Co-op Sessions & Arbitration (~19 RPCs)
- Battle & matching sessions (coordinate P2P rooms via `sceNpMatching2`):
  - `RequestCreateBattleSession`, `RequestLockBattleSession`, `RequestUnlockBattleSession`
  - `RequestRegisterMatchingSession`, `RequestContinueMatchingSessionRegistration`, `RequestUnregisterMatchingSession`, `RequestGetAreaMatchingStatus`
- Matchmaking lotteries & decisive battles:
  - `RequestDomainMissionBattleLot`, `RequestAttackMissionBattleLot`, `RequestDefenderDecisiveBattleLot`, `RequestNpcDecisiveBattleLot`, `RequestUnlockNpcDecisiveBattle`
- Result reporting & arbitration:
  - `RequestRegisterArbitrationBattlePrepare`, `RequestCancelArbitrationBattlePrepare`, `RequestArbitrationBattleStart`
  - `RequestCalcArbitrateBattleResult`, `RequestRegisterArbitrationBattleResult`
  - `RegisterBattleNormalResult`, `RequestRegisterAchievementSubQuest`

### 4.6 Extra / World Boss Missions (~1 RPC)
- `RequestGetAvailableBossMissionList` (`AvailableBossMissionList` / `BossMissionInfo`) — gates ACV's iconic online-only giant World Boss sorties (**Exusia**, **Type-D No.5**, **LiV**, **Raijin**, etc.) based on server availability windows!

### 4.7 Online Shop, Parts Inventory, Junk Parts & DLC (~24 RPCs)
- `RequestGetPartsInventorySize`, `RequestGetMyItemIDList`, `RequestGetItemDataList`, `RequestCreateItem`, `RequestGrowItemList`
- `RequestGetPlayerShopLineupForParts`, `RequestGetPlayerShopLineupForJunkParts`, `RequestGetPlayerShopLineupForKeyItem`, `RequestGetPlayerShopUsableCategoryListForKeyItem`
- `RequestGetPlayerShopForPartsData*`, `RequestGetPlayerShopForJunkPartsData*`, `RequestBuyPlayerShopForParts`, `RequestBuyPlayerShopKeyItem`, `RequestSellPartsAtPlayerShop`
- `RequestGetPlayerKeyItem*`, `RequestGetTeamKeyItem*`
- `RequestGetDLCStatus`, `RequestGetDLCAdditionalInfo`, `RequestRegisterDLCPartsList`, `RequestSynchronizeDLCPartsLineup`, `RequestReserveDLCTicket`, `RequestUseReservedDLCTicket`, `RequestCancelReservedDLCTicket`, `RequestErrorPhaseDLCList`

### 4.8 News, Notices, Welcome Messages & Team Bulletins (~8 RPCs)
- `RequestGetWelcomeMessageIDList`, `RequestGetWelcomeMessageInfoList`, `RequestGetWelcomeMessageList`, `RequestGetWelcomeMessageImageList`
- `RequestGetTeamMemberCommentList`, `RequestGetTeamMemberCommentListForWelcomeMessage`, `RequestUpdateTeamMemberComment`
- `RequestGetHeadlineNewsList`, `RequestGetHeadlineNewsData`, `RequestGetNoticeList`

---

## 5. Phased Revival Roadmap

Because **RPCS3 + OveredV crossplay** already works over `OVERED` RPCN (`v.overed.link:31313`) for `sceNp` tickets, `sceNpMatching2` P2P rooms, and `SOCK_DGRAM_P2P` gameplay, reviving World Mode does **not** require replacing RPCN. Instead, a dedicated **`overedv-world`** server (pure Go + SQLite, alongside `overedv-rpcn`) implements Plane B (`ACVSV`), while P2P battles continue flowing over RPCN.

### Phase 0 — Wire Framing, Crypto Handshake & v01.03 Gate Audit (Prerequisite)
1. Reverse-engineer `func_018B2128..func_018DAC70` (`ppu_recomp_053.cpp` / `054.cpp`) to document exact TCP record framing:
   - Header size, endianness, message-type enum IDs for every `ACVRequestMessage`, sequence/correlation IDs, and compression flags (if any).
   - Exact RSA-2048 padding (`OAEP` vs `PKCS#1 v1.5`), AES key/IV derivation, and PSN ticket verification bytes.
2. Audit every v01.03 end-of-service gate (`Scr_IsServerConnected` at `0x006EACCC`, `AcvServerInterface` boot login, `WorldMenuSceneContextImpl` vs `WorldMenuSceneContextFakeImpl`) and determine whether clean PPU runtime hooks in OveredV (plus optional `.prx`/patch for RPCS3 players!) re-enable the full online World Menu cleanly.
3. Extract exact Protobuf field numbers & wire types for the core Phase 1 messages directly from the generated `MergePartialFromCodedStream` / `SerializeWithCachedSizes` methods in `ACVRequestMessage.pb.cc` (automatically verifiable via unit tests).

### Phase 1 — MVP World Server ("Online World Menu, Teams & World Bosses")
Implement ~30 core RPCs in a new `server/cmd/overedv-world` Go daemon (SQLite persistence, per-user rate limiting, strict ticket/account binding to `overedv-rpcn`):
- Login / Gate handoff (`GetServiceStatus`, `GetConnectGameServerPortIdResponse`, `ServerPing`, `GetServerDateTime`, `RequestCheckRegulationData`).
- Player registration, money sync, and **Teams** (create/join/leave team, roster, Team Level/EXP, team bulletin, shared emblems, AC Data upload/download, online shop lineup).
- **World Bosses unlocked (`RequestGetAvailableBossMissionList`)**: lets solo pilots and 4-player squads sortie against Exusia, Type-D No.5, LiV, etc. on demand or on a community rotation!
- Transparent OveredV VFS override for `sys_ps3_network.properties` and `PublicKey.pem` gated behind an opt-in launcher toggle (`World Mode Server`), keeping vanilla Free Battle & Offline untouched.

### Phase 2 — Mercenaries, Co-op Rendezvous & Mock Battle
Implement ~20 additional RPCs:
- Full **Mercenary Registration & Hiring** (`RequestRegisterMercenary*`, `RequestSearchMercenary`, `RequestGetMercenaryInfoList`, `RequestSendMessageToMercenary`, payouts & Mercenary Rank).
- **Co-op Story/Order Rendezvous** and **Team Mock Battle** sessions (`RequestCreateBattleSession`, `RequestLockBattleSession`, `RequestRegisterMatchingSession`) bridged seamlessly into `sceNpMatching2` P2P rooms on `OVERED` RPCN (supporting up to 5v5 + Operator matches!).

### Phase 3 — Full Conquest, Territory War & Live Web World Map
Implement the remaining ~30 territory/warfare RPCs:
- Persistent **World / Area / District / Section / Block** database with team territory ownership, Team Points, AP/HP decay, and custom defense layouts (`RequestGetBlockLandData` / `RequestUpdateBlockLandData`).
- **Invasion / Defense / Decisive Battle Matchmaking** (`RequestDomainMissionBattleLot`, `RequestAttackMissionBattleLot`, `RequestDefenderDecisiveBattleLot`, `RequestNpcDecisiveBattleLot`, `ArbitrationBattle*`).
- Automated season cycles, territory victory headlines (`RequestGetHeadlineNewsList`), and a live **Conquest Territory Map** feed on `https://overed.link/`!

---

## 6. Crossplay Compatibility Note (OveredV + RPCS3)

Because `ACVSV` runs over standard `sys_net` TCP using `sys_ps3_network.properties` + `PublicKey.pem`:
- **OveredV** players need zero manual file edits — OveredV intercepts both files in VFS memory and patches the v01.03 gate automatically at runtime.
- **RPCS3** players can join the **exact same** `overedv-world` server using a tiny RPCS3 `patch.yml` (to re-enable the v01.03 gate) plus an override `sys_ps3_network.properties` & community `PublicKey.pem` — preserving full OveredV ↔ RPCS3 crossplay across Free Battles, Teams, Mercenaries, World Bosses, and Territory War.
