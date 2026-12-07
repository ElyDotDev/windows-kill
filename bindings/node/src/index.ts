// windows-kill: process.kill that works on Windows.
//
// On Windows, signals go through the windows-kill library (a Node-API addon): Ctrl+C and Ctrl+Break
// reach the target process only, SIGTERM asks it to close, SIGCLOSE sends the console close event,
// SIGKILL terminates it. Everywhere else, kill() is process.kill().
import type { ChildProcess } from 'node:child_process';
import { loadNative, type NativeOutcome, type NativeTree } from './native.js';

export { version } from './version.js';

/** The signals windows-kill sends on Windows. */
export type WindowsSignal = 'SIGINT' | 'SIGBREAK' | 'SIGTERM' | 'SIGKILL' | 'SIGCLOSE';
/**
 * A signal name or number. Off Windows, any signal process.kill() accepts. Spelled out here (the same
 * list as @types/node's Signals) so the types need nothing else installed, and a misspelled name
 * doesn't compile.
 */
export type KillSignal =
  | WindowsSignal
  | 'SIGABRT' | 'SIGALRM' | 'SIGBUS' | 'SIGCHLD' | 'SIGCONT' | 'SIGFPE' | 'SIGHUP' | 'SIGILL' | 'SIGIO'
  | 'SIGIOT' | 'SIGPIPE' | 'SIGPOLL' | 'SIGPROF' | 'SIGPWR' | 'SIGQUIT' | 'SIGSEGV' | 'SIGSTKFLT'
  | 'SIGSTOP' | 'SIGSYS' | 'SIGTRAP' | 'SIGTSTP' | 'SIGTTIN' | 'SIGTTOU' | 'SIGUNUSED' | 'SIGURG'
  | 'SIGUSR1' | 'SIGUSR2' | 'SIGVTALRM' | 'SIGWINCH' | 'SIGXCPU' | 'SIGXFSZ' | 'SIGLOST' | 'SIGINFO'
  | number;
/** A delivery method on Windows. */
export type KillMethod = 'kernel32' | 'helper' | 'window' | 'terminate';
/** A process ID, or anything with one (a ChildProcess). */
export type KillTarget = number | { readonly pid?: number | undefined };

export type KillStatus =
  | 'ok'
  | 'requested'
  | 'invalid-argument'
  | 'no-such-process'
  | 'permission'
  | 'not-attached'
  | 'method-unavailable'
  | 'system';

export type KillReason =
  | 'not-supported'
  | 'flag-required'
  | 'helper-missing'
  | 'shared-console'
  | 'no-window'
  | 'helper-mismatch'
  | 'others-on-console'
  | 'routine-mismatch';

export interface KillOptions {
  /**
   * The delivery methods to try, in the library's order. Default: kernel32, helper and window, plus
   * terminate with allowTerminate. Windows only.
   */
  methods?: readonly KillMethod[] | undefined;
  /**
   * Allow SIGKILL (TerminateProcess: no cleanup, children keep running). Default: true for SIGKILL, as
   * naming it is the opt-in; false refuses it ('method-unavailable', reason 'flag-required'), as the
   * library and the CLI do without their flag. Windows only.
   */
  allowTerminate?: boolean | undefined;
  /**
   * Let the helper method signal every process on the target's console (as Ctrl+C typed in it would)
   * when the target can't be reached alone. This process is never signaled. Windows only.
   */
  allowConsoleWide?: boolean | undefined;
  /**
   * SIGCLOSE only: wait this many milliseconds (true: 5000, as Windows does) for the target's close
   * handler, then end the process if it is still running, as a real console close does. Windows only.
   */
  closeEndsProcess?: number | boolean | undefined;
  /** Wait up to this many milliseconds for the process to exit after the signal. */
  wait?: number | undefined;
  /** Write each delivery attempt to stderr. Windows only. */
  trace?: boolean | undefined;
  /**
   * false: resolve (or return) the result even when the signal wasn't sent, instead of rejecting
   * (throwing) a WindowsKillError; check result.ok. Invalid arguments still throw. Default true.
   */
  reject?: boolean | undefined;
}

