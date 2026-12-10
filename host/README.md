# qnx-xray MCP server

A stdio MCP server that lets Claude Code, Codex or any MCP client build, deploy, run and inspect programs on a QNX 8.0 target. A program that hangs never hangs the agent: runs have hard timeouts and leave the hung process running, so the agent can ask `qnx_xray` who is waiting on whom.

## Needs

- [bun](https://bun.sh) on the host. Install the dependencies once with `cd host && bun install`.
- The QNX SDP 8.0 (`qnxsdp-env.sh`) for `qnx_build`.
- A QNX target that you can reach with key-based ssh. See the top-level README for a QEMU target.
- `xrayd` and `xray` copied to `/tmp` on the target, for `qnx_xray`.

## Register with Claude Code

```sh
claude mcp add qnx-xray \
  -e XRAY_VM_DIR=$HOME/qnx/vm \
  -e XRAY_SDP_ENV=$HOME/qnx800/qnxsdp-env.sh \
  -- bun /path/to/qnx-xray/host/src/server.ts
```

## Settings (environment)

| Variable | Default | Meaning |
|---|---|---|
| `XRAY_VM_DIR` | `$HOME/qnx/vm` | Directory of the target image and its ssh key |
| `XRAY_TARGET` | `127.0.0.1` | Target host |
| `XRAY_PORT` | `2222` | Target ssh port |
| `XRAY_USER` | `root` | Target user |
| `XRAY_KEY` | `$XRAY_VM_DIR/id_qnx` | ssh private key |
| `XRAY_SDP_ENV` | `$HOME/qnx800/qnxsdp-env.sh` | QNX SDP environment script |
| `XRAY_BUILD_DIR` | `$HOME/qnx/build` | Where `qnx_build` writes binaries (`<dir>/<arch>/<output>`) |

## Tools

| Tool | What it does |
|---|---|
| `qnx_build` | Compiles source files with `qcc` for `x86_64` or `aarch64le`. Returns the output path, or the compiler errors verbatim. |
| `qnx_deploy` | Copies host files to the target with scp (default `/tmp`). |
| `qnx_run` | Runs a command on the target. In the foreground it returns stdout, stderr and the exit code, or a timeout result that leaves the process running. With `background` it returns the pid and the first output lines. |
| `qnx_kill` | Stops processes by pid or name with `slay`. |
| `qnx_ps` | Lists every process and thread (`pidin`). |
| `qnx_slog` | Shows the end of the system log (`slog2info`). |
| `qnx_xray` | Reads `summary`, `graph`, `cycles` or `inversions` from `/dev/xray`. Starts `/tmp/xrayd` if needed, and falls back to the `/tmp/xray` CLI. |
| `qnx_target_info` | Shows uname, the CPU count, and whether xrayd is running. |

## Test

The tests use the live target that the variables above configure:

```sh
cd host && bun test
```
