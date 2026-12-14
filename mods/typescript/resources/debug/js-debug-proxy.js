// Pont DAP entre EuropaIDE et js-debug (l'adaptateur JavaScript de VS Code).
//
// js-debug fonctionne en serveur TCP et ouvre une session « enfant » par
// processus débogué (requête inverse startDebugging). L'hôte d'EuropaIDE ne
// gère qu'une session sur stdin/stdout : ce pont lance le serveur, s'y
// connecte, et quand js-debug demande une session enfant, l'ouvre lui-même
// puis y dirige les requêtes de l'hôte (points d'arrêt, pas à pas, piles…).
//
// Usage : node js-debug-proxy.js <chemin de dapDebugServer.js>
"use strict";
const { spawn } = require("node:child_process");
const net = require("node:net");

const serverScript = process.argv[2];
let hostInit = null;      // arguments d'initialize envoyés par l'hôte
let parent = null;        // connexion de la session principale
let child = null;         // connexion de la session enfant (le programme)
let internalSeq = 1_000_000_000;
const internal = new Set(); // requêtes du pont : réponses non relayées
let terminated = false;
let server = null;

function log(text) {
  process.stderr.write(`js-debug-proxy : ${text}\n`);
}

// ── Cadrage DAP (Content-Length) ──
function frame(msg) {
  const body = Buffer.from(JSON.stringify(msg), "utf8");
  return Buffer.concat([Buffer.from(`Content-Length: ${body.length}\r\n\r\n`, "ascii"), body]);
}
function reader(onMessage) {
  let buf = Buffer.alloc(0);
  return (chunk) => {
    buf = Buffer.concat([buf, chunk]);
    for (;;) {
      const sep = buf.indexOf("\r\n\r\n");
      if (sep < 0) return;
      const m = /Content-Length:\s*(\d+)/i.exec(buf.subarray(0, sep).toString("ascii"));
      const len = m ? Number(m[1]) : 0;
      if (buf.length < sep + 4 + len) return;
      const body = buf.subarray(sep + 4, sep + 4 + len).toString("utf8");
      buf = buf.subarray(sep + 4 + len);
      try {
        onMessage(JSON.parse(body));
      } catch (e) {
        log(e.stack);
      }
    }
  };
}

const toHost = (msg) => process.stdout.write(frame(msg));

function sendInternal(conn, command, args) {
  const seq = internalSeq++;
  internal.add(seq);
  conn.write(frame({ seq, type: "request", command, arguments: args }));
}

function fromAdapter(conn, msg) {
  if (msg.type === "response") {
    if (internal.delete(msg.request_seq)) {
      if (!msg.success) log(`${msg.command} : ${msg.message}`);
      return;
    }
    toHost(msg);
  } else if (msg.type === "event") {
    if (msg.event === "terminated" || msg.event === "exited") {
      if (msg.event === "terminated") {
        if (terminated) return;
        terminated = true;
      }
    }
    toHost(msg);
  } else if (msg.type === "request") {
    // Requête inverse de js-debug.
    if (msg.command === "startDebugging") {
      conn.write(frame({ seq: internalSeq++, type: "response", request_seq: msg.seq, command: msg.command, success: true }));
      startChild(msg.arguments);
    } else {
      conn.write(frame({ seq: internalSeq++, type: "response", request_seq: msg.seq, command: msg.command, success: false,
        message: `${msg.command} n'est pas pris en charge` }));
    }
  }
}

function connect(port) {
  return new Promise((resolve, reject) => {
    let attempts = 0;
    const tryOnce = () => {
      const s = net.connect(port, "127.0.0.1");
      s.once("connect", () => {
        s.setNoDelay(true);
        resolve(s);
      });
      s.once("error", (e) => {
        if (++attempts > 100) reject(e);
        else setTimeout(tryOnce, 100);
      });
    };
    tryOnce();
  });
}

let port = 0;
async function startChild(args) {
  if (child) child.destroy();
  const c = await connect(port);
  child = c;
  c.on("data", reader((m) => fromAdapter(c, m)));
  c.on("close", () => {
    if (child === c) child = null;
  });
  sendInternal(c, "initialize", { ...hostInit, supportsStartDebuggingRequest: true });
  sendInternal(c, args.request || "launch", args.configuration);
}

// Port libre pour le serveur js-debug.
function freePort() {
  return new Promise((resolve, reject) => {
    const s = net.createServer();
    s.once("error", reject);
    s.listen(0, "127.0.0.1", () => {
      const p = s.address().port;
      s.close(() => resolve(p));
    });
  });
}

const pending = []; // requêtes de l'hôte reçues avant la connexion

function fromHost(msg) {
  if (msg.type !== "request") return;
  if (msg.command === "initialize") {
    hostInit = msg.arguments || {};
    msg.arguments = { ...hostInit, supportsStartDebuggingRequest: true };
  }
  if (msg.command === "disconnect" || msg.command === "terminate") {
    if (child) sendInternal(child, msg.command, msg.arguments || {});
    if (parent) parent.write(frame(msg));
    if (msg.command === "disconnect") setTimeout(shutdown, 2000);
    return;
  }
  const target = child || parent;
  if (!target) pending.push(msg);
  else target.write(frame(msg));
}

function shutdown() {
  if (server && server.exitCode === null) server.kill();
  process.exit(0);
}

async function main() {
  if (!serverScript) {
    log("chemin de dapDebugServer.js manquant");
    process.exit(2);
  }
  port = await freePort();
  server = spawn(process.execPath, [serverScript, String(port), "127.0.0.1"], { stdio: ["ignore", "pipe", "pipe"], windowsHide: true });
  server.stdout.on("data", (d) => log(d.toString("utf8").trim()));
  server.stderr.on("data", (d) => log(d.toString("utf8").trim()));
  server.on("exit", (code) => {
    log(`serveur js-debug terminé (code ${code})`);
    process.exit(0);
  });
  parent = await connect(port);
  parent.on("data", reader((m) => fromAdapter(parent, m)));
  parent.on("close", shutdown);
  for (const m of pending.splice(0)) (child || parent).write(frame(m));
}

process.stdin.on("data", reader(fromHost));
process.stdin.on("end", shutdown);
main().catch((e) => {
  log(e.stack || String(e));
  process.exit(1);
});
