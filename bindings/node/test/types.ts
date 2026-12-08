// Type tests: compiled with tsc --noEmit (npm run typecheck), never run. Each @ts-expect-error must
// meet an error, so a type that grows too loose fails here as surely as one that grows too strict.
import { spawn } from 'node:child_process';
import {
  kill, killSync, killTree, killTreeSync, version, WindowsKillError,
  type KillOptions, type KillResult, type KillSignal, type KillTreeOptions, type KillTreeResult, type KillTreeListStatus,
  type WindowsKillErrorCode,
} from 'windows-kill';
import type * as wk from 'windows-kill';
import windowsKill from 'windows-kill';

// Marks values as used, for noUnusedLocals.
function use(..._values: unknown[]): void { /* nothing to do */ }

async function accepted(): Promise<void> {
  const child = spawn('node');
  const a: KillResult = await kill(child, 'SIGINT');
  const b: KillResult = await kill(1234, 'SIGBREAK', { wait: 5000, reject: false });
  const c: KillResult = killSync(1234, 9);
  const d: KillResult = await kill(1234, 'SIGKILL', { methods: ['terminate'] });
  const e: KillResult = await kill(1234, 'SIGCLOSE', { closeEndsProcess: true, methods: ['kernel32'] });
  const f: KillResult = await kill(1234, 'SIGHUP'); // off Windows, any Node signal
  const g: KillResult = await kill(1234);           // SIGTERM by default
  const t: KillTreeResult = await killTree(1234, 'SIGINT', { includeRoot: false, wait: 1000 });
  const u: KillTreeResult = killTreeSync(child, 'SIGTERM', { reject: false });
  const fromNode: KillSignal = child.signalCode ?? 'SIGINT'; // NodeJS.Signals values are accepted
  const s: string = version;
  use(a, b, c, d, e, f, g, t, u, fromNode, s);

  // The 0.3 interface, through the default export (removed in 5.0.0). Lint reports an unneeded disable
  // comment, so this one proves the call is marked deprecated, and the line after it that it isn't.
  // oxlint-disable-next-line typescript/no-deprecated -- the 0.3 interface
  const legacyKill: (pid: number, signal?: string | number) => boolean = windowsKill();
  const viaDefault: KillResult = windowsKill.killSync(1234, 'SIGINT');
  use(legacyKill, viaDefault);

  // Results narrow on their string unions.
  if (a.status === 'method-unavailable' && a.reason === 'others-on-console') { /* checked names */ }
  for (const p of t.processes) {
    const skipped: boolean = p.skipped;
    use(skipped);
  }

  // A switch over error.code is checked against WindowsKillErrorCode.
  try {
    await kill(1234, 'SIGINT');
  } catch (error) {
    if (error instanceof WindowsKillError) {
      const code: WindowsKillErrorCode = error.code;
      switch (code) {
        case 'ESRCH': case 'EPERM': case 'EINVAL': case 'ETIMEDOUT': case 'ENOTSUP':
        case 'ERR_WINDOWS_KILL_NOT_ATTACHED': case 'ERR_WINDOWS_KILL_NO_METHOD': case 'ERR_WINDOWS_KILL_SYSTEM':
          break;
        default: {
          const never: never = code; // every code handled
          use(never);
        }
      }
    }
  }
}

async function refused(): Promise<void> {
  // @ts-expect-error misspelled signal
  await kill(1234, 'SIGNIT');
  // @ts-expect-error a string PID
  await kill('1234', 'SIGINT');
  // @ts-expect-error not a tree option
  await killTree(1234, 'SIGINT', { allowConsoleWide: true });
  // @ts-expect-error not a tree option
  await killTree(1234, 'SIGCLOSE', { closeEndsProcess: 1000 });
  // @ts-expect-error unknown method
  await kill(1234, 'SIGINT', { methods: ['stackwalk'] });
  // @ts-expect-error wait is a number of milliseconds
  await kill(1234, 'SIGINT', { wait: '5s' });
  // @ts-expect-error SIGKILL always terminates, as process.kill does: there is no allowTerminate
  await kill(1234, 'SIGKILL', { allowTerminate: false });
  // @ts-expect-error a tree's listStatus is of listing the tree, never a delivery's
  const treeStatus: KillTreeListStatus = 'method-unavailable';
  // A tree result has listStatus, not status: status would read as the outcome.
  const treeResultStatus: 'status' extends keyof KillTreeResult ? true : false = false;
  // @ts-expect-error not a status
  const status: KillResult['status'] = 'failed';
  // @ts-expect-error not an error code of this package
  const code: WindowsKillErrorCode = 'ENOTATTACHED';
  // send was replaced by { reject: false }: the module no longer exports it.
  const noSend: 'send' extends keyof typeof wk ? true : false = false;
  const options: KillOptions = {};
  // @ts-expect-error includeRoot is a tree option
  options.includeRoot = true;
  const treeOptions: KillTreeOptions = { includeRoot: true };
  use(status, code, treeOptions, noSend, treeStatus, treeResultStatus);
}

export { accepted, refused };
