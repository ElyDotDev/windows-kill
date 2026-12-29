// Type tests: compiled with tsc --noEmit (npm run typecheck), never run. Each @ts-expect-error must
// meet an error, so a type that grows too loose fails here as surely as one that grows too strict.
import { spawn } from 'node:child_process';
import {
  exists,
  explain,
  kill,
  killSync,
  killTree,
  killTreeSync,
  version,
  WindowsKillError,
  type KillOptions,
  type KillResult,
  type KillSignal,
  type KillTreeOptions,
  type KillTreeResult,
  type KillTreeListStatus,
  type WindowsKillErrorCode,
} from 'windows-kill';
import type * as wk from 'windows-kill';
import windowsKill from 'windows-kill';

// Marks values as used, for noUnusedLocals.
function use(..._values: unknown[]): void {
  /* nothing to do */
}

async function accepted(): Promise<void> {
  const child = spawn('node');
  const a: KillResult = await kill(child, 'SIGINT');
  const b: KillResult = await kill(1234, 'SIGBREAK', { wait: 5000, reject: false });
  const c: KillResult = killSync(1234, 9);
  const d: KillResult = await kill(1234, 'SIGKILL', { methods: ['terminate'] });
  const e: KillResult = await kill(1234, 'SIGCLOSE', { closeEndsProcess: true, methods: ['kernel32'] });
  await kill(1234, 'SIGSHUTDOWN', { wait: 1000 });
  await kill(1234, 'SIGKILL', { ctrlCExitCode: true });
  const f: KillResult = await kill(1234, 'SIGHUP'); // off Windows, any Node signal
  const g: KillResult = await kill(1234); // SIGTERM by default
  const t: KillTreeResult = await killTree(1234, 'SIGINT', { descendantsOnly: true, wait: 1000 });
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

  // ok narrows the result.
  const r = killSync(1234, 'SIGINT', { reject: false, forceAfter: 1000 });
  if (r.ok) {
    const delivered: 'ok' | 'requested' = r.status;
    const noReason: null = r.reason;
    use(delivered, noReason);
  } else {
    const why:
      | 'no-such-process'
      | 'permission'
      | 'invalid-argument'
      | 'not-attached'
      | 'method-unavailable'
      | 'system'
      | 'protected-match'
      | 'ancestors-unknown'
      | 'several-matches' = r.status;
    const requested: false = r.requested;
    use(why, requested);
  }
  const forced: boolean = r.forced;
  const tr = killTreeSync(1234, 'SIGINT', { reject: false, forceAfter: 1000 });
  if (tr.ok) {
    const listed: 'ok' = tr.listStatus;
    const none: 0 = tr.unopened;
    use(listed, none);
  }
  await killTree(1234, 'SIGINT', { allowConsoleWide: false, closeEndsProcess: false });
  const alive: boolean = windowsKill.exists(1234) && exists({ pid: 1234 });
  use(alive);
  windowsKill.setTrace((e: wk.TraceEvent) => {
    const outcome: wk.TraceOutcome = e.outcome;
    const method: wk.KillMethod | 'service' | null = e.method;
    use(outcome, method, e.text);
  });
  windowsKill.setTrace(null);
  windowsKill.setHelperTimeout(30000);
  windowsKill.setHelperTimeout(null);
  const explained: wk.KillExplanation = explain(1234, 'SIGINT', { breakIfCtrlCIgnored: true, methods: ['kernel32'] });
  const check: wk.KillCheck = explained.helper.check;
  const firstMethod: wk.KillMethod | null = windowsKill.explain(child).method;
  const ignores: boolean | null = explained.ignoresCtrlC;
  use(check, firstMethod, ignores);
  explain(1234, 'SIGINT', { wait: 1000, forceAfter: 500 }); // checked as killSync checks them, then ignored
  const stopped = windowsKill.stopServiceSync('Spooler', { reject: false });
  if (stopped.ok) {
    const asked: 'ok' | 'requested' = stopped.status;
    use(asked);
  } else {
    const why: Exclude<wk.KillStatus, 'ok' | 'requested'> = stopped.status;
    use(why);
  }
  const cancelled: KillResult = await kill(1234, 'SIGINT', { wait: 5000, cancelSignal: AbortSignal.timeout(1000) });
  const treeCancelled: KillTreeResult = await killTree(1234, 'SIGINT', { cancelSignal: new AbortController().signal });
  use(forced, cancelled, treeCancelled);

  // Results narrow on their string unions.
  if (a.status === 'method-unavailable' && a.reason === 'others-on-console') {
    /* checked names */
  }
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
        case 'ESRCH':
        case 'EPERM':
        case 'EINVAL':
        case 'ETIMEDOUT':
        case 'ENOTSUP':
        case 'ERR_WINDOWS_KILL_NOT_ATTACHED':
        case 'ERR_WINDOWS_KILL_NO_METHOD':
        case 'ERR_WINDOWS_KILL_SYSTEM':
        case 'ERR_WINDOWS_KILL_PROTECTED_MATCH':
        case 'ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN':
        case 'ERR_WINDOWS_KILL_SEVERAL_MATCHES':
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
  // @ts-expect-error a service stop's method, only for results
  await kill(1234, 'SIGINT', { methods: ['service'] });
  // @ts-expect-error the Sync forms take no cancelSignal
  killSync(1234, 'SIGINT', { cancelSignal: AbortSignal.abort() });
  // @ts-expect-error the Sync forms take no cancelSignal
  killTreeSync(1234, 'SIGINT', { cancelSignal: AbortSignal.abort() });
  const service: wk.StopServiceResult = windowsKill.stopServiceSync('Spooler', { wait: 1000, forceAfter: 500 });
  const serviceExited: boolean | undefined = service.exited;
  use(serviceExited);
  // @ts-expect-error the Sync forms take no cancelSignal
  windowsKill.stopServiceSync('Spooler', { cancelSignal: AbortSignal.abort() });
  const failed = killSync(1234, 'SIGINT', { reject: false });
  if (!failed.ok) {
    // @ts-expect-error a failure's status is never 'ok'
    const notOk: 'ok' = failed.status;
    use(notOk);
  }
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
  // @ts-expect-error descendantsOnly is a tree option
  options.descendantsOnly = true;
  const treeOptions: KillTreeOptions = { descendantsOnly: true, endBatchPrompt: true };
  use(status, code, treeOptions, noSend, treeStatus, treeResultStatus);
}

export { accepted, refused };
