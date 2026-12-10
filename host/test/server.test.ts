// Drives the real server over stdio with the MCP SDK client, against the live QNX target
// configured by the XRAY_* environment variables.
import { afterAll, beforeAll, describe, expect, setDefaultTimeout, test } from "bun:test";
import { mkdtempSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";

// Each test drives a live QNX target over ssh; bun's 5 s default is too short.
setDefaultTimeout(120_000);

const SERVER = resolve(import.meta.dir, "../src/server.ts");
const REPO = resolve(import.meta.dir, "../..");

let client: Client;

beforeAll(async () => {
  client = new Client({ name: "qnx-xray-test", version: "0.0.0" });
  await client.connect(
    new StdioClientTransport({ command: process.execPath, args: [SERVER], env: { ...process.env } as Record<string, string> }),
  );
});

afterAll(async () => {
  await client?.close();
});

type ToolResult = { content: { type: string; text: string }[]; isError?: boolean };

async function call(name: string, args: Record<string, unknown> = {}): Promise<ToolResult> {
  return (await client.callTool({ name, arguments: args }, undefined, { timeout: 120_000 })) as ToolResult;
}

function jsonOf(r: ToolResult): any {
  return JSON.parse(r.content[0]!.text);
}

async function cyclesFor(pid: number): Promise<any[]> {
  const r = await call("qnx_xray", { view: "cycles" });
  expect(r.isError).toBeFalsy();
  return jsonOf(r).cycles.filter((c: any) => c.threads.some((t: any) => t.pid === pid));
}

async function pollUntil<T>(fn: () => Promise<T>, done: (v: T) => boolean, deadlineMs: number): Promise<T> {
  const end = Date.now() + deadlineMs;
  let v = await fn();
  while (!done(v) && Date.now() < end) {
    await Bun.sleep(500);
    v = await fn();
  }
  return v;
}

describe("qnx-xray MCP server", () => {
  test("tools/list returns the 8 tools, each with a description", async () => {
    const { tools } = await client.listTools();
    expect(tools.map((t) => t.name).sort()).toEqual(
      ["qnx_build", "qnx_deploy", "qnx_kill", "qnx_ps", "qnx_run", "qnx_slog", "qnx_target_info", "qnx_xray"].sort(),
    );
    for (const t of tools) expect((t.description ?? "").length).toBeGreaterThan(40);
  });

  test("qnx_target_info reports the live target", async () => {
    const r = await call("qnx_target_info");
    expect(r.isError).toBeFalsy();
    const info = jsonOf(r);
    expect(info.uname).toContain("QNX");
    expect(info.cpus).toBeGreaterThan(0);
    expect(typeof info.xrayd_running).toBe("boolean");
  });

  test("qnx_build on a broken C file returns the compiler error text", async () => {
    const dir = mkdtempSync(join(tmpdir(), "qnx-xray-test-"));
    const src = join(dir, "broken.c");
    writeFileSync(src, "int main(void) {\n    return undeclared_symbol;\n}\n");
    const r = await call("qnx_build", { sources: [src], output: "broken" });
    expect(r.isError).toBe(true);
    const out = jsonOf(r);
    expect(out.ok).toBe(false);
    expect(out.compiler_output).toContain("broken.c:2");
    expect(out.compiler_output).toContain("undeclared_symbol");
    expect(out.compiler_output).toMatch(/error/);
  });

  test("qnx_run on a hanging program with timeout 3s returns within ~6s and reports it still running", async () => {
    const t0 = Date.now();
    const r = await call("qnx_run", { command: "sleep 60", timeout_s: 3 });
    const elapsed = Date.now() - t0;
    expect(r.isError).toBeFalsy();
    const out = jsonOf(r);
    expect(elapsed).toBeLessThan(6000);
    expect(elapsed).toBeGreaterThanOrEqual(3000);
    expect(out.timed_out).toBe(true);
    expect(out.running).toBe(true);
    expect(out.exit_code).toBeNull();
    expect(out.pid).toBeGreaterThan(0);
    // It really is still running on the target, and it is the sleep program itself.
    const ps = (await call("qnx_ps")).content[0]!.text;
    expect(ps).toMatch(new RegExp(`^\\s*${out.pid}\\s+1\\s+\\S*sleep\\b`, "m"));
    const k = jsonOf(await call("qnx_kill", { target: out.pid }));
    expect(k.matched_pids).toEqual([out.pid]);
    expect(k.still_alive).toEqual([]);
  });

  test("qnx_run in the foreground returns output and exit code of a short command", async () => {
    const out = jsonOf(await call("qnx_run", { command: "echo hello; echo oops >&2; exit 7", timeout_s: 5 }));
    expect(out.timed_out).toBe(false);
    expect(out.running).toBe(false);
    expect(out.exit_code).toBe(7);
    expect(out.stdout).toBe("hello");
    expect(out.stderr).toBe("oops");
  });

  test("end to end: build abba, deploy, run in background, see the deadlock, kill, see it gone", async () => {
    const name = "abba-mcp";
    await call("qnx_kill", { target: name }); // leftovers from an earlier run would block the deploy

    const b = await call("qnx_build", { sources: [join(REPO, "fixtures/abba.c")], output: name, flags: ["-O2", "-g", "-Wall"] });
    expect(b.isError).toBeFalsy();
    const built = jsonOf(b);
    expect(built.ok).toBe(true);
    expect(built.output_path).toEndWith(`/x86_64/${name}`);

    const d = await call("qnx_deploy", { paths: [built.output_path] });
    expect(d.isError).toBeFalsy();
    expect(jsonOf(d).remote_paths).toEqual([`/tmp/${name}`]);

    const r = jsonOf(await call("qnx_run", { command: `/tmp/${name} 30`, background: true, timeout_s: 5 }));
    expect(r.running).toBe(true);
    const ready = r.first_output_lines.find((l: string) => l.startsWith("READY"));
    expect(ready).toBeDefined();
    const readyPid = Number(/pid=(\d+)/.exec(ready)![1]);
    const readyTids = /tids=([\d,]+)/.exec(ready)![1]!.split(",").map(Number).sort();
    expect(r.pid).toBe(readyPid);

    const cycles = await pollUntil(() => cyclesFor(r.pid), (c) => c.length > 0, 10_000);
    expect(cycles.length).toBe(1);
    const threads = cycles[0].threads;
    expect(threads.length).toBe(2);
    for (const t of threads) expect(t.pid).toBe(r.pid);
    expect(threads.map((t: any) => t.tid).sort()).toEqual(readyTids);

    const k = jsonOf(await call("qnx_kill", { target: r.pid }));
    expect(k.matched_pids).toEqual([r.pid]);
    expect(k.still_alive).toEqual([]);

    const after = await pollUntil(() => cyclesFor(r.pid), (c) => c.length === 0, 10_000);
    expect(after).toEqual([]);
  });
});
