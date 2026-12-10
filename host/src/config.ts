// Settings come from the environment at call time, with $HOME-based defaults.
// Names match tools/env.sh. The QNX SDP itself owns QNX_HOST and QNX_TARGET, so nothing here uses QNX_*.
import { homedir } from "node:os";
import { join } from "node:path";

export interface Config {
  vmDir: string;
  target: string;
  port: string;
  user: string;
  key: string;
  sdpEnv: string;
  buildDir: string;
}

export function config(env: NodeJS.ProcessEnv = process.env): Config {
  const home = env.HOME || homedir();
  const vmDir = env.XRAY_VM_DIR || join(home, "qnx", "vm");
  return {
    vmDir,
    target: env.XRAY_TARGET || "127.0.0.1",
    port: env.XRAY_PORT || "2222",
    user: env.XRAY_USER || "root",
    key: env.XRAY_KEY || join(vmDir, "id_qnx"),
    sdpEnv: env.XRAY_SDP_ENV || join(home, "qnx800", "qnxsdp-env.sh"),
    buildDir: env.XRAY_BUILD_DIR || join(home, "qnx", "build"),
  };
}
