# Codelab: find a deadlock on QNX 8.0 with a resource manager

**Time:** about 30 minutes. **Level:** you can build C code and use a shell.

## What you will learn

- How to boot a QNX 8.0 target in QEMU and build for it with `qcc`.
- How QNX reports why a thread is blocked (`pidin`, procfs `DCMD_PROC_TIDSTATUS`).
- How the `xrayd` resource manager turns that state into a wait-for graph under `/dev/xray`.
- How to find an AB-BA mutex deadlock, fix it, and prove the fix.
- How to see priority inversion, and how `PTHREAD_PRIO_INHERIT` removes it.
- Optional: how to give the same loop to an AI coding agent through MCP.

## What you need

- A Linux x86_64 host with QEMU.
- QNX SDP 8.0 (free non-commercial licence from qnx.com), installed at `~/qnx800`.
- `git`, `ssh`, `scp`. For the optional last step: [bun](https://bun.sh) and Claude Code.

## Step 1. Get the code and build it (3 min)

```sh
git clone https://github.com/yablokolabs/qnx-xray
cd qnx-xray
source ~/qnx800/qnxsdp-env.sh
make
ls build/x86_64
```

Expected:

```
abba  inversion  sendcycle  xray  xrayd
```

`make` runs `qcc -Vgcc_ntox86_64` for each program. `xrayd` is the resource manager, `xray` is a CLI with the same output, and the other three are programs that hang on purpose.

## Step 2. Boot a QNX 8.0 target in QEMU (10 min)

```sh
mkdir -p ~/qnx/vm && cd ~/qnx/vm
mkqnximage --type=qemu --arch=x86_64 --ssh-ident=none
ssh-keygen -t ed25519 -N '' -f id_qnx
```

Add `id_qnx.pub` to `/data/home/root/.ssh/authorized_keys` on the target (see the `mkqnximage` docs for how to add files to the image). Then start it from the repo:

```sh
cd ~/qnx-xray            # or wherever you cloned it
tools/run-qnx.sh &       # ssh is forwarded to 127.0.0.1:2222
tools/qnx-ssh uname -a
```

Expected:

```
QNX noname 8.0.0 ... x86pc x86_64
```

> Without KVM, QEMU's `-cpu max` mis-emulates an AVX2 path and sshd crashes. `tools/run-qnx.sh` hides AVX2 from the guest in that case.

## Step 3. Start the resource manager (2 min)

```sh
tools/qnx-push build/x86_64/xrayd build/x86_64/xray build/x86_64/abba
tools/qnx-ssh '/tmp/xrayd; ls /dev/xray; cat /dev/xray/summary'
```

Expected:

```
cycles
graph
inversions
summary
threads: 116  waiting: 2  deadlocked: 0  cycles: 0  inversions: 0
```

`xrayd` calls `resmgr_attach()` once for each of the four paths. Each `open()` takes a fresh snapshot, so `cat` always shows the system as it is now. The code is in `target/xrayd/main.c`.

## Step 4. Make a program hang (3 min)

`fixtures/abba.c` has two threads. One locks mutex `a` then `b`; the other locks `b` then `a`. A barrier makes sure both hold their first lock before they ask for the second.

```sh
tools/qnx-ssh '/tmp/abba 120 > /tmp/abba.log 2>&1 &'
tools/qnx-ssh 'cat /tmp/abba.log; pidin -p abba'
```

Expected:

```
READY abba pid=17170454 tids=2,3
     pid tid name      prio STATE   Blocked
17170454   1 tmp/abba   10r JOIN    2
17170454   2 tmp/abba   10r MUTEX   (0x29f1437008) 17170454-03 #
17170454   3 tmp/abba   10r MUTEX   (0x29f1437010) 17170454-02 #
```

`pidin` shows each thread on its own. You must join the rows yourself to see that tid 2 waits for tid 3 and tid 3 waits for tid 2.

## Step 5. Ask /dev/xray who is waiting on whom (3 min)

```sh
tools/qnx-ssh 'cat /dev/xray/summary'
```

Expected:

```
threads: 119  waiting: 4  deadlocked: 2  cycles: 1  inversions: 0
DEADLOCK cycle 1:
  abba pid 17170454 tid 2 (prio 10) waits for mutex 0x29f143700c held by tid 3
  abba pid 17170454 tid 3 (prio 10) waits for mutex 0x29f1437014 held by tid 2
```

For tools and agents, read JSON instead:

```sh
tools/qnx-ssh 'cat /dev/xray/cycles'
```

```json
{"version":1,"cycles":[{"threads":[
 {"pid":17170454,"tid":2,"process":"abba","prio":10,"state":"MUTEX","waits_for":{"kind":"mutex","pid":17170454,"tid":3,"addr":"0x29f143700c"}},
 {"pid":17170454,"tid":3,"process":"abba","prio":10,"state":"MUTEX","waits_for":{"kind":"mutex","pid":17170454,"tid":2,"addr":"0x29f1437014"}}]}],
 "stuck_behind_cycle":[]}
```

**How it works.** `libxray` (`target/libxray/xray.c`) opens `/proc/<pid>/ctl` for each process and calls `devctl(DCMD_PROC_TIDSTATUS)` for each thread. For a MUTEX-blocked thread, `blocked.sync.id` is the address of the mutex owner word. libxray reads that word through `/proc/<pid>/as`; its low 16 bits are the owner's thread id. For SEND- and REPLY-blocked threads, `blocked.connect.pid` names the server process. Threads that cannot make progress form strongly connected components (Tarjan's algorithm), which are reported as cycles.

