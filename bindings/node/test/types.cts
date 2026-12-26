// Type tests for require('windows-kill'): compiled with tsc --noEmit (npm run typecheck), never run.
// The 0.3 lines go in 5.0.0. Lint reports a disable comment it doesn't need, so each
// typescript/no-deprecated comment below proves the 0.3 call is marked deprecated, and the v4 calls,
// with none, prove they aren't.
// oxlint-disable-next-line typescript/no-require-imports -- the require() form is what this file tests
import wk = require('windows-kill');

function use(..._values: unknown[]): void {
  /* nothing to do */
}

function accepted(): void {
  const result: wk.KillResult = wk.killSync(1234, 'SIGINT');
  const options: wk.KillOptions = { wait: 1000 };
  const tree: Promise<wk.KillTreeResult> = wk.killTree(1234, 'SIGBREAK', { descendantsOnly: true });
  const code: wk.WindowsKillErrorCode = 'ESRCH';
  const isError = (error: unknown): error is wk.WindowsKillError => error instanceof wk.WindowsKillError;
  const version: string = wk.version;
  const alive: boolean = wk.exists(1234);
  const explained: wk.KillExplanation = wk.explain(1234, 'SIGINT');
  // oxlint-disable-next-line typescript/no-deprecated -- the 0.3 interface
  const legacyKill: (pid: number, signal?: string | number) => boolean = wk({ replaceNodeKill: false, warmUp: true });
  // @ts-expect-error not a 0.3 option
  // oxlint-disable-next-line typescript/no-deprecated -- the 0.3 interface
  wk({ replace: true });
  use(result, options, tree, code, isError, version, alive, explained, legacyKill);
}

export = accepted;
