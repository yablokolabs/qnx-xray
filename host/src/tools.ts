// The operations behind each MCP tool. Each returns plain data; server.ts turns it into tool results.
import { existsSync, mkdirSync, statSync } from "node:fs";
import { basename, join, resolve } from "node:path";
import { config } from "./config";
import { execArgv } from "./exec";
import { newMarker, parseSections, scp, shQuote, ssh, transportError } from "./target";

export class ToolError extends Error {}

const OUTPUT_LIMIT = 65536;

async function remote(script: string, timeoutMs: number): Promise<{ code: number | null; stdout: string; stderr: string }> {
  const r = await ssh(script, timeoutMs);
  const err = transportError(r, timeoutMs);
  if (err) throw new ToolError(err);
  return r;
}

// ---- qnx_build ----

export const ARCHES = ["x86_64", "aarch64le"] as const;
export type Arch = (typeof ARCHES)[number];

export interface BuildResult {
  ok: boolean;
  output_path?: string;
  exit_code?: number | null;
  compiler_output: string;
}

export async function build(sources: string[], output: string, flags: string[], arch: Arch): Promise<BuildResult> {
  const c = config();
  if (!existsSync(c.sdpEnv)) {
    throw new ToolError(`QNX SDP environment script not found at ${c.sdpEnv}. Set XRAY_SDP_ENV to the path of qnxsdp-env.sh.`);
  }
  const srcs = sources.map((s) => resolve(s));
  const missing = srcs.filter((s) => !existsSync(s));
  if (missing.length) throw new ToolError(`source file not found: ${missing.join(", ")}`);
  const outDir = join(c.buildDir, arch);
  mkdirSync(outDir, { recursive: true });
  const outPath = join(outDir, output);
  // The SDP env script must be sourced by a shell; every value reaches qcc as a positional argument.
  const script = '. "$1" >/dev/null || { echo "cannot source QNX SDP env: $1" >&2; exit 127; }; shift; exec qcc "$@"';
  const r = await execArgv(
    ["bash", "-c", script, "qnx-build", c.sdpEnv, `-Vgcc_nto${arch}`, ...flags, "-o", outPath, ...srcs],
    180_000,
  );
  const compilerOutput = (r.stderr + r.stdout).trimEnd();
  if (r.timedOut) return { ok: false, exit_code: null, compiler_output: `qcc did not finish within 180s and was killed\n${compilerOutput}` };
  if (r.code !== 0) return { ok: false, exit_code: r.code, compiler_output: compilerOutput };
  return { ok: true, output_path: outPath, compiler_output: compilerOutput };
}

// ---- qnx_deploy ----

export async function deploy(paths: string[], destDir: string): Promise<{ ok: true; remote_paths: string[] }> {
  const locals = paths.map((p) => resolve(p));
  for (const p of locals) {
    if (!existsSync(p) || !statSync(p).isFile()) throw new ToolError(`not a local file: ${p}`);
  }
  const r = await scp(locals, destDir, 120_000);
  if (r.timedOut) throw new ToolError("scp did not finish within 120s and was killed");
  if (r.code !== 0) throw new ToolError(`scp failed (exit ${r.code}): ${r.stderr.trim()}`);
  return { ok: true, remote_paths: locals.map((p) => `${destDir.replace(/\/+$/, "")}/${basename(p)}`) };
}

// ---- qnx_run ----

const SHELL_BUILTINS = new Set(["cd", "export", "set", "unset", "ulimit", "umask", "alias", ".", "source", "eval", "exit", "if", "for", "while", "until", "case", "trap", "wait", "read"]);

/**
 * A command with no shell syntax is run with "exec" so the reported pid is the program's own pid.
 * QNX sh does not do this by itself for "sh -c".
 */