export interface KillTreeOptions extends Omit<KillOptions, 'allowConsoleWide' | 'closeEndsProcess'> {
  /** KillSignal the process itself too, after its descendants. Default true; false signals its descendants only. */
  includeRoot?: boolean | undefined;
}

export interface KillResult {
  /** The signal was delivered, or (requested) the request was posted. */
  ok: boolean;
  /** SIGTERM: the close request was posted, and the app may still refuse it. */
  requested: boolean;
  pid: number;
  signal: string | number;
  /** How it was delivered: a Windows method, 'process.kill' (off Windows, and signal 0), or null. */
  method: KillMethod | 'process.kill' | null;
  status: KillStatus;
  /** Why no method could deliver it (status 'method-unavailable'). */
  reason: KillReason | null;
  /** The Windows error of the failing step, 0 if none. */
  win32Error: number;
  /** Helper method: a process joined the target's console during the send and may have received it too. */
  othersMayHaveReceived: boolean;
  /** SIGCLOSE with closeEndsProcess: the process was still running afterwards and could not be ended. */
  processNotEnded: boolean;
  /** With wait: whether the process exited in time; undefined without wait. */
  exited: boolean | undefined;
}

export interface KillTreeEntry extends KillResult {
  /**
   * Not signaled: a cmd.exe with child processes, for SIGINT and SIGBREAK. Running a batch file, it
   * would ask "Terminate batch job (Y/N)?" and wait; left alone, it ends when its children do.
   */
  skipped: boolean;
}

export interface KillTreeResult {
  /** Every process was signaled (or skipped, or had already exited), and with wait, every one exited. */
  ok: boolean;
  /**
   * Of finding the process and its descendants: 'ok', or why nothing was sent ('no-such-process',
   * 'permission', 'invalid-argument', 'system'); processes is then empty.
   */
  status: KillStatus;
  pid: number;
  signal: string | number;
  /** Descendants this process can't open (an elevated process, say): not signaled. */
  unopened: number;
  /** Deepest first; the process itself last (unless includeRoot is false). */
  processes: KillTreeEntry[];
}

/**
 * A WindowsKillError's code. Node's own where process.kill has one; ETIMEDOUT after `wait`; ENOTSUP for
 * what this platform can't do; and the package's own, in Node's ERR_ style for library errors.
 */
export type WindowsKillErrorCode =
  | 'ESRCH'                          // no such process
  | 'EPERM'                          // not allowed to signal it (an elevated process, say)
  | 'EINVAL'                         // a PID Windows never gives out, or a signal Windows doesn't take
  | 'ETIMEDOUT'                      // still running after `wait` (or after closeEndsProcess)
  | 'ENOTSUP'                        // not on this platform (killTree off Windows, ...)
  | 'ERR_WINDOWS_KILL_NOT_ATTACHED'  // the target has no console this can reach
  | 'ERR_WINDOWS_KILL_NO_METHOD'     // no delivery method could send it; see error.reason
  | 'ERR_WINDOWS_KILL_SYSTEM';       // an unexpected Windows error; see error.win32Error

const errorCodes: Readonly<Record<KillStatus, WindowsKillErrorCode | undefined>> = {
  ok: undefined,
  requested: undefined,
  'invalid-argument': 'EINVAL',
  'no-such-process': 'ESRCH',
  permission: 'EPERM',
  'not-attached': 'ERR_WINDOWS_KILL_NOT_ATTACHED',
  'method-unavailable': 'ERR_WINDOWS_KILL_NO_METHOD',
  system: 'ERR_WINDOWS_KILL_SYSTEM',
};

/**
 * A failed kill. `code` is Node's for process.kill where there is one (ESRCH, EPERM, EINVAL), ETIMEDOUT
 * when the process was still running after `wait`, ENOTSUP for what this platform can't do, and the
 * package's own otherwise (ERR_WINDOWS_KILL_NOT_ATTACHED, ERR_WINDOWS_KILL_NO_METHOD,
 * ERR_WINDOWS_KILL_SYSTEM): see WindowsKillErrorCode.
 */
