// Runs a local program from an argument array (no local shell) with a hard timeout.
// stdin is never inherited: the MCP server's stdin carries JSON-RPC frames.

export interface ExecResult {
  code: number | null;
  stdout: string;
  stderr: string;
  timedOut: boolean;
}

async function drain(stream: ReadableStream<Uint8Array>, chunks: Uint8Array[]): Promise<void> {
  const reader = stream.getReader();
  for (;;) {
    const { done, value } = await reader.read();
    if (done) return;
    chunks.push(value);
  }
}

export async function execArgv(argv: string[], timeoutMs: number): Promise<ExecResult> {
  const proc = Bun.spawn(argv, { stdin: "ignore", stdout: "pipe", stderr: "pipe" });
  const out: Uint8Array[] = [];
  const err: Uint8Array[] = [];
  const reading = Promise.all([drain(proc.stdout, out), drain(proc.stderr, err)]).catch(() => {});
  let timedOut = false;
  const timer = setTimeout(() => {
    timedOut = true;
    proc.kill("SIGKILL");
  }, timeoutMs);
  const code = await proc.exited;
  clearTimeout(timer);
  // A grandchild can keep the pipes open after the child dies; do not wait on it for long.
  await Promise.race([reading, Bun.sleep(1000)]);
  const text = (chunks: Uint8Array[]) => Buffer.concat(chunks).toString("utf8");
  return { code: timedOut ? null : code, stdout: text(out), stderr: text(err), timedOut };
}
