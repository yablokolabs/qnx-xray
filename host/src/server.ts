#!/usr/bin/env bun
// qnx-xray MCP server (stdio): build, deploy, run and inspect programs on a QNX 8.0 target.
// stdout carries the MCP protocol; diagnostics go to stderr only.
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { StdioServerTransport } from "@modelcontextprotocol/sdk/server/stdio.js";
import { z } from "zod";
import { ARCHES, build, deploy, kill, ps, run, slog, targetInfo, ToolError, VIEWS, xray } from "./tools";

type Content = { type: "text"; text: string };
type Result = { content: Content[]; isError?: boolean };

const text = (t: string): Content => ({ type: "text", text: t });
const json = (v: unknown): Content => text(JSON.stringify(v, null, 2));

async function guarded(fn: () => Promise<Result>): Promise<Result> {
  try {
    return await fn();
  } catch (e) {
    const msg = e instanceof ToolError ? e.message : `internal error: ${e instanceof Error ? e.stack ?? e.message : String(e)}`;
    return { content: [text(msg)], isError: true };
  }
}

export function createServer(): McpServer {
  const server = new McpServer({ name: "qnx-xray", version: "0.1.0" });

  server.registerTool(
    "qnx_build",
    {
      description:
        "Cross-compile C/C++ source files on the host for the QNX 8.0 target with qcc (the QNX SDP environment is sourced for you). " +
        "Returns {ok:true, output_path} on success; on failure returns ok:false and the compiler errors verbatim in compiler_output. " +
        "The binary goes to $XRAY_BUILD_DIR/<arch>/<output> (default ~/qnx/build). Pass output_path to qnx_deploy next.",
      inputSchema: {
        sources: z.array(z.string().min(1)).min(1).describe("Host paths of the source files; relative paths resolve against the server's working directory"),
        output: z.string().regex(/^[A-Za-z0-9._-]+$/, "a file name without slashes").describe("Name of the output binary, e.g. 'abba'"),
        flags: z.array(z.string()).default([]).describe("Extra qcc arguments, one per element, e.g. ['-O2', '-g', '-Wall']"),
        arch: z.enum(ARCHES).default("x86_64").describe("Target architecture"),
      },
    },
    ({ sources, output, flags, arch }) =>
      guarded(async () => {
        const r = await build(sources, output, flags, arch);
        return { content: [json(r)], isError: !r.ok };
      }),
  );

  server.registerTool(
    "qnx_deploy",
    {
      description:
        "Copy host files to the QNX target with scp. Returns the remote paths. " +
        "Copying over a binary that is still running on the target can fail; stop it first with qnx_kill or deploy under a new name.",
      inputSchema: {
        paths: z.array(z.string().min(1)).min(1).describe("Host file paths to copy"),
        dest_dir: z.string().regex(/^\/[A-Za-z0-9._\/-]*$/, "an absolute target directory").default("/tmp").describe("Directory on the target"),
      },
    },
    ({ paths, dest_dir }) => guarded(async () => ({ content: [json(await deploy(paths, dest_dir))] })),
  );

  server.registerTool(
    "qnx_run",
    {
      description:
        "Run a shell command on the QNX target over ssh. A hanging program never hangs this tool. " +
        "background=false: waits up to timeout_s and returns stdout, stderr and exit_code; if it has not exited by then it returns " +
        "timed_out:true and running:true with its pid and LEAVES THE PROCESS RUNNING so you can inspect it (qnx_xray, qnx_ps), then stop it with qnx_kill. " +
        "background=true: starts the command detached and returns its pid and the first output lines as soon as it prints something (or after timeout_s). " +
        "For a plain command such as '/tmp/abba 30' the pid is the program's own pid. Programs writing to a file are block-buffered; flush stdout to see output early.",
      inputSchema: {
        command: z.string().min(1).describe("Command line for the target's sh, e.g. '/tmp/abba 30'"),
        timeout_s: z.number().positive().max(600).default(10).describe("Seconds to wait for exit (foreground) or for first output (background)"),
        background: z.boolean().default(false).describe("Start detached and return the pid instead of waiting for exit"),
      },
    },
    ({ command, timeout_s, background }) => guarded(async () => ({ content: [json(await run(command, timeout_s, background))] })),
  );

  server.registerTool(
    "qnx_kill",
    {
      description:
        "Stop processes on the QNX target with slay (SIGTERM), by pid or by process name (e.g. 'abba'). " +
        "Returns matched_pids (empty when nothing matched) and still_alive (pids that survived the signal).",
      inputSchema: {
        target: z
          .union([z.number().int().positive(), z.string().regex(/^[A-Za-z0-9._\/-]+$/, "a process name or pid")])
          .describe("Process id or process name"),
      },
    },
    ({ target }) => guarded(async () => ({ content: [json(await kill(String(target)))] })),
  );

  server.registerTool(
    "qnx_ps",
    {
      description: "List every process and thread on the QNX target (pidin): pid, tid, name, priority, state, and what each blocked thread waits on.",
      inputSchema: {},
    },
    () => guarded(async () => ({ content: [text(await ps())] })),
  );

  server.registerTool(
    "qnx_slog",
    {
      description: "Show the last lines of the QNX system log (slog2info).",
      inputSchema: { lines: z.number().int().min(1).max(5000).default(50).describe("Number of lines from the end") },
    },
    ({ lines }) => guarded(async () => ({ content: [text(await slog(lines))] })),
  );

  server.registerTool(
    "qnx_xray",
    {
      description:
        "Read the wait-for analysis of every thread on the QNX target. Views: 'summary' (human-readable text naming deadlocks and inversions by pid and tid), " +
        "'cycles' (JSON: deadlock cycles, each a list of threads with pid, tid, process, state, waits_for), 'inversions' (JSON: priority inversions), " +
        "'graph' (JSON: every waiting thread and what it waits for). Use it when a program hangs. " +
        "Reads /dev/xray/<view>; starts /tmp/xrayd if /dev/xray is missing, and falls back to the /tmp/xray CLI. " +
        "The first content item is the raw view output; the second names its source.",
      inputSchema: { view: z.enum(VIEWS).default("summary").describe("Which view to read") },
    },
    ({ view }) =>
      guarded(async () => {
        const r = await xray(view);
        return { content: [text(r.output), text(`source: ${r.source}`)] };
      }),
  );

  server.registerTool(
    "qnx_target_info",
    {
      description: "Check the QNX target: uname, CPU count, whether the xrayd resource manager is running, and which /dev/xray files exist.",
      inputSchema: {},
    },
    () => guarded(async () => ({ content: [json(await targetInfo())] })),
  );

  return server;
}

if (import.meta.main) {
  const server = createServer();
  await server.connect(new StdioServerTransport());
  console.error("qnx-xray MCP server running on stdio");
}