export function isSimpleCommand(command: string): boolean {
  if (/[;&|<>()`$\n\\{}*?\[\]~]/.test(command)) return false;
  const first = command.trim().split(/\s+/)[0] ?? "";
  return first !== "" && !first.includes("=") && !SHELL_BUILTINS.has(first);
}

export interface RunResult {
  pid: number | null;
  running: boolean;
  exit_code: number | null;
  timed_out?: boolean;
  stdout?: string;
  stderr?: string;
  first_output_lines?: string[];
  output_dir?: string;
  note: string;
}

export async function run(command: string, timeoutS: number, background: boolean): Promise<RunResult> {
  const m = newMarker();
  const cmd = isSimpleCommand(command) ? `exec ${command.trim()}` : command;
  // The waiter subshell records the pid, waits for that pid and stores its exit code.
  // It is double-forked: a subshell forked straight from the login shell keeps QNX sh's saved copies of the
  // ssh session's stdout/stderr (fds 11 and 12), and ssh would then stay open until the program exits.
  const script = [
    `CMD=${shQuote(cmd)}`,
    `d=$(mktemp -d /tmp/qnx-xray-run.XXXXXX) || exit 90`,
    `( ( sh -c "$CMD" </dev/null >"$d/stdout" 2>"$d/stderr" & p=$!; echo $p >"$d/pid"; wait "$p"; echo $? >"$d/rc" ) </dev/null >/dev/null 2>&1 & ) </dev/null >/dev/null 2>&1`,
    `n=0; while [ ! -s "$d/pid" ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n+1)); done`,
    // A sleep process marks the deadline, so the wait does not drift with the cost of each poll.
    `sleep ${timeoutS} </dev/null >/dev/null 2>&1 & t=$!`,
    `while [ ! -f "$d/rc" ] && kill -0 $t 2>/dev/null; do`,
    background ? `  if [ -s "$d/stdout" ] || [ -s "$d/stderr" ]; then sleep 0.3; break; fi` : `  :`,
    `  sleep 0.2; done`,
    `kill $t 2>/dev/null`,
    `p=$(cat "$d/pid")`,
    `echo "${m} pid"; echo "$p"`,
    `echo "${m} dir"; echo "$d"`,
    `if [ -f "$d/rc" ]; then echo "${m} rc"; cat "$d/rc"; fi`,
    `if kill -0 "$p" 2>/dev/null; then echo "${m} running"; fi`,
    `echo "${m} stdout"; head -c ${OUTPUT_LIMIT} "$d/stdout"; echo`,
    `echo "${m} stderr"; head -c ${OUTPUT_LIMIT} "$d/stderr"; echo`,
    `echo "${m} end"`,
    background ? `` : `if [ -f "$d/rc" ]; then rm -rf "$d"; fi`,
  ].join("\n");
  const r = await remote(script, (timeoutS + 15) * 1000);
  const s = parseSections(r.stdout, m);
  if (!s.has("end")) throw new ToolError(`remote run script failed (exit ${r.code}): ${r.stderr.trim() || r.stdout.trim()}`);
  const pid = Number.parseInt(s.get("pid") ?? "", 10);
  const rc = s.has("rc") ? Number.parseInt(s.get("rc")!, 10) : null;
  const running = s.has("running");
  const stdout = (s.get("stdout") ?? "").replace(/\n$/, "");
  const stderr = (s.get("stderr") ?? "").replace(/\n$/, "");
  const dir = s.get("dir")?.trim();
  const pidNote = cmd.startsWith("exec ") ? "pid is the program's own pid" : "pid is the wrapping sh (the command uses shell syntax); use qnx_ps to find its children";
  if (background) {
    return {
      pid: Number.isNaN(pid) ? null : pid,
      running,
      exit_code: rc,
      first_output_lines: (stdout + (stderr ? `\n${stderr}` : "")).split("\n").filter((l) => l !== "").slice(0, 20),
      output_dir: dir,
      note: running
        ? `started in the background; ${pidNote}. Full output keeps growing in ${dir}/stdout and ${dir}/stderr.`
        : `the program already exited with code ${rc}`,
    };
  }
  const timedOut = rc === null;
  return {
    pid: Number.isNaN(pid) ? null : pid,
    running,
    exit_code: rc,
    timed_out: timedOut,
    stdout,
    stderr,
    output_dir: timedOut ? dir : undefined,
    note: timedOut
      ? `no exit after ${timeoutS}s; the process was left ${running ? "running" : "in an unknown state"} so you can inspect it (qnx_xray, qnx_ps), then stop it with qnx_kill. ${pidNote}. Output keeps growing in ${dir}/stdout and ${dir}/stderr.`
      : `exited with code ${rc}`,
  };
}

// ---- qnx_kill ----

export async function kill(target: string): Promise<{ matched_pids: number[]; still_alive: number[] }> {
  const by = /^\d+$/.test(target) ? "pid" : "name";
  const m = newMarker();
  const t = shQuote(target);
  const script = [
    `pids=$(slay -m ${by} -p ${t} 2>/dev/null)`,
    `slay -m ${by} -f -Q ${t} >/dev/null 2>&1`,
    `sleep 0.3`,
    `echo "${m} matched"; for p in $pids; do echo $p; done`,
    `echo "${m} alive"; for p in $pids; do kill -0 $p 2>/dev/null && echo $p; done`,
    `echo "${m} end"`,
  ].join("\n");
  const r = await remote(script, 20_000);
  const s = parseSections(r.stdout, m);
  if (!s.has("end")) throw new ToolError(`remote kill script failed (exit ${r.code}): ${r.stderr.trim()}`);
  const nums = (k: string) => (s.get(k) ?? "").split("\n").map((l) => Number.parseInt(l, 10)).filter((n) => !Number.isNaN(n));
  return { matched_pids: nums("matched"), still_alive: nums("alive") };
}

// ---- qnx_ps, qnx_slog ----

export async function ps(): Promise<string> {
  const r = await remote("pidin", 20_000);
  if (r.code !== 0) throw new ToolError(`pidin failed (exit ${r.code}): ${r.stderr.trim()}`);
  return r.stdout.split("\n").map((l) => l.trimEnd()).join("\n").trimEnd();
}

export async function slog(lines: number): Promise<string> {
  const r = await remote(`slog2info | tail -n ${lines}`, 20_000);
  if (r.code !== 0) throw new ToolError(`slog2info failed (exit ${r.code}): ${r.stderr.trim()}`);
  return r.stdout.trimEnd();
}

// ---- qnx_xray ----

export const VIEWS = ["summary", "graph", "cycles", "inversions"] as const;
export type View = (typeof VIEWS)[number];

export async function xray(view: View): Promise<{ source: string; output: string }> {
  const m = newMarker();
  const f = `/dev/xray/${view}`;
  const script = [
    `if [ ! -e ${f} ] && [ -x /tmp/xrayd ]; then`,
    `  /tmp/xrayd </dev/null >/dev/null 2>&1`,
    `  n=0; while [ ! -e ${f} ] && [ $n -lt 30 ]; do sleep 0.1; n=$((n+1)); done`,
    `fi`,
    `if [ -e ${f} ]; then echo "${m} source"; echo ${f}; echo "${m} output"; cat ${f}; exit $?; fi`,
    // The CLI exits 3 when it finds a cycle or inversion; that is a normal result.
    `if [ -x /tmp/xray ]; then echo "${m} source"; echo /tmp/xray; echo "${m} output"; /tmp/xray ${view}; rc=$?; [ $rc = 3 ] && exit 0; exit $rc; fi`,
    `echo "neither ${f} nor /tmp/xray is available; deploy xrayd or xray to /tmp" >&2; exit 127`,
  ].join("\n");
  const r = await remote(script, 30_000);
  const s = parseSections(r.stdout, m);
  if (r.code !== 0 || !s.has("output")) throw new ToolError(`xray ${view} failed (exit ${r.code}): ${r.stderr.trim()}`);
  return { source: (s.get("source") ?? "").trim(), output: s.get("output")!.trimEnd() };
}

// ---- qnx_target_info ----

export async function targetInfo(): Promise<{ uname: string; cpus: number; xrayd_running: boolean; xrayd_pids: number[]; dev_xray: string[] }> {
  const m = newMarker();
  const script = [
    `echo "${m} uname"; uname -a`,
    `echo "${m} cpus"; pidin info | grep -c Processor`,
    `echo "${m} xrayd"; pidin -f an | awk '$2 ~ /(^|\\/)xrayd$/ { print $1 }'`,
    `echo "${m} dev"; ls /dev/xray 2>/dev/null`,
    `echo "${m} end"`,
  ].join("\n");
  const r = await remote(script, 20_000);
  const s = parseSections(r.stdout, m);
  if (!s.has("end")) throw new ToolError(`remote info script failed (exit ${r.code}): ${r.stderr.trim()}`);
  const pids = (s.get("xrayd") ?? "").split("\n").map((l) => Number.parseInt(l, 10)).filter((n) => !Number.isNaN(n));
  return {
    uname: (s.get("uname") ?? "").trim(),
    cpus: Number.parseInt(s.get("cpus") ?? "0", 10),
    xrayd_running: pids.length > 0,
    xrayd_pids: pids,
    dev_xray: (s.get("dev") ?? "").split("\n").map((l) => l.trim()).filter(Boolean),
  };
}
