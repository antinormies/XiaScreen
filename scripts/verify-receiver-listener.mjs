#!/usr/bin/env node
// Smoke test for XiaScreen receiver listener lifecycle: node scripts/verify-receiver-listener.mjs <path>.
// Child output is discarded entirely (stdout carries the one-time invitation token/QR).
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { once } from "node:events";
import { mkdtemp, rm } from "node:fs/promises";
import net from "node:net";
import os from "node:os";
import path from "node:path";
const HOST = "127.0.0.1";
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
async function bind(port) {
  const server = net.createServer();
  await new Promise((res, rej) => {
    server.once("error", rej).listen({ host: HOST, port, exclusive: true }, res);
  });
  return server;
}
const closeServer = (server) => new Promise((res, rej) =>
  !server?.listening ? res() : server.close((err) => (err ? rej(err) : res())));
async function tcpOpen(port) {
  const socket = net.createConnection({ host: HOST, port });
  try { await once(socket, "connect", { signal: AbortSignal.timeout(750) }); return true; }
  catch { return false; }
  finally { socket.destroy(); }
}
async function waitTcp(port, expected) {
  const deadline = Date.now() + 3000;
  do {
    if (await tcpOpen(port) === expected) return;
    await sleep(50);
  } while (Date.now() < deadline);
  assert.fail(`Expected TCP ${HOST}:${port} to be ${expected ? "open" : "closed"}`);
}
async function request(port, method, route, expectedStatus) {
  const res = await fetch(`http://${HOST}:${port}${route}`, { method, signal: AbortSignal.timeout(2500), body: method === "POST" ? "" : undefined });
  const data = await res.json();
  assert.equal(res.status, expectedStatus, `${method} ${route} status`);
  return data;
}
function assertState(body, listening, directPort, label) {
  assert.equal(body.listening, listening, `${label} listening`);
  assert.equal(body.directTlsPort, directPort, `${label} directTlsPort`);
}
async function health(port, listening, directPort, label) {
  const data = await request(port, "GET", "/health", 200);
  assert.equal(data.ok, true, `${label} health.ok`);
  assertState(data, listening, directPort, `${label} health`);
  return data;
}
async function waitHealth(port, directPort, alive) {
  const deadline = Date.now() + 10000;
  for (;;) {
    alive();
    try { return await health(port, true, directPort, "initial"); }
    catch (err) { if (Date.now() >= deadline) throw err; }
    await sleep(100);
  }
}
function assertInvitation(status, directPort) {
  const inv = status?.invitation;
  const ok = typeof inv?.token === "string" && inv.token.length > 0 &&
    typeof inv?.inviteId === "string" && inv.inviteId.length > 0;
  assert.equal(ok, true, "invitation present with token and inviteId");
  assert.equal(inv.port, directPort, "invitation port");
  return inv;
}
async function assertNoInvitation(port, label) {
  const status = await request(port, "GET", "/api/pair/status", 200);
  assert.ok(status.invitation === null, `${label} invitation`);
}
async function stopChild(child) {
  if (!child || child.exitCode !== null || child.signalCode !== null) return;
  child.kill("SIGTERM");
  await once(child, "exit", { signal: AbortSignal.timeout(3000) }).catch(() => {
    child.kill("SIGKILL");
    return once(child, "exit", { signal: AbortSignal.timeout(1000) }).catch(() => {});
  });
}
async function main() {
  const executable = process.argv[2];
  assert.equal(typeof executable === "string" && executable.length > 0, true,
    "usage: node scripts/verify-receiver-listener.mjs <path-to-xiascreen>");
  const servers = await Promise.all([bind(0), bind(0)]);
  const [httpPort, directPort] = servers.map((server) => server.address().port);
  await Promise.all(servers.map(closeServer));
  assert.equal(httpPort !== directPort, true, "distinct loopback ports");
  const tempRoot = await mkdtemp(path.join(os.tmpdir(), "xiascreen-listener-"));
  const env = { ...process.env, XDG_CONFIG_HOME: tempRoot, LOCALAPPDATA: tempRoot };
  let child = null, blocker = null;
  try {
    child = spawn(path.resolve(executable), [
      "--viewer", "browser", "--host", HOST, "--port", String(httpPort),
      "--direct-host", HOST, "--direct-port", String(directPort),
    ], { env, stdio: "ignore", windowsHide: true });
    let spawnError = null;
    child.once("error", (err) => { spawnError = err; });
    const alive = () => assert.equal(spawnError === null && child.exitCode === null && child.signalCode === null, true, "xiascreen exited during startup");
    await waitHealth(httpPort, directPort, alive); await waitTcp(directPort, true);
    const initial = assertInvitation(await request(httpPort, "GET", "/api/pair/status", 200), directPort);
    const off = await request(httpPort, "POST", "/api/pair/disconnect", 200);
    assertState(off, false, 0, "disconnect");
    await health(httpPort, false, 0, "post-disconnect");
    await waitTcp(directPort, false);
    await assertNoInvitation(httpPort, "post-disconnect");
    blocker = await bind(directPort);
    const conflict = await request(httpPort, "POST", "/api/pair/connect", 503);
    assert.equal(conflict.ok, false, "bind-conflict ok");
    await health(httpPort, false, 0, "bind-conflict");
    await assertNoInvitation(httpPort, "bind-conflict");
    await closeServer(blocker);
    blocker = null;
    const on = await request(httpPort, "POST", "/api/pair/connect", 200);
    assertState(on, true, directPort, "connect");
    await health(httpPort, true, directPort, "post-connect");
    await waitTcp(directPort, true);
    const renewed = assertInvitation(await request(httpPort, "GET", "/api/pair/status", 200), directPort);
    assert.equal(typeof renewed.token === "string" && renewed.token !== initial.token, true,
      "invitation token renewed");
    const again = await request(httpPort, "POST", "/api/pair/reconnect", 200);
    assertState(again, true, directPort, "reconnect");
    await health(httpPort, true, directPort, "post-reconnect");
    await waitTcp(directPort, true);
    console.log(JSON.stringify({ ok: true, httpPort, directPort }, null, 2));
  } finally {
    if (blocker) await closeServer(blocker).catch(() => {});
    await stopChild(child);
    await rm(tempRoot, { recursive: true, force: true, maxRetries: 3, retryDelay: 50 }).catch(() => {});
  }
}
await main().catch((err) => { console.error(`FAIL: ${err instanceof Error ? err.message : String(err)}`); process.exitCode = 1; });
