// SSH and scp access to the QNX target. Each remote command is one ssh argument,
// built from fixed script text plus values quoted with shQuote.
import { randomBytes } from "node:crypto";
import { config, type Config } from "./config";
import { execArgv, type ExecResult } from "./exec";

function sshOptions(c: Config, portFlag: "-p" | "-P"): string[] {
  return [
    "-i", c.key,
    portFlag, c.port,
    "-o", "StrictHostKeyChecking=no",
    "-o", "UserKnownHostsFile=/dev/null",
    "-o", "BatchMode=yes",
    "-o", "LogLevel=ERROR",
    "-o", "ConnectTimeout=5",
    "-o", "ServerAliveInterval=5",
    "-o", "ServerAliveCountMax=2",
  ];
}

/** Quotes a value for a POSIX shell on the target. */
export function shQuote(s: string): string {
  return `'${s.replace(/'/g, `'\\''`)}'`;
}

export function ssh(remoteCommand: string, timeoutMs: number): Promise<ExecResult> {
  const c = config();
  return execArgv(["ssh", "-n", ...sshOptions(c, "-p"), `${c.user}@${c.target}`, remoteCommand], timeoutMs);
}

export function scp(localPaths: string[], destDir: string, timeoutMs: number): Promise<ExecResult> {
  const c = config();
  return execArgv(["scp", ...sshOptions(c, "-P"), ...localPaths, `${c.user}@${c.target}:${destDir}/`], timeoutMs);
}

/**
 * Remote scripts print sections as "<marker> <name>" lines followed by content.
 * The marker carries a random nonce so program output cannot forge a section.
 */
export function newMarker(): string {
  return `@@xray-${randomBytes(6).toString("hex")}`;
}

export function parseSections(text: string, marker: string): Map<string, string> {
  const sections = new Map<string, string>();
  let name: string | null = null;
  let lines: string[] = [];
  const flush = () => {
    if (name !== null) sections.set(name, lines.join("\n"));
  };
  for (const line of text.split("\n")) {
    if (line.startsWith(marker + " ")) {
      flush();
      name = line.slice(marker.length + 1).trim();
      lines = [];
    } else if (name !== null) {
      lines.push(line);
    }
  }
  flush();
  return sections;
}

/** Describes an ssh failure that is about the connection, not the remote command. */
export function transportError(r: ExecResult, timeoutMs: number): string | null {
  if (r.timedOut) return `ssh did not finish within ${timeoutMs / 1000}s and was killed`;
  if (r.code === 255) return `ssh failed (exit 255): ${r.stderr.trim() || "no message"}`;
  return null;
}
