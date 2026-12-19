// Relais Cloudflare Worker pour PixBleep : permet de piloter un PixBleep depuis Internet.
//
//  - Le PixBleep (chez vous, derrière la box) vient toutes les quelques secondes :
//      POST /d/<id>/poll     en-tête X-Key: <code secret>   corps = son état (JSON de /api/info)
//      ← {"cmds":[{"u":"/api/message","d":{"t":"Bonjour"}}], "next": 2000}
//  - L'appli (https://edumontet.github.io/pixbleep/app/) :
//      GET  /d/<id>/info?k=<code>   ← {"age": secondes depuis le dernier passage, "info": {...}}
//      POST /d/<id>/cmd?k=<code>    corps {"u":"/api/settings","d":{"bri":"40"}}
//
// Le code secret est choisi par le PixBleep (lien d'accès affiché dans l'appli locale).
// Au premier passage du PixBleep, le relais l'enregistre ; ensuite seul ce code est accepté.

const CMDS = new Set(["/api/message", "/api/message/delete", "/api/message/clear", "/api/settings",
                      "/api/test", "/api/update/run"]);
const FAST = 1500, SLOW = 10000, ACTIVE_MS = 180000;   // le PixBleep vient vite tant que l'appli est ouverte

export default {
  async fetch(request, env) {
    const origin = request.headers.get("Origin") || "";
    const allowed = env.ALLOWED_ORIGIN || "https://edumontet.github.io";
    const okOrigin = !origin || origin === allowed || /^http:\/\/localhost(:\d+)?$/.test(origin);
    const cors = {
      "Access-Control-Allow-Origin": origin && okOrigin ? origin : allowed,
      "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
      "Access-Control-Allow-Headers": "Content-Type, X-Key",
      "Access-Control-Max-Age": "86400", "Vary": "Origin"
    };
    if (!okOrigin) return new Response("Origine non autorisée", { status: 403, headers: cors });
    if (request.method === "OPTIONS") return new Response(null, { headers: cors });
    const url = new URL(request.url);
    const m = url.pathname.match(/^\/d\/([a-z0-9-]{4,40})\/(poll|info|cmd)$/);
    if (!m) return new Response("PixBleep : relais OK", { status: url.pathname === "/" ? 200 : 404, headers: cors });
    const stub = env.BOX.get(env.BOX.idFromName(m[1]));
    const res = await stub.fetch(new Request("https://box/" + m[2] + url.search, request));
    // corps lu en entier : réponse avec Content-Length (plus simple pour le PixBleep que « chunked »)
    return new Response(await res.text(), { status: res.status,
      headers: { ...cors, "Content-Type": "application/json", "Cache-Control": "no-store" } });
  }
};

const json = (o, status = 200) => new Response(JSON.stringify(o), { status, headers: { "Content-Type": "application/json" } });

export class PixBox {
  constructor(state) { this.st = state.storage; this.mem = null; }
  async load() {
    if (!this.mem) this.mem = { key: await this.st.get("key"), info: await this.st.get("info"), seen: await this.st.get("seen") || 0, cmds: [], active: 0 };
    return this.mem;
  }
  async fetch(req) {
    const b = await this.load(), url = new URL(req.url), op = url.pathname.slice(1);
    const key = req.headers.get("X-Key") || url.searchParams.get("k") || "";
    if (key.length < 12) return json({ error: "code manquant" }, 401);
    if (op === "poll") {
      if (req.method !== "POST") return json({ error: "méthode" }, 405);
      if (!b.key) { b.key = key; await this.st.put("key", key); }          // premier passage : enregistrement
      if (key !== b.key) return json({ error: "code refusé" }, 403);
      const body = await req.text();
      try { b.info = JSON.parse(body); } catch (e) {}
      b.seen = Date.now();
      // on n'écrit sur disque qu'une fois par minute (le reste vit en mémoire)
      if (!b.saved || b.seen - b.saved > 60000) { b.saved = b.seen; await this.st.put({ info: b.info, seen: b.seen }); }
      const cmds = b.cmds; b.cmds = [];
      return json({ cmds, next: Date.now() - b.active < ACTIVE_MS || cmds.length ? FAST : SLOW });
    }
    if (!b.key) return json({ error: "Ce PixBleep ne s'est pas encore connecté au relais." }, 404);
    if (key !== b.key) return json({ error: "code refusé" }, 403);
    b.active = Date.now();
    if (op === "info") return json({ age: b.seen ? Math.round((Date.now() - b.seen) / 1000) : null, info: b.info || null });
    if (op === "cmd" && req.method === "POST") {
      let c; try { c = await req.json(); } catch (e) { return json({ error: "JSON" }, 400); }
      if (!c || !CMDS.has(c.u)) return json({ error: "commande inconnue" }, 400);
      const d = {};
      for (const [k, v] of Object.entries(c.d || {})) d[String(k).slice(0, 16)] = String(v).slice(0, 200);
      b.cmds.push({ u: c.u, d });
      if (b.cmds.length > 30) b.cmds.shift();
      return json({ ok: true, queued: b.cmds.length });
    }
    return json({ error: "?" }, 400);
  }
}
