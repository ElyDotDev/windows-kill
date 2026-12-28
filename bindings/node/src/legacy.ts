// The 0.3 interface, kept through 4.x with deprecation warnings; 5.0.0 removes it (and this file):
//
//   require('windows-kill')({ replaceNodeKill, warmUp })
//
// As in 0.3: on Windows the first call loads the addon and, unless replaceNodeKill is false, replaces
// process.kill. Only the strings 'SIGINT' and 'SIGBREAK' go to windows-kill; every other signal goes to
// Node's process.kill. Later calls ignore their options. Off Windows it returns process.kill and does
// nothing else.
import { deprecate } from 'node:util';
import { killSync, WindowsKillError } from './kill.js';
import { loadNative } from './native.js';
import { version } from './version.js';

export interface LegacyOptions {
  /** Replace process.kill. Default true. */
  replaceNodeKill?: boolean | undefined;
  /** Does nothing since 4.0.0. */
  warmUp?: boolean | undefined;
}
export type LegacyKill = (pid: number, signal?: string | number) => boolean;
export type DeprecationCode = 'WK_DEP0001' | 'WK_DEP0002' | 'WK_DEP0003';

/** What the factory touches, so tests can pass their own. */
export interface LegacyHost {
  windows: boolean;
  process: { kill: LegacyKill };
  killSync: (pid: number, signal: 'SIGINT' | 'SIGBREAK') => unknown;
  load: () => unknown;
  warn: (code: DeprecationCode) => void;
}

// 0.3's error codes: its addon reported ESRCH, EPERM, or ESYS for anything else.
const legacyCodes: Readonly<Partial<Record<string, string>>> = { ESRCH: 'ESRCH', EPERM: 'EPERM', EINVAL: 'ESRCH' };

export function createLegacy(host: LegacyHost): (options?: LegacyOptions) => LegacyKill {
  let legacyKill: LegacyKill | undefined;
  return (options) => {
    host.warn('WK_DEP0001');
    if (!host.windows) {
      return host.process.kill;
    }
    if (legacyKill !== undefined) {
      return legacyKill;
    }
    const nodeKill = host.process.kill;
    host.load(); // a broken install fails here, as in 0.3
    legacyKill = (pid, signal) => {
      if (signal !== 'SIGINT' && signal !== 'SIGBREAK') {
        return nodeKill.call(host.process, pid, signal);
      }
      if (pid !== (pid | 0)) {
        throw new TypeError('invalid pid.');
      }
      try {
        // killSync throws a RangeError for these. 0.3 found no process with a negative PID, and couldn't open PID 0.
        if (pid < 0) {
          throw new WindowsKillError('ESRCH', `kill ESRCH: no process ${pid}`, pid);
        }
        if (pid === 0) {
          throw new WindowsKillError(
            'ERR_WINDOWS_KILL_SYSTEM',
            "kill ERR_WINDOWS_KILL_SYSTEM: can't open process 0",
            pid,
          );
        }
        host.killSync(pid, signal);
      } catch (error) {
        if (!(error instanceof WindowsKillError)) {
          throw error;
        }
        const code = legacyCodes[error.code] ?? 'ESYS';
        throw Object.assign(new Error(`windows-kill ${code}`, { cause: error }), { code });
      }
      return true;
    };
    // Only an exact true counts, as in 0.3; replaceNodeKill defaults to true. (Callers may pass anything.)
    const { replaceNodeKill, warmUp }: { replaceNodeKill?: unknown; warmUp?: unknown } = options ?? {};
    if (replaceNodeKill === undefined || replaceNodeKill === true) {
      host.warn('WK_DEP0002');
      host.process.kill = legacyKill;
    }
    if (warmUp === true) {
      host.warn('WK_DEP0003');
    }
    return legacyKill;
  };
}

const upgrade = `https://github.com/ElyDotDev/windows-kill/blob/v${version}/bindings/node/README.md#upgrading-from-03`;
const removed = `It will be removed in windows-kill 5.0.0. How to upgrade: ${upgrade}`;
const warnings: Readonly<Record<DeprecationCode, () => void>> = {
  WK_DEP0001: deprecate(
    () => undefined,
    "require('windows-kill')(options), the 0.3 interface, is deprecated: " +
      `call kill() or killSync() from windows-kill instead. ${removed}`,
    'WK_DEP0001',
  ),
  WK_DEP0002: deprecate(
    () => undefined,
    "windows-kill's replaceNodeKill (on by default) replaces process.kill, and is " +
      `deprecated: call kill() or killSync() from windows-kill instead of process.kill. ${removed}`,
    'WK_DEP0002',
  ),
  WK_DEP0003: deprecate(
    () => undefined,
    `windows-kill's warmUp option does nothing since 4.0.0. ${removed}`,
    'WK_DEP0003',
  ),
};

export const windowsKill = createLegacy({
  windows: process.platform === 'win32',
  process,
  killSync,
  load: loadNative,
  warn: (code) => {
    warnings[code]();
  },
});