export class WindowsKillError extends Error {
  override name = 'WindowsKillError';
  readonly code: WindowsKillErrorCode;
  readonly syscall = 'kill';
  readonly pid: number | undefined;
  /** The result that failed: a KillResult, or for killTree a KillTreeResult. */
  readonly result: KillResult | KillTreeResult | undefined;
  readonly reason: KillReason | null;
  readonly win32Error: number;

  /** @internal The package creates these; the parameters may change. */
  constructor(code: WindowsKillErrorCode, message: string, pid?: number, result?: KillResult | KillTreeResult, cause?: unknown) {
    super(message, cause === undefined ? undefined : { cause });
    this.code = code;
    this.pid = pid;
    this.result = result;
    this.reason = result !== undefined && 'reason' in result ? result.reason : null;
    this.win32Error = result !== undefined && 'win32Error' in result ? result.win32Error : 0;
  }
}

// ---- Arguments ---------------------------------------------------------------------------------

function argError(code: 'ERR_INVALID_ARG_TYPE' | 'ERR_INVALID_ARG_VALUE' | 'ERR_OUT_OF_RANGE', message: string): Error {
  const error = code === 'ERR_OUT_OF_RANGE' ? new RangeError(message) : new TypeError(message);
  return Object.assign(error, { code });
}

const isWindows = process.platform === 'win32';

const signalNumbers: Readonly<Record<WindowsSignal, number>> = {
  SIGBREAK: 1,
  SIGINT: 2,
  SIGCLOSE: 3,
  SIGKILL: 9,
  SIGTERM: 15,
};
// Node's numbers for these on Windows (os.constants.signals).
const nodeNumbers: Readonly<Record<number, WindowsSignal>> = { 2: 'SIGINT', 9: 'SIGKILL', 15: 'SIGTERM', 21: 'SIGBREAK' };

const methodBits: Readonly<Record<KillMethod, number>> = { helper: 0x01, kernel32: 0x02, window: 0x10, terminate: 0x20 };
const bitMethods = new Map<number, KillMethod>(Object.entries(methodBits).map(([name, bit]) => [bit, name as KillMethod]));
const methodDefault = 0x80000000;
const flagTrace = 0x01;
const flagAllowTerminate = 0x08;
const flagAllowConsoleWide = 0x10;
const noteOthersMayHaveReceived = 0x01;
const noteProcessNotEnded = 0x02;
const maxWait = 0xfffffffe;
const maxCloseEnd = 3600000;

const statusNames: readonly KillStatus[] = [
  'ok', 'invalid-argument', 'no-such-process', 'permission', 'not-attached', 'method-unavailable', 'system',
  'requested', 'system', /* 8, buffer too small: only from listing, and the addon retries it */
];
const reasonNames: readonly (KillReason | null)[] = [
  null, 'not-supported', 'flag-required', 'helper-missing', 'shared-console', 'no-window', 'helper-mismatch',
  'others-on-console', 'routine-mismatch',
];

/**
 * A ChildProcess that has exited: Node has closed its handle, so Windows may already have given its PID
 * to another process. Node's own child.kill() does nothing then; neither does this package. Until
 * exitCode or signalCode is set, Node still holds the handle, so the PID is still the child's.
 */
function hasExited(target: KillTarget): boolean {
  if (typeof target !== 'object' || target === null) {
    return false;
  }
  const t = target as { exitCode?: unknown; signalCode?: unknown };
  return (t.exitCode ?? null) !== null || (t.signalCode ?? null) !== null;
}

