<p align="center"><img src="docs/brand/logo.png" alt="qnx-xray" width="600"></p>

# qnx-xray

**See who is waiting on whom on a QNX 8.0 system, and let an AI coding agent see it too.**

📘 **Codelab (30 min):** [docs/codelab.md](docs/codelab.md). Find, fix and prove a deadlock on QNX 8.0 by hand.

▶ **Demo video (2:25):** [youtu.be/3VFRWgA3WO4](https://youtu.be/3VFRWgA3WO4). Claude Code uses the qnx-xray MCP server to find and fix a deadlock on a live QNX 8.0 target.

QNX hangs are hard to see. A client is REPLY-blocked on a server that is SEND-blocked back. Two threads each hold the mutex the other wants. A high-priority thread starves because priority inheritance was turned off. `pidin` shows each thread's state, but nothing joins those states into a graph.

qnx-xray builds that graph from the kernel's own view and names the problems by pid and thread:

```
# cat /dev/xray/summary
threads: 118  waiting: 4  deadlocked: 2  cycles: 1  inversions: 0
DEADLOCK cycle 1:
  abba pid 2564118 tid 2 (prio 10) waits for mutex 0x5abb26b00c held by tid 3
  abba pid 2564118 tid 3 (prio 10) waits for mutex 0x5abb26b014 held by tid 2
```

## What is in the box

| Part | Where | What it does |
|---|---|---|
| `libxray` | `target/libxray` | Snapshots every thread with `DCMD_PROC_TIDSTATUS`, builds the wait-for graph, finds deadlock cycles and priority inversions |
| `xray` | `target/xray` | CLI: `xray summary`, `xray graph`, `xray cycles`, `xray inversions` (JSON except summary) |
| `xrayd` | `target/xrayd` | Resource manager: serves the same data at `/dev/xray/{graph,cycles,inversions,summary}`; every open is a fresh snapshot |
| fixtures | `fixtures/` | Programs that hang on purpose: AB-BA mutex deadlock, two-process SEND cycle, priority inversion (with and without inheritance) |
| MCP server | `host/` | Lets Claude, Codex or any MCP client build, deploy, run and query a QNX target. See [host/README.md](host/README.md) |

## Architecture

![How qnx-xray works: an AI agent calls the MCP server on the host, which reaches xrayd on the QNX 8.0 target over SSH; libxray builds the wait-for graph from procfs thread state](docs/diagrams/architecture.png)

Source: [docs/diagrams/architecture.html](docs/diagrams/architecture.html).

## How the graph is built

- **Message passing.** A SEND- or REPLY-blocked thread carries the server pid in `blocked.connect.pid`. A message wait is an OR-wait over the server's threads: if the server has a thread in RECEIVE on that channel, the sender can still make progress, so it is never reported as deadlocked.
- **Mutexes.** A MUTEX-blocked thread carries the address of the mutex owner word in `blocked.sync.id`. Its low 16 bits are the owner's thread id, read through `/proc/<pid>/as`.
- **Deadlock.** Liveness is a fixed point: a waiting thread is live if anything it waits on is live. Threads that are not live form cycles (strongly connected components) or wait behind one.
- **Priority inversion.** A waiter whose every holder runs at a lower priority. It is *active* when a ready or running thread with a priority between the two is starving the holder. When QNX priority inheritance is working, the holder is boosted and nothing is reported.

## Build

```sh
source ~/qnx800/qnxsdp-env.sh
make            # build/x86_64/{xray,xrayd,abba,sendcycle,inversion}
make ARCH=aarch64le
```

## Run on a QEMU QNX 8.0 target

```sh
mkdir -p ~/qnx/vm && cd ~/qnx/vm
mkqnximage --type=qemu --arch=x86_64 --ssh-ident=none
ssh-keygen -t ed25519 -N '' -f id_qnx   # then add id_qnx.pub to /data/home/root/.ssh/authorized_keys on the target
tools/run-qnx.sh &                      # SSH forwarded to 127.0.0.1:2222
tools/qnx-push build/x86_64/*
tools/qnx-ssh '/tmp/xrayd; cat /dev/xray/summary'
tests/run-fixtures.sh                   # needs jq on the host
```

Without KVM, QEMU 8.2's `-cpu max` mis-emulates an AVX2 code path and OpenSSL inside sshd crashes. `tools/run-qnx.sh` hides AVX2 from the guest in that case. With KVM it uses `-cpu host`.

Test evidence from a QNX 8.0 target is in `evidence/`.

## License

Apache-2.0