Stop the hung program:

```sh
tools/qnx-ssh 'slay -f abba; cat /dev/xray/summary'
```

## Step 6. Fix the lock order and prove it (5 min)

Copy the fixture and make both threads take `a` before `b`. Remove the barrier, which only existed to force the hang:

```sh
mkdir -p work && cp fixtures/abba.c work/abba_fixed.c
```

```diff
 static void *take_ab(void *arg) {
     (void)arg;
     pthread_mutex_lock(&a);
-    pthread_barrier_wait(&both_locked);
     pthread_mutex_lock(&b);
+    pthread_mutex_unlock(&b);
+    pthread_mutex_unlock(&a);
     return NULL;
 }

 static void *take_ba(void *arg) {
     (void)arg;
-    pthread_mutex_lock(&b);
-    pthread_barrier_wait(&both_locked);
     pthread_mutex_lock(&a);
+    pthread_mutex_lock(&b);
+    pthread_mutex_unlock(&b);
+    pthread_mutex_unlock(&a);
     return NULL;
 }
@@ main
     pthread_join(t1, NULL);
+    pthread_join(t2, NULL);
+    printf("DONE\n");
```

Build, copy and run it ten times:

```sh
qcc -Vgcc_ntox86_64 -O2 -Wall -o build/x86_64/abba_fixed work/abba_fixed.c
tools/qnx-push build/x86_64/abba_fixed
tools/qnx-ssh 'for i in 1 2 3 4 5 6 7 8 9 10; do /tmp/abba_fixed 5 | tail -1; done; cat /dev/xray/summary'
```

Expected: `DONE` ten times, then

```
threads: 116  waiting: 2  deadlocked: 0  cycles: 0  inversions: 0
```

## Step 7. See priority inversion (3 min)

`fixtures/inversion.c` pins three threads to CPU 0. Low (prio 10) holds a mutex, high (prio 30) waits for it, and medium (prio 20) spins, so low never runs.

```sh
tools/qnx-push build/x86_64/inversion
tools/qnx-ssh '/tmp/inversion none 8 > /tmp/inv.log 2>&1 & sleep 2; cat /dev/xray/summary'
```

Expected:

```
threads: 120  waiting: 3  deadlocked: 0  cycles: 0  inversions: 1
INVERSION (mutex, active): inversion pid 17592342 tid 3 prio 30 waits on inversion pid 17592342 tid 2 prio 10; starved by inversion pid 17592342 tid 4 prio 20
```

Now run it with `PTHREAD_PRIO_INHERIT` on the mutex:

```sh
sleep 8
tools/qnx-ssh '/tmp/inversion inherit 8 > /tmp/inv.log 2>&1 & sleep 2; cat /dev/xray/summary'
```

Expected: `inversions: 0`. QNX boosts the holder to prio 30, so nothing is starved, and xray reports nothing.

## Step 8 (optional). Give the loop to an AI agent (5 min)

The MCP server in `host/` exposes build, deploy, run, kill, `pidin`, `slog2info` and `/dev/xray` as tools.

```sh
cd host && bun install && cd ..
claude mcp add qnx-xray \
  -e XRAY_VM_DIR=$HOME/qnx/vm \
  -e XRAY_SDP_ENV=$HOME/qnx800/qnxsdp-env.sh \
  -- bun $PWD/host/src/server.ts
cp fixtures/abba.c work/abba.c
claude "work/abba.c hangs on our QNX target. Use the qnx-xray tools to find out why, fix it, and prove the fix on the target."
```

The agent builds and runs the program, sees the hang, calls `qnx_xray`, reads the cycle by thread id, fixes the lock order, and reruns it. The [demo video](https://youtu.be/3VFRWgA3WO4) shows a real run from 0:52.

## Clean up

```sh
tools/qnx-ssh 'slay -f xrayd; slay -f inversion'
```

## What you learned

- QNX keeps the exact reason each thread is blocked, and procfs exposes it through `DCMD_PROC_TIDSTATUS`.
- A resource manager is a short way to publish that data as files any tool can `cat`.
- A deadlock is a cycle in the wait-for graph; priority inversion is a high-priority waiter whose holder is starved by a middle-priority thread.
- `PTHREAD_PRIO_INHERIT` removes that inversion, and you can check it with xray.

All outputs above come from a QEMU QNX 8.0 target on 2026-12-10. More logs are in [`evidence/`](../evidence).