function pidOf(target: KillTarget): number {
  const pid = typeof target === 'object' && target !== null ? target.pid : target;
  if (typeof pid !== 'number') {
    throw argError('ERR_INVALID_ARG_TYPE',
                   typeof target === 'object' && target !== null
                     ? 'The target has no pid (a ChildProcess that failed to start?)'
                     : 'The "pid" argument must be a number or an object with a pid');
  }
  // Windows PIDs are 32-bit unsigned; process.kill() elsewhere takes a 32-bit signed one.
  if (!Number.isInteger(pid) || pid <= 0 || pid > (isWindows ? 0xffffffff : 0x7fffffff)) {
    throw argError('ERR_OUT_OF_RANGE', `The "pid" argument must be a positive integer. Received ${String(pid)}`);
  }
  return pid;
}

/** The signal as given, checked: a name, or a number. */
function checkSignal(signal: unknown): string | number {
  if (typeof signal === 'number') {
    if (!Number.isInteger(signal) || signal < 0) {
      throw argError('ERR_OUT_OF_RANGE', `The "signal" argument must be a non-negative integer. Received ${signal}`);
    }
    return signal;
  }
  if (typeof signal !== 'string') {
    throw argError('ERR_INVALID_ARG_TYPE', 'The "signal" argument must be a string or a number');
  }
  return signal;
}

function checkMs(name: string, value: unknown, min: number, max: number): number {
  if (value === Infinity && max === maxWait) {
    return maxWait;
  }
  if (typeof value !== 'number' || !Number.isInteger(value) || value < min || value > max) {
    throw argError('ERR_OUT_OF_RANGE',
                   `The "${name}" option must be an integer from ${min} to ${max}. Received ${String(value)}`);
  }
  return value;
}

function checkBool(name: string, value: unknown): boolean {
  if (value !== undefined && typeof value !== 'boolean') {
    throw argError('ERR_INVALID_ARG_TYPE', `The "${name}" option must be a boolean`);
  }
  return value === true;
}

function checkOptions(options: unknown): KillOptions & KillTreeOptions {
  if (options === undefined) {
    return {};
  }
  if (typeof options !== 'object' || options === null) {
    throw argError('ERR_INVALID_ARG_TYPE', 'The "options" argument must be an object');
  }
  return options as KillOptions & KillTreeOptions;
}

interface Request {
  pid: number;
  /** As given (name or number), for the result. */
  signal: string | number;
  /** The library's signal number; undefined when process.kill() handles it. */
  wkSignal: number | undefined;
  methods: number;
  flags: number;
  closeEndMs: number;
  /** -1: no wait. */
  waitMs: number;
  includeRoot: boolean;
  /** Windows: a signal it doesn't send (SIGHUP, say); the result is 'invalid-argument'. */
  unsupported: boolean;
}

