# Deadlock Dolly — Stage Mode Collab Relay

A tiny WebSocket relay that lets up to 8 people edit one Stage Mode scene together over the internet. It runs on **Cloudflare Workers + SQLite-backed Durable Objects** and fits within the **Workers Free plan ($0/month)**.

You only need this if you want to host your own relay. LAN sessions work without it.

## Deploy (one command)

You need [Node.js 20+](https://nodejs.org/) and a free Cloudflare account.

```sh
cd relay && npm install && npx wrangler login && npx wrangler deploy
```

`wrangler login` opens a browser so you can authorize your account. When the deploy finishes, Wrangler prints your Worker URL, for example:

```
https://dolly-collab-relay.<your-subdomain>.workers.dev
```

### Connect Deadlock Dolly

1. Take the URL Wrangler printed and change `https://` to `wss://`:
   `wss://dolly-collab-relay.<your-subdomain>.workers.dev`
2. In Deadlock Dolly, open **Stage Mode → Collab**, paste it into the **Relay URL** field, and host or join a room.
3. Everyone in the session must use the same relay URL. Share the room code (e.g. `DOLLY-ABC-234`) and the passcode, if you set one.

To check the relay is up, open `https://dolly-collab-relay.<your-subdomain>.workers.dev/health` in a browser. It should show `{"ok":true,"protocol":1}`.

## Free plan fit

| Free plan limit (per day) | Relay usage |
| --- | --- |
| 100,000 Worker requests | One request per WebSocket connection, not per message |
| Durable Object duration | WebSocket Hibernation: idle rooms are evicted from memory while sockets stay open |
| SQLite rows written | Only real edits (ops, snapshots, joins, role defaults). Presence/cursor traffic never touches storage |
| SQLite storage (5 GB) | Max 4096 keys per room. Empty rooms are deleted 30 minutes after the last person leaves |

Other details that keep costs at zero:

- Raw `ping` text frames get a `pong` from the Cloudflare runtime itself, so heartbeats never wake a sleeping room.
- Per-person identity, role, presence and soft-locks are stored on the socket (`serializeAttachment`), so waking from hibernation needs no storage reads.

## Room limits

| Limit | Value |
| --- | --- |
| People per room | 8 |
| Message size | 256 KiB (larger frames close the socket with 1009) |
| State keys per room | 4096 |
| State size per room | 12 MiB (one value at most 192 KiB; large state is sent in 192 KiB chunks) |
| Camera pose (presence / summon) | 1 KiB |
| Soft-locks per person | 32 |
| Clock skew | Ops stamped more than 5 min ahead of the relay are refused |
| Soft-lock lease | 15 s, renewed by presence while dragging |
| Idle room cleanup | 30 min after the last person leaves |
| Flood guard | Token bucket per socket: 240 burst, 120 msgs/s sustained |

## Endpoints

| Route | Purpose |
| --- | --- |
| `GET /health` | Liveness probe (CORS enabled) |
| `GET /info` | Protocol version and limits (CORS enabled) |
| `GET /room/:code` | WebSocket upgrade into a room. `:code` accepts `DOLLY-ABC-234`, `abc234`, etc. |

### Close codes

| Code | Meaning |
| --- | --- |
| 4000 | Bad request / unsupported protocol version |
| 4001 | Wrong passcode |
| 4002 | Room full |
| 4003 | Kicked by the host |
| 4004 | Room does not exist |
| 4005 | Room already exists with an active host |
| 4008 | Rate limited (sustained flood) |
| 1009 | Message too large |

## Development

No Cloudflare account is needed for any of these:

```sh
npm install
npm test             # Vitest suite (room logic, SQLite store, routing)
npx tsc --noEmit     # type-check
npx wrangler dev     # run locally at http://127.0.0.1:8787 (ws://127.0.0.1:8787/room/<code>)
```

### Layout

- `src/protocol.ts`: wire protocol v1 constants, frame types and validation helpers. Must stay in step with `dolly/collab_ws.py`.
- `src/room.ts`: `RoomLogic`, a state machine with no Cloudflare dependencies, plus `SqlRoomStore` and the `CollabRoom` Durable Object wrapper.
- `src/index.ts`: the Worker entry point. Routes `/health`, `/info` and `/room/:code`.
- `tests/room.test.ts`: unit tests that run under plain Node.

### Updating

Pull the latest Deadlock Dolly, then run `npx wrangler deploy` again from `relay/`. Never edit the existing `[[migrations]]` entry in `wrangler.toml`. If you need a migration, add a new one with a new tag.
