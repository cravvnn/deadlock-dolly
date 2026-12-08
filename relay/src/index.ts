// Worker entry: tiny HTTP surface plus routing of /room/:code WebSocket
// upgrades to the room's Durable Object (one DO instance per room code).

import { CollabRoom, type Env } from "./room";
import {
  IDLE_CLEANUP_MS,
  LOCK_TTL_MS,
  MAX_MESSAGE_BYTES,
  MAX_PEERS,
  MAX_STATE_KEYS,
  PROTOCOL_VERSION,
  normalizeRoomCode,
} from "./protocol";

export { CollabRoom };

const CORS_HEADERS: Record<string, string> = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Methods": "GET, OPTIONS",
  "Access-Control-Allow-Headers": "Content-Type",
  "Access-Control-Max-Age": "86400",
};

function json(body: unknown, status = 200): Response {
  return new Response(JSON.stringify(body), {
    status,
    headers: { "Content-Type": "application/json; charset=utf-8", "Cache-Control": "no-store", ...CORS_HEADERS },
  });
}

export const INFO = {
  service: "dolly-collab-relay",
  protocol: PROTOCOL_VERSION,
  max_peers: MAX_PEERS,
  max_message_bytes: MAX_MESSAGE_BYTES,
  max_state_keys: MAX_STATE_KEYS,
  lock_ttl_ms: LOCK_TTL_MS,
  idle_cleanup_ms: IDLE_CLEANUP_MS,
} as const;

export async function handleRequest(request: Request, env: Env): Promise<Response> {
  const url = new URL(request.url);
  const path = url.pathname.replace(/\/+$/, "") || "/";

  if (request.method === "OPTIONS") return new Response(null, { status: 204, headers: CORS_HEADERS });

  if (path === "/health") return json({ ok: true, protocol: PROTOCOL_VERSION });
  if (path === "/info" || path === "/") return json(INFO);

  const m = /^\/room\/([^/]+)$/.exec(path);
  if (m) {
    if (request.method !== "GET") return json({ error: "method_not_allowed" }, 405);
    const code = normalizeRoomCode(m[1]!);
    if (!code) return json({ error: "bad_room_code" }, 400);
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") {
      return json({ error: "expected_websocket" }, 426);
    }
    const stub = env.COLLAB_ROOM.get(env.COLLAB_ROOM.idFromName(code));
    // Forward with the canonical code in the path so the DO sees one spelling.
    const forwarded = new URL(request.url);
    forwarded.pathname = `/room/${code}`;
    return stub.fetch(new Request(forwarded.toString(), request));
  }

  return json({ error: "not_found" }, 404);
}

export default {
  fetch: handleRequest,
} satisfies ExportedHandler<Env>;