function prepare(target: KillTarget, signal: unknown, rawOptions: unknown, tree: boolean): Request {
  const pid = pidOf(target);
  const given = checkSignal(signal);
  const options = checkOptions(rawOptions);
  const wait = options.wait === undefined ? -1 : checkMs('wait', options.wait, 0, maxWait);
  const request: Request = {
    pid, signal: given, wkSignal: undefined, methods: methodDefault, flags: 0, closeEndMs: 0, waitMs: wait,
    includeRoot: options.includeRoot === undefined ? true : checkBool('includeRoot', options.includeRoot),
    unsupported: false,
  };
  if (tree && options.allowConsoleWide !== undefined) {
    throw argError('ERR_INVALID_ARG_VALUE',
                   'killTree signals each process alone: allowConsoleWide would signal a console\'s processes twice');
  }
  if (tree && options.closeEndsProcess !== undefined) {
    throw argError('ERR_INVALID_ARG_VALUE', 'killTree does not take closeEndsProcess');
  }
  if (checkBool('trace', options.trace)) request.flags |= flagTrace;
  const allowTerminate = options.allowTerminate === undefined ? undefined : checkBool('allowTerminate', options.allowTerminate);
  if (checkBool('allowConsoleWide', options.allowConsoleWide)) request.flags |= flagAllowConsoleWide;
  if (options.methods !== undefined) {
    if (!Array.isArray(options.methods) || options.methods.length === 0) {
      throw argError('ERR_INVALID_ARG_VALUE', 'The "methods" option must be a non-empty array');
    }
    request.methods = 0;
    for (const method of options.methods as unknown[]) {
      const bit = typeof method === 'string' && Object.hasOwn(methodBits, method) ? methodBits[method as KillMethod] : undefined;
      if (bit === undefined) {
        throw argError('ERR_INVALID_ARG_VALUE',
                       `Unknown method ${String(method)}; the methods are ${Object.keys(methodBits).join(', ')}`);
      }
      request.methods |= bit;
    }
  }

  // The library's number for the signal; off Windows, process.kill() takes every signal.
  const name = typeof given === 'number' ? (isWindows ? nodeNumbers[given] : undefined) : given;
  const wkSignal = name !== undefined && Object.hasOwn(signalNumbers, name)
    ? signalNumbers[name as WindowsSignal] : undefined;
  request.wkSignal = isWindows ? wkSignal : undefined;
  // SIGKILL terminates unless the caller says otherwise; any other signal only with allowTerminate: true.
  if (allowTerminate ?? wkSignal === signalNumbers.SIGKILL) request.flags |= flagAllowTerminate;
  if (options.closeEndsProcess !== undefined && options.closeEndsProcess !== false) {
    if (wkSignal !== signalNumbers.SIGCLOSE) {
      throw argError('ERR_INVALID_ARG_VALUE', 'closeEndsProcess applies to SIGCLOSE only');
    }
    request.closeEndMs = options.closeEndsProcess === true
      ? 5000 : checkMs('closeEndsProcess', options.closeEndsProcess, 1, maxCloseEnd);
  }
  if (isWindows) {
    if (given === 0) {
      request.wkSignal = undefined; // existence check: process.kill(pid, 0)
      if (wait >= 0) {
        throw argError('ERR_INVALID_ARG_VALUE', 'wait does not apply to signal 0');
      }
      if (tree) {
        throw argError('ERR_INVALID_ARG_VALUE', 'killTree does not take signal 0');
      }
      if (pid % 4 !== 0) {
        // OpenProcess ignores a PID's two low bits: process.kill would answer for pid & ~3. EINVAL, as the
        // library gives for any other signal.
        request.unsupported = true;
      }
    } else if (request.wkSignal === undefined) {
      request.unsupported = true;
    }
  }
  return request;
}

// ---- Results -----------------------------------------------------------------------------------

function fromNative(request: Request, o: NativeOutcome): KillResult {
  const status = statusNames[o.status] ?? 'system';
  return {
    ok: status === 'ok' || status === 'requested',
    requested: status === 'requested',
    pid: o.pid === 0 ? request.pid : o.pid,
    signal: request.signal,
    method: bitMethods.get(o.method) ?? null,
    status,
    reason: reasonNames[o.reason] ?? null,
    win32Error: o.win32Error,
    othersMayHaveReceived: (o.notes & noteOthersMayHaveReceived) !== 0,
    processNotEnded: (o.notes & noteProcessNotEnded) !== 0,
    exited: o.exited < 0 ? undefined : o.exited === 1,
  };
}

function fromNativeTree(request: Request, t: NativeTree): KillTreeResult {
  const listed = statusNames[t.status] ?? 'system';
  const processes = t.entries.map((e): KillTreeEntry => ({ ...fromNative(request, e), skipped: e.skipped }));
  const ok = listed === 'ok' && t.unopened === 0 &&
             processes.every((p) => (p.ok || p.skipped || p.status === 'no-such-process') && p.exited !== false);
  return { ok, status: listed, pid: request.pid, signal: request.signal, unopened: t.unopened, processes };
}

function posixResult(request: Request, status: KillStatus): KillResult {
  return {
    ok: status === 'ok', requested: false, pid: request.pid, signal: request.signal,
    method: status === 'ok' ? 'process.kill' : null, status, reason: null, win32Error: 0,
    othersMayHaveReceived: false, processNotEnded: false, exited: undefined,
  };
}

