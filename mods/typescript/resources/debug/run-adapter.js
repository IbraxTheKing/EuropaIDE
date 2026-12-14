// Adaptateur DAP minimal d'EuropaIDE pour « Exécuter sans débogage » :
// lance un fichier JavaScript ou TypeScript avec Node.js et relaie sa sortie,
// ou ouvre une page HTML dans le navigateur. Parle DAP sur stdin/stdout.
"use strict";
const { spawn } = require("node:child_process");
const path = require("node:path");

let seq = 1;
let child = null;
let ended = false;

function send(msg) {
  msg.seq = seq++;
  const body = Buffer.from(JSON.stringify(msg), "utf8");
  process.stdout.write(`Content-Length: ${body.length}\r\n\r\n`);
  process.stdout.write(body);
}
const event = (name, body = {}) => send({ type: "event", event: name, body });
const output = (text, category = "console") => event("output", { category, output: text });
function respond(req, body = {}, message) {
  send({ type: "response", request_seq: req.seq, command: req.command, success: !message, message, body });
}
function finish(code) {
  if (ended) return;
  ended = true;
  event("exited", { exitCode: code });
  event("terminated");
}

function openInBrowser(file) {
  const url = "file://" + (process.platform === "win32" ? "/" : "") + path.resolve(file).replace(/\\/g, "/");
  const [cmd, args] =
    process.platform === "win32" ? ["cmd", ["/c", "start", "", url]] :
    process.platform === "darwin" ? ["open", [url]] : ["xdg-open", [url]];
  const p = spawn(cmd, args, { stdio: "ignore", detached: true, windowsHide: true });
  p.on("error", (e) => output(`Ouverture du navigateur impossible : ${e.message}\n`, "stderr"));
  p.unref();
  output(`Ouvert dans le navigateur : ${url}\n`);
}

function launch(args) {
  if (args.openInBrowser) {
    openInBrowser(args.program);
    setTimeout(() => finish(0), 100);
    return;
  }
  const node = args.runtimeExecutable || process.execPath;
  const argv = [...(args.runtimeArgs || []), args.program, ...(args.args || [])];
  output(`> node ${argv.map((a) => (a.includes(" ") ? JSON.stringify(a) : a)).join(" ")}\n`);
  child = spawn(node, argv, {
    cwd: args.cwd || path.dirname(args.program),
    env: { ...process.env, FORCE_COLOR: "0", ...(args.env || {}) },
    windowsHide: true,
  });
  child.stdout.on("data", (d) => output(d.toString("utf8"), "stdout"));
  child.stderr.on("data", (d) => output(d.toString("utf8"), "stderr"));
  child.on("error", (e) => {
    output(`Lancement impossible : ${e.message}\n`, "stderr");
    finish(1);
  });
  child.on("exit", (code, signal) => {
    output(`\nProcessus terminé (${signal ? "signal " + signal : "code " + code}).\n`);
    finish(code ?? 1);
  });
}

function handle(req) {
  switch (req.command) {
    case "initialize":
      respond(req, { supportsConfigurationDoneRequest: true, supportsTerminateRequest: true });
      event("initialized");
      break;
    case "launch":
      respond(req);
      launch(req.arguments || {});
      break;
    case "threads":
      respond(req, { threads: [{ id: 1, name: "main" }] });
      break;
    case "setBreakpoints":
      respond(req, { breakpoints: ((req.arguments || {}).breakpoints || []).map((b) => ({ verified: false, line: b.line })) });
      break;
    case "terminate":
    case "disconnect":
      respond(req);
      if (child && child.exitCode === null) child.kill();
      else finish(0);
      if (req.command === "disconnect") setTimeout(() => process.exit(0), 200);
      break;
    default:
      respond(req);
  }
}

let buf = Buffer.alloc(0);
process.stdin.on("data", (chunk) => {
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
      handle(JSON.parse(body));
    } catch (e) {
      process.stderr.write(`run-adapter : ${e.stack}\n`);
    }
  }
});
process.stdin.on("end", () => {
  if (child && child.exitCode === null) child.kill();
  process.exit(0);
});