function statusOfErrno(error: unknown): KillStatus {
  const code = (error as { code?: unknown } | null)?.code;
  return code === 'ESRCH' ? 'no-such-process' : code === 'EPERM' ? 'permission' : 'invalid-argument';
}

/** process.kill(), as a KillResult. Throws only for an error that isn't about the target or signal. */
function viaProcessKill(request: Request): KillResult {
  try {
    process.kill(request.pid, request.signal);
    return posixResult(request, 'ok');
  } catch (error) {
    const code = (error as { code?: unknown } | null)?.code;
    if (code === 'ESRCH' || code === 'EPERM' || code === 'EINVAL' || code === 'ERR_UNKNOWN_SIGNAL') {
      return posixResult(request, statusOfErrno(error));
    }
    throw error;
  }
}

const reasonText: Readonly<Record<KillReason, string>> = {
  'not-supported': 'no enabled method handles this signal or target',
  'flag-required': 'an opt-in option is missing',
  'helper-missing': 'a helper executable is missing next to the addon, or can\'t start',
  'shared-console': 'this process shares the target\'s console',
  'no-window': 'the target has no window to close',
  'helper-mismatch': 'a helper next to the addon is from another version',
  'others-on-console': 'the target can\'t be signaled alone, and other processes share its console ' +
                       '(allowConsoleWide signals all of them)',
  'routine-mismatch': 'the Ctrl handler routine is at another address in the target',
};

function describe(result: KillResult): string {
  switch (result.status) {
    case 'no-such-process': return `no process ${result.pid}`;
    case 'permission': return `not allowed to signal process ${result.pid}`;
    case 'invalid-argument':
      if (isWindows && result.pid % 4 !== 0) {
        return `${result.pid} is not a PID Windows gives out`;
      }
      return isWindows && typeof result.signal === 'string' && !Object.hasOwn(signalNumbers, result.signal)
        ? `signal ${result.signal} is not supported on Windows; use SIGINT, SIGBREAK, SIGTERM, SIGKILL or SIGCLOSE`
        : `invalid argument (signal ${String(result.signal)}, pid ${result.pid})`;
    case 'not-attached': return `process ${result.pid} has no console this can reach`;
    case 'method-unavailable':
      if (result.reason === 'flag-required' && (result.signal === 'SIGKILL' || result.signal === 9)) {
        return 'SIGKILL is refused with { allowTerminate: false }';
      }
      return `no delivery method succeeded for process ${result.pid}: ` +
             (result.reason === null ? 'unknown reason' : reasonText[result.reason]);
    default: return `process ${result.pid}: ${result.status} (win32 error ${result.win32Error})`;
  }
}

/** The error kill() rejects with for this result, or undefined when it succeeded. */
function errorFor(result: KillResult): WindowsKillError | undefined {
  if (!result.ok) {
    const code = errorCodes[result.status] ?? 'ERR_WINDOWS_KILL_SYSTEM';
    return new WindowsKillError(code, `kill ${code}: ${describe(result)}`, result.pid, result);
  }
  if (result.processNotEnded) {
    return new WindowsKillError('ETIMEDOUT',
                                `kill ETIMEDOUT: process ${result.pid} was still running after closeEndsProcess ` +
                                `and could not be ended (win32 error ${result.win32Error})`, result.pid, result);
  }
  if (result.exited === false) {
    return new WindowsKillError('ETIMEDOUT', `kill ETIMEDOUT: process ${result.pid} is still running after the wait`,
                                result.pid, result);
  }
  return undefined;
}

function treeErrorFor(result: KillTreeResult): WindowsKillError | undefined {
  if (result.ok) {
    return undefined;
  }
  const listed = result.status;
  if (listed !== 'ok') {
    const code = errorCodes[listed] ?? 'ERR_WINDOWS_KILL_SYSTEM';
    const text = listed === 'no-such-process' ? `no process ${result.pid}`
      : listed === 'invalid-argument'
        ? result.pid % 4 !== 0 ? `${result.pid} is not a PID Windows gives out`
          : `signal ${String(result.signal)} is not supported on Windows; use SIGINT, SIGBREAK, SIGTERM, SIGKILL or SIGCLOSE`
      : `can't list the child processes of ${result.pid}`;
    return new WindowsKillError(code, `kill ${code}: ${text}; nothing sent`, result.pid, result);
  }
  const failed = result.processes.find((p) => !p.ok && !p.skipped && p.status !== 'no-such-process');
  if (failed !== undefined) {
    const code = errorCodes[failed.status] ?? 'ERR_WINDOWS_KILL_SYSTEM';
    return new WindowsKillError(code, `kill ${code}: ${describe(failed)}`, result.pid, result);
  }
  if (result.unopened !== 0) {
    return new WindowsKillError('EPERM', `kill EPERM: ${result.unopened} child process(es) of ${result.pid} ` +
                                'can\'t be opened by this process and were not signaled', result.pid, result);
  }
  return new WindowsKillError('ETIMEDOUT', `kill ETIMEDOUT: processes of the tree of ${result.pid} are still ` +
                              'running after the wait', result.pid, result);
}

// ---- Waiting off Windows -----------------------------------------------------------------------

function isRunning(pid: number): boolean {
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    return (error as { code?: unknown } | null)?.code === 'EPERM';
  }
}

/** Off Windows: resolves whether the process exited within ms. A ChildProcess is watched for 'exit'. */
async function waitOffWindows(target: KillTarget, pid: number, ms: number): Promise<boolean> {
  const child = typeof target === 'object' && target !== null && 'once' in target ? target as ChildProcess : undefined;
  if (child !== undefined) {
    if (child.exitCode !== null || child.signalCode !== null) {
      return true;
    }
    return new Promise((resolve) => {
      const timer = setTimeout(() => { child.off('exit', onExit); resolve(false); }, ms);
      const onExit = (): void => { clearTimeout(timer); resolve(true); };
      child.once('exit', onExit);
    });
  }
  const deadline = Date.now() + ms;
  for (;;) {
    if (!isRunning(pid)) {
      return true;
    }
    const left = deadline - Date.now();
    if (left <= 0) {
      return false;
    }
    await new Promise((resolve) => setTimeout(resolve, Math.min(25, left)));
  }
}

function notOnThisPlatform(what: string, pid: number): WindowsKillError {
  return new WindowsKillError('ENOTSUP', `kill ENOTSUP: ${what} on ${process.platform}`, pid);
}

// ---- The API -----------------------------------------------------------------------------------

async function sendAsync(target: KillTarget, signal: KillSignal, options: KillOptions | undefined): Promise<KillResult> {
  const request = prepare(target, signal, options, false);
  if (hasExited(target)) {
    return posixResult(request, 'no-such-process');
  }
  if (request.unsupported) {
    return posixResult(request, 'invalid-argument');
  }
  if (request.wkSignal === undefined) {
    const result = viaProcessKill(request);
    if (result.ok && request.waitMs >= 0) {
      result.exited = await waitOffWindows(target, request.pid, request.waitMs);
    }
    return result;
  }
  const outcome = await loadNative().send(request.pid, request.wkSignal, request.methods, request.flags,
                                          request.closeEndMs, request.waitMs, true);
  return fromNative(request, outcome);
}

function sendBlocking(target: KillTarget, signal: KillSignal, options: KillOptions | undefined): KillResult {
  const request = prepare(target, signal, options, false);
  if (hasExited(target)) {
    return posixResult(request, 'no-such-process');
  }
  if (request.unsupported) {
    return posixResult(request, 'invalid-argument');
  }
  if (request.wkSignal === undefined) {
    if (request.waitMs >= 0) {
      // A child of this process stays a zombie until Node's event loop reaps it, so a blocking wait
      // could never see it exit.
      throw notOnThisPlatform('the wait option of the Sync functions needs the event loop: use the Promise form',
                              request.pid);
    }
    return viaProcessKill(request);
  }
  return fromNative(request, loadNative().send(request.pid, request.wkSignal, request.methods, request.flags,
                                               request.closeEndMs, request.waitMs, false));
}

/** Whether a failed result rejects (throws): options.reject, default true. */
function rejects(options: unknown): boolean {
  const value = (options as { reject?: unknown } | null | undefined)?.reject;
  return value === undefined ? true : checkBool('reject', value);
}

/**
 * Sends a signal, like process.kill(). Resolves the result when it was delivered (or, for SIGTERM,
 * requested), and with `wait`, once the process exited. Rejects with a WindowsKillError otherwise,
 * unless options.reject is false: then it resolves the result either way (check result.ok).
 */
export async function kill(target: KillTarget, signal: KillSignal = 'SIGTERM', options?: KillOptions): Promise<KillResult> {
  const reject = rejects(options);
  const result = await sendAsync(target, signal, options);
  const error = reject ? errorFor(result) : undefined;
  if (error !== undefined) {
    throw error;
  }
  return result;
}

/** kill(), blocking. */
export function killSync(target: KillTarget, signal: KillSignal = 'SIGTERM', options?: KillOptions): KillResult {
  const reject = rejects(options);
  const result = sendBlocking(target, signal, options);
  const error = reject ? errorFor(result) : undefined;
  if (error !== undefined) {
    throw error;
  }
  return result;
}

/**
 * Before a tree is looked for: undefined to go on, or the result when nothing can be sent. Off Windows
 * it throws ENOTSUP, reject or not: there is no tree to report on.
 */
function checkTree(target: KillTarget, request: Request): KillTreeResult | undefined {
  const nothingSent = (status: KillStatus): KillTreeResult =>
    ({ ok: false, status, pid: request.pid, signal: request.signal, unopened: 0, processes: [] });
  // An exited ChildProcess: its PID may be another process's now, and so would the tree found from it.
  if (hasExited(target)) {
    return nothingSent('no-such-process');
  }
  if (!isWindows) {
    throw notOnThisPlatform('killTree is supported on Windows only', request.pid);
  }
  return request.wkSignal === undefined ? nothingSent('invalid-argument') : undefined;
}

/** The tree's result, or its WindowsKillError when it failed and options.reject isn't false. */
function finishTree(result: KillTreeResult, reject: boolean): KillTreeResult {
  const error = reject ? treeErrorFor(result) : undefined;
  if (error !== undefined) {
    throw error;
  }
  return result;
}

/**
 * Signals a process and its descendants, as the CLI's --tree: deepest first, the process itself last,
 * each one alone. A cmd.exe with child processes is skipped for SIGINT and SIGBREAK (see
 * KillTreeEntry.skipped). A process that exits before its turn counts as done. Rejects with a
 * WindowsKillError, with the KillTreeResult as `result`, if any process could not be signaled, could not be
 * opened, or (with wait) was still running; with options.reject false it resolves the KillTreeResult either
 * way (check ok and status). Windows only: rejects with ENOTSUP elsewhere.
 */
export async function killTree(target: KillTarget, signal: KillSignal = 'SIGTERM', options?: KillTreeOptions): Promise<KillTreeResult> {
  const reject = rejects(options);
  const request = prepare(target, signal, options, true);
  const early = checkTree(target, request);
  if (early !== undefined) {
    return finishTree(early, reject);
  }
  const tree = await loadNative().tree(request.pid, request.wkSignal as number, request.methods, request.flags,
                                       request.includeRoot, request.waitMs, true);
  return finishTree(fromNativeTree(request, tree), reject);
}

/** killTree(), blocking. */
export function killTreeSync(target: KillTarget, signal: KillSignal = 'SIGTERM', options?: KillTreeOptions): KillTreeResult {
  const reject = rejects(options);
  const request = prepare(target, signal, options, true);
  const early = checkTree(target, request);
  if (early !== undefined) {
    return finishTree(early, reject);
  }
  const tree = loadNative().tree(request.pid, request.wkSignal as number, request.methods, request.flags,
                                 request.includeRoot, request.waitMs, false);
  return finishTree(fromNativeTree(request, tree), reject);
}
