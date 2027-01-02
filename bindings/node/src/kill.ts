// The v4 API: process.kill that works on Windows.
//
// On Windows, signals go through the windows-kill library (a Node-API addon): Ctrl+C and Ctrl+Break
// reach the target process only, SIGTERM asks it to close, SIGCLOSE sends the console close event,
// SIGSHUTDOWN the shutdown event, SIGKILL terminates it. Everywhere else, kill() is process.kill().
import type { ChildProcess } from 'node:child_process';
import { constants } from 'node:os';
import { debuglog } from 'node:util';
import {
  loadNative,
  type Cancelable,
  type NativeCheck,
  type NativeExplanation,
  type NativeOutcome,
  type NativeTraceLine,
  type NativeTree,
} from './native.js';

// NODE_DEBUG=windows-kill: each call's outcome, and the library's trace of each delivery attempt.
const debug = debuglog('windows-kill');

/** The signals windows-kill sends on Windows. */
export type WindowsSignal = 'SIGINT' | 'SIGBREAK' | 'SIGTERM' | 'SIGKILL' | 'SIGCLOSE' | 'SIGSHUTDOWN';
/**
 * A signal name or number. Off Windows, any signal process.kill() accepts. Spelled out here (the same
 * list as @types/node's Signals) so the types need nothing else installed, and a misspelled name
 * doesn't compile.
 */
export type KillSignal =
  | WindowsSignal
  | 'SIGABRT'
  | 'SIGALRM'
  | 'SIGBUS'
  | 'SIGCHLD'
  | 'SIGCONT'
  | 'SIGFPE'
  | 'SIGHUP'
  | 'SIGILL'
  | 'SIGIO'
  | 'SIGIOT'
  | 'SIGPIPE'
  | 'SIGPOLL'
  | 'SIGPROF'
  | 'SIGPWR'
  | 'SIGQUIT'
  | 'SIGSEGV'
  | 'SIGSTKFLT'
  | 'SIGSTOP'
  | 'SIGSYS'
  | 'SIGTRAP'
  | 'SIGTSTP'
  | 'SIGTTIN'
  | 'SIGTTOU'
  | 'SIGUNUSED'
  | 'SIGURG'
  | 'SIGUSR1'
  | 'SIGUSR2'
  | 'SIGVTALRM'
  | 'SIGWINCH'
  | 'SIGXCPU'
  | 'SIGXFSZ'
  | 'SIGLOST'
  | 'SIGINFO'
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
  | 'system'
  /**
   * A search that was refused (see find; added in 4.0.0-beta.24). 'protected-match' is also a send or a tree refused
   * for a critical system process (see allowCritical; since 4.0.0-beta.27).
   */
  | 'protected-match'
  | 'ancestors-unknown'
  /** An entry of killMatching's when several match without match.all: nothing sent (added in 4.0.0-beta.24). */
  | 'several-matches';

/**
 * Of listing a process and its descendants, or of killMatching's search: 'ok' (found; KillTreeResult.ok is the
 * outcome), or why nothing was sent.
 */
export type KillTreeListStatus =
  | 'ok'
  | 'no-such-process'
  | 'permission'
  | 'invalid-argument'
  | 'system'
  | 'protected-match'
  | 'ancestors-unknown'
  | 'several-matches';

export type KillReason =
  | 'not-supported'
  | 'flag-required'
  | 'helper-missing'
  | 'shared-console'
  | 'no-window'
  | 'helper-mismatch'
  | 'others-on-console'
  | 'routine-mismatch'
  | 'other-session';

export interface KillOptions {
  /**
   * The delivery methods to try, in the library's order. Default: kernel32, helper and window, plus
   * terminate for SIGKILL. Windows only.
   */
  methods?: readonly KillMethod[] | undefined;
  /**
   * Let the helper method signal every process on the target's console (as Ctrl+C typed in it would)
   * when the target can't be reached alone. This process is never signaled. Windows only.
   */
  allowConsoleWide?: boolean | undefined;
  /**
   * SIGTERM to an app with no visible window (a tray app): ask it to close the way an installer does,
   * with the end-session messages to its hidden windows. Without it, such an app gives reason
   * 'flag-required'. Windows only (added in 4.0.0-beta.11).
   */
  allowEndSession?: boolean | undefined;
  /**
   * SIGTERM to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the loop
   * may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program gives
   * reason 'no-window'. Windows only (added in 4.0.0-beta.15).
   */
  allowThreadQuit?: boolean | undefined;
  /**
   * Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any signal
   * to one, or to one whose criticality can't be read, is refused with status 'protected-match', and so is a whole tree
   * or search with one in it: nothing is sent. Windows only (added in 4.0.0-beta.27).
   */
  allowCritical?: boolean | undefined;
  /**
   * SIGINT only: if the process ignores Ctrl+C (see ctrlCIgnored), send SIGBREAK instead, in the same call;
   * the result's sentBreak says so. A process without a Ctrl+Break handler is ended at once, with no cleanup,
   * which is why it's opt-in. Windows only (added in 4.0.0-beta.12).
   */
  breakIfCtrlCIgnored?: boolean | undefined;
  /**
   * SIGKILL and forceAfter end the process with exit code 0xC000013A (STATUS_CONTROL_C_EXIT, as Ctrl+C does)
   * instead of 1, so its parent sees it as interrupted. Windows only (added in 4.0.0-beta.14).
   */
  ctrlCExitCode?: boolean | undefined;
  /**
   * SIGCLOSE only: wait this many milliseconds (true: 5000, as Windows does) for the target's close
   * handler, then end the process if it is still running, as a real console close does. Windows only.
   */
  closeEndsProcess?: number | boolean | undefined;
  /**
   * Wait up to this many milliseconds for the process to exit after the signal. With forceAfter, it defaults
   * to forceAfter + 5000 and must be at least forceAfter. Not with signal 0.
   */
  wait?: number | undefined;
  /**
   * Send SIGKILL to the process if it is still running this many milliseconds after the signal (on Windows
   * through the handle held since before the signal, so never to another process given its PID), then
   * wait for it to exit, at least 1000 ms more; result.forced tells. Implies a wait (see wait). Only after
   * the signal was delivered: if it wasn't, the call fails as without forceAfter and nothing is forced.
   * Not with SIGKILL or signal 0.
   */
  forceAfter?: number | undefined;
  /**
   * Promise forms only. Aborting it rejects the call with an AbortError (code ABORT_ERR, the signal's
   * reason as cause), even with reject: false. Aborted before the call, nothing is sent; during the wait,
   * the signal was sent already, the wait ends at once, and nothing is forced after it. The error's result is
   * what the call would have given with reject: false, and is read the same way; undefined if the abort kept it
   * from sending (added in 4.0.0-beta.20). Wrong arguments give their own error, aborted or not.
   */
  cancelSignal?: AbortSignal | undefined;
  /** Write each delivery attempt to stderr, or give it to setTrace's function. Windows only. */
  trace?: boolean | undefined;
  /**
   * false: resolve (or return) the result even when the signal wasn't sent, instead of rejecting
   * (throwing) a WindowsKillError; check result.ok. Invalid arguments still reject (throw). Default true.
   */
  reject?: boolean | undefined;
}

export interface KillTreeOptions extends Omit<KillOptions, 'allowConsoleWide' | 'closeEndsProcess'> {
  /** Not for trees, which signal each process alone: only false is accepted. */
  allowConsoleWide?: false | undefined;
  /** Not for trees: only false is accepted (added in 4.0.0-beta.22). */
  closeEndsProcess?: false | undefined;
  /** Signal the process's descendants only, not the process itself. Default false. Renamed from includeRoot (its
   *  opposite) in 4.0.0-beta.16. */
  descendantsOnly?: boolean | undefined;
  /**
   * A skipped cmd.exe asks "Terminate batch job (Y/N)?" when a child of it ends by Ctrl+C, and waits. true:
   * end it then (watched for within wait, or for 5 s without one). Not for an interactive cmd.exe, which it
   * would close. Default false. Added in 4.0.0-beta.14.
   */
  endBatchPrompt?: boolean | undefined;
}

/** The options of killSync: as kill's, without cancelSignal. */
export type KillSyncOptions = Omit<KillOptions, 'cancelSignal'>;
/** The options of killTreeSync: as killTree's, without cancelSignal. */
export type KillTreeSyncOptions = Omit<KillTreeOptions, 'cancelSignal'>;

/** What every KillResult has, delivered or not. */
interface KillResultCommon {
  pid: number;
  signal: string | number;
  /** How it was delivered: a Windows method, 'process.kill' (off Windows), or null (nothing delivered, and signal 0 on Windows). */
  method: KillMethod | 'process.kill' | null;
  /** The Windows error of the failing step, 0 if none. */
  win32Error: number;
  /** Helper method: a process joined the target's console during the send and may have received it too. */
  othersMayHaveReceived: boolean;
  /** SIGCLOSE with closeEndsProcess: the process was still running afterwards and could not be ended. */
  processNotEnded: boolean;
  /** SIGINT sent, but the process ignores Ctrl+C (started in a new process group, or it turned Ctrl+C off), so
   *  nothing happens: SIGBREAK reaches it. False when that couldn't be read (added in 4.0.0-beta.11). */
  ctrlCIgnored: boolean;
  /** breakIfCtrlCIgnored: the process ignores Ctrl+C, so SIGBREAK was sent instead (added in 4.0.0-beta.12). */
  sentBreak: boolean;
  /** A console signal went to a GUI program: its own Ctrl handler ran if it set one up; if not, Windows ended it
   *  at once (exit code 0xC000013A), with no chance to save. SIGTERM asks it to close (added in 4.0.0-beta.16). */
  guiProgram: boolean;
  /** With wait: whether the process exited in time; undefined without wait. */
  exited: boolean | undefined;
  /** With forceAfter: it was still running then, and SIGKILL was sent. */
  forced: boolean;
}

/** A signal that was delivered, or (requested) whose request was posted. `if (result.ok)` narrows to this. */
export interface KillDelivered extends KillResultCommon {
  ok: true;
  /** SIGTERM: the close request was posted, and the app may still refuse it. */
  requested: boolean;
  status: 'ok' | 'requested';
  reason: null;
}

/** A signal that wasn't delivered: status says why. */
export interface KillNotDelivered extends KillResultCommon {
  ok: false;
  requested: false;
  status: Exclude<KillStatus, 'ok' | 'requested'>;
  /** Why no method could deliver it (status 'method-unavailable'). */
  reason: KillReason | null;
}

/** The outcome of a kill: check ok, which narrows status and reason. */
export type KillResult = KillDelivered | KillNotDelivered;

/**
 * One process of a tree. pid is 0 in an entry for no process: a forced end couldn't look for children started
 * later, so some may still be running (status 'system', added in 4.0.0-beta.22).
 */
export type KillTreeEntry = KillResult & {
  /**
   * Not signaled: a cmd.exe with child processes, for SIGINT and SIGBREAK. Running a batch file, it
   * would ask "Terminate batch job (Y/N)?" and wait; left alone, it goes on when its children exit. It still
   * asks if a child of it ends by Ctrl+C: with endBatchPrompt it is then ended, and forced is true.
   */
  skipped: boolean;
};

interface KillTreeResultCommon {
  pid: number;
  signal: string | number;
  /**
   * The Windows error behind listStatus, 0 if none. With 'protected-match', 0 is a critical process (or, in a search,
   * one it never picks); any other is why Windows couldn't say whether one is. Added in 4.0.0-beta.27.
   */
  win32Error: number;
  /** Deepest first, then the process itself (unless descendantsOnly), then children a forced end found later. */
  processes: KillTreeEntry[];
}

/**
 * The outcome of a killTree. ok: every process was signaled (or skipped, or had already exited), and with
 * wait, every one exited; it narrows listStatus to 'ok' and unopened to 0.
 */
export type KillTreeResult =
  | (KillTreeResultCommon & { ok: true; listStatus: 'ok'; unopened: 0 })
  | (KillTreeResultCommon & {
      ok: false;
      /**
       * Of listing the process and its descendants, not the outcome: 'ok' when they were found, even if
       * some couldn't be signaled. Otherwise why nothing was sent; processes is then empty.
       */
      listStatus: KillTreeListStatus;
      /** Descendants this process can't open (an elevated process, say): not signaled. */
      unopened: number;
    });

/**
 * The options of explain: killSync's. Each is checked as killSync checks it, so explain refuses what the send would
 * refuse; wait, forceAfter, trace and reject then don't apply, as nothing is sent (they were refused or left out of the
 * type before 4.0.0-beta.24).
 */
export type ExplainOptions = KillSyncOptions;

/**
 * What explain says of one method: 'not-tried' (not enabled for this send, or the process couldn't be opened),
 * 'passed' (nothing seen would stop it), 'unsure' (the same, but only the attempt tells whether it works), or
 * 'refused' (it would not send: reason or win32Error says why).
 */
export type KillCheck = 'not-tried' | 'passed' | 'unsure' | 'refused';

/** One method's check in a KillExplanation. */
export interface KillMethodCheck {
  check: KillCheck;
  /** 'refused': why, unless win32Error says it. */
  reason: KillReason | null;
  /** 'refused': the Windows error, such as 5 (access denied); 0 if none. */
  win32Error: number;
}

/**
 * What kill() would do with the same arguments, as the library's wk_explain tells; nothing was sent. ok means only
 * that nothing seen would stop the send: look at the check of `method`, which is 'unsure' when only the attempt can
 * tell. No promise: the process can change before a send (added in 4.0.0-beta.22).
 */
export interface KillExplanation {
  /** Nothing seen would stop the send (status 'ok' or 'requested'). */
  ok: boolean;
  /** SIGTERM: the close request would be posted, and the app may still refuse it. */
  requested: boolean;
  pid: number;
  signal: string | number;
  /** The method that would go first; null if none would. */
  method: KillMethod | null;
  /** The status the send would give: an error is one it is known to give. */
  status: KillStatus;
  reason: KillReason | null;
  win32Error: number;
  /** SIGINT would be delivered, but the process ignores Ctrl+C, so nothing would happen. */
  ctrlCIgnored: boolean;
  /** breakIfCtrlCIgnored: SIGBREAK would go instead of SIGINT. */
  sentBreak: boolean;
  /** A console signal would go to a GUI program (see KillResult's guiProgram). */
  guiProgram: boolean;
  /** What the process runs: IMAGE_FILE_MACHINE_AMD64 (0x8664), _I386 (0x14c), _ARM64 (0xaa64), ...; 0: unknown. */
  machine: number;
  /** 2: a GUI program; 3: a console program; 0: unknown. */
  subsystem: number;
  /** Whether the process ignores Ctrl+C, whatever the signal; null: unknown. */
  ignoresCtrlC: boolean | null;
  /** null: not checked (always so in this version). */
  othersOnConsole: boolean | null;
  /** The methods' checks, in the order they would be tried. */
  kernel32: KillMethodCheck;
  helper: KillMethodCheck;
  window: KillMethodCheck;
  terminate: KillMethodCheck;
}

/**
 * A WindowsKillError's code. Node's own where process.kill has one; ETIMEDOUT after `wait`; ENOTSUP for
 * what this platform can't do; and the package's own, in Node's ERR_ style for library errors.
 */
export type WindowsKillErrorCode =
  | 'ESRCH' // no such process
  | 'EPERM' // not allowed to signal it (an elevated process, say)
  | 'EINVAL' // a PID Windows never gives out, or a signal Windows doesn't take
  | 'ETIMEDOUT' // still running after `wait` (or after closeEndsProcess)
  | 'ENOTSUP' // not on this platform (killTree off Windows, ...)
  | 'ERR_WINDOWS_KILL_NOT_ATTACHED' // the target has no console this can reach
  | 'ERR_WINDOWS_KILL_NO_METHOD' // no delivery method could send it; see error.reason
  | 'ERR_WINDOWS_KILL_SYSTEM' // an unexpected Windows error; see error.win32Error
  | 'ERR_WINDOWS_KILL_PROTECTED_MATCH' // a critical system process (see allowCritical), or a search matched this process, one that started it, or PID 0 or 4
  | 'ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN' // a search can't tell who started this process (Git Bash)
  | 'ERR_WINDOWS_KILL_SEVERAL_MATCHES'; // several processes match, without match.all

const errorCodes: Readonly<Record<KillStatus, WindowsKillErrorCode | undefined>> = {
  ok: undefined,
  requested: undefined,
  'invalid-argument': 'EINVAL',
  'no-such-process': 'ESRCH',
  permission: 'EPERM',
  'not-attached': 'ERR_WINDOWS_KILL_NOT_ATTACHED',
  'method-unavailable': 'ERR_WINDOWS_KILL_NO_METHOD',
  system: 'ERR_WINDOWS_KILL_SYSTEM',
  'protected-match': 'ERR_WINDOWS_KILL_PROTECTED_MATCH',
  'ancestors-unknown': 'ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN',
  'several-matches': 'ERR_WINDOWS_KILL_SEVERAL_MATCHES',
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
  /** The result that failed: a KillResult, for killTree a KillTreeResult, for stopService a StopServiceResult. */
  readonly result: KillResult | KillTreeResult | StopServiceResult | undefined;
  readonly reason: KillReason | null;
  readonly win32Error: number;

  /** @internal The package creates these; the parameters may change. */
  constructor(
    code: WindowsKillErrorCode,
    message: string,
    pid?: number,
    result?: KillResult | KillTreeResult | StopServiceResult,
    cause?: unknown,
  ) {
    super(message, cause === undefined ? undefined : { cause });
    this.code = code;
    this.pid = pid;
    this.result = result;
    this.reason = result !== undefined && 'reason' in result ? result.reason : null;
    this.win32Error = result?.win32Error ?? 0;
  }
}

// ---- Arguments ---------------------------------------------------------------------------------

function argError(code: 'ERR_INVALID_ARG_TYPE' | 'ERR_INVALID_ARG_VALUE' | 'ERR_OUT_OF_RANGE', message: string): Error {
  const error = code === 'ERR_OUT_OF_RANGE' ? new RangeError(message) : new TypeError(message);
  return Object.assign(error, { code });
}

const isWindows = process.platform === 'win32';

// The library's numbers (WK_SIG*).
const signalNumbers: Readonly<Record<WindowsSignal, number>> = {
  SIGBREAK: 21,
  SIGINT: 2,
  SIGCLOSE: 0x101,
  SIGSHUTDOWN: 0x102,
  SIGKILL: 9,
  SIGTERM: 15,
};
// Node's numbers for these on Windows (os.constants.signals), the library's too. SIGCLOSE and SIGSHUTDOWN have none.
const nodeNumbers: Readonly<Record<number, WindowsSignal>> = {
  2: 'SIGINT',
  9: 'SIGKILL',
  15: 'SIGTERM',
  21: 'SIGBREAK',
};

const methodBits: Readonly<Record<KillMethod, number>> = {
  helper: 0x01,
  kernel32: 0x02,
  window: 0x10,
  terminate: 0x20,
};
const bitMethods = new Map<number, KillMethod>(
  Object.entries(methodBits).map(([name, bit]) => [bit, name as KillMethod]),
);
const methodDefault = 0x80000000;
const methodService = 0x40; // results only, so not in methodBits
const flagTrace = 0x01;
const flagAllowTerminate = 0x08;
const flagAllowConsoleWide = 0x10;
const flagAllowEndSession = 0x20;
const flagBreakIfCtrlCIgnored = 0x40;
const flagCtrlCExitCode = 0x80;
const flagAllowThreadQuit = 0x100;
const flagAllowCritical = 0x200;
const noteOthersMayHaveReceived = 0x01;
const noteProcessNotEnded = 0x02;
const noteCtrlCIgnored = 0x04;
const noteSentBreak = 0x08;
const noteGuiProgram = 0x10;
const maxWait = 0xfffffffe;
const maxTimerMs = 0x7fffffff;
const maxCloseEnd = 3600000;

// The names are the library's (wk_status_name, wk_reason_name). 8 (buffer too small: the addon retries it) and 9
// (cancelled: the cancelSignal rejects instead) never reach a result (see tests/vectors/result-names.json): 'system', as
// a status newer than this package is.
function statusName(status: number): KillStatus {
  return status === 8 || status === 9 ? 'system' : ((loadNative().statusName(status) as KillStatus | null) ?? 'system');
}

function reasonName(reason: number): KillReason | null {
  return loadNative().reasonName(reason) as KillReason | null;
}

// A reason's number, for wk_reason_string: the library numbers them from 1 without a gap.
function reasonValue(reason: KillReason): number {
  let n = 1;
  for (let name = reasonName(n); name !== null && name !== reason; name = reasonName(n)) n++;
  return n;
}

/**
 * A ChildProcess that has exited: Node has closed its handle, so Windows may already have given its PID
 * to another process. Node's own child.kill() does nothing then; neither does this package. Until
 * exitCode or signalCode is set, Node still holds the handle, so the PID is still the child's.
 */
function hasExited(target: unknown): boolean {
  if (typeof target !== 'object' || target === null) {
    return false;
  }
  const t = target as { exitCode?: unknown; signalCode?: unknown };
  return (t.exitCode ?? null) !== null || (t.signalCode ?? null) !== null;
}

function pidOf(target: unknown): number {
  const pid: unknown = typeof target === 'object' && target !== null ? (target as { pid?: unknown }).pid : target;
  if (typeof pid !== 'number') {
    throw argError(
      'ERR_INVALID_ARG_TYPE',
      typeof target === 'object' && target !== null
        ? 'The target has no pid (a ChildProcess that failed to start?)'
        : 'The "pid" argument must be a number or an object with a pid',
    );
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
    throw argError(
      'ERR_OUT_OF_RANGE',
      `The "${name}" option must be an integer from ${min} to ${max}. Received ${String(value)}`,
    );
  }
  return value;
}

function checkBool(name: string, value: unknown): boolean {
  if (value !== undefined && typeof value !== 'boolean') {
    throw argError('ERR_INVALID_ARG_TYPE', `The "${name}" option must be a boolean`);
  }
  return value === true;
}

/**
 * An AbortError, as Node's own APIs reject with: code ABORT_ERR, the reason as cause. result: what the call had
 * done by then; undefined when the abort came before anything was sent.
 */
function abortError(cancelSignal: AbortSignal, result?: KillResult | KillTreeResult | StopServiceResult): Error {
  return Object.assign(new Error('The operation was aborted', { cause: cancelSignal.reason }), {
    name: 'AbortError',
    code: 'ABORT_ERR',
    result,
  });
}

function throwIfAborted(cancelSignal: AbortSignal | undefined): void {
  if (cancelSignal?.aborted === true) {
    throw abortError(cancelSignal);
  }
}

function checkCancelSignal(value: unknown, sync: boolean): AbortSignal | undefined {
  if (value === undefined) {
    return undefined;
  }
  if (sync) {
    throw argError('ERR_INVALID_ARG_VALUE', 'The Sync functions do not take cancelSignal: use the Promise form');
  }
  if (!(value instanceof AbortSignal)) {
    throw argError('ERR_INVALID_ARG_TYPE', 'The "cancelSignal" option must be an AbortSignal');
  }
  return value;
}

function checkOptions(options: unknown): KillOptions & KillTreeOptions {
  if (options === undefined) {
    return {};
  }
  if (typeof options !== 'object' || options === null) {
    throw argError('ERR_INVALID_ARG_TYPE', 'The "options" argument must be an object');
  }
  return options;
}

interface Request {
  pid: number;
  /** As given (name or number), for the result. */
  signal: string | number;
  /** The library's signal number; undefined when it has none, or process.kill() sends it. */
  wkSignal: number | undefined;
  methods: number;
  flags: number;
  closeEndMs: number;
  /** -1: no wait. */
  waitMs: number;
  /** -1: never forced. */
  forceAfterMs: number;
  cancelSignal: AbortSignal | undefined;
  includeRoot: boolean;
  endBatchPrompt: boolean;
  /** A signal this platform doesn't send (SIGHUP on Windows, say); the result is 'invalid-argument'. */
  unsupported: boolean;
  /** Windows: signal 0, the library's wk_process_exists. */
  exists: boolean;
}

function prepare(target: KillTarget, signal: unknown, rawOptions: unknown, tree: boolean, sync: boolean): Request {
  const pid = pidOf(target);
  const given = checkSignal(signal);
  const options = checkOptions(rawOptions);
  const forceAfter = options.forceAfter === undefined ? -1 : checkMs('forceAfter', options.forceAfter, 0, maxWait);
  let wait = options.wait === undefined ? -1 : checkMs('wait', options.wait, 0, maxWait);
  if (forceAfter >= 0) {
    if (wait < 0) {
      wait = Math.min(forceAfter + 5000, maxWait);
    } else if (wait < forceAfter) {
      throw argError('ERR_INVALID_ARG_VALUE', 'The "wait" option must be at least forceAfter');
    }
    if (given === 'SIGKILL' || given === 9 || given === 0) {
      throw argError('ERR_INVALID_ARG_VALUE', `forceAfter does not apply to signal ${String(given)}`);
    }
  }
  if (given === 0 && wait >= 0) {
    throw argError('ERR_INVALID_ARG_VALUE', 'wait does not apply to signal 0');
  }
  const request: Request = {
    pid,
    signal: given,
    wkSignal: undefined,
    methods: methodDefault,
    flags: debug.enabled ? flagTrace : 0,
    closeEndMs: 0,
    waitMs: wait,
    forceAfterMs: forceAfter,
    cancelSignal: checkCancelSignal(options.cancelSignal, sync),
    includeRoot: !checkBool('descendantsOnly', options.descendantsOnly),
    endBatchPrompt: checkBool('endBatchPrompt', options.endBatchPrompt),
    unsupported: false,
    exists: false,
  };
  // Removed in 5.0.0: a beta's includeRoot, else ignored as unknown, would signal the root it meant to spare.
  if (tree && 'includeRoot' in options) {
    throw argError(
      'ERR_INVALID_ARG_VALUE',
      'The "includeRoot" option was renamed in 4.0.0-beta.16: use descendantsOnly: true for includeRoot: false',
    );
  }
  // Ignored, descendantsOnly would signal the one process it means to spare.
  if (!tree && (!request.includeRoot || request.endBatchPrompt)) {
    throw argError(
      'ERR_INVALID_ARG_VALUE',
      'descendantsOnly and endBatchPrompt are for trees: use killTree or killTreeSync',
    );
  }
  if (tree && checkBool('allowConsoleWide', options.allowConsoleWide)) {
    throw argError(
      'ERR_INVALID_ARG_VALUE',
      "killTree signals each process alone: allowConsoleWide would signal a console's processes twice",
    );
  }
  const closeEndsProcess: unknown = options.closeEndsProcess;
  if (tree && closeEndsProcess !== undefined && closeEndsProcess !== false) {
    throw argError('ERR_INVALID_ARG_VALUE', 'killTree does not take closeEndsProcess');
  }
  if (checkBool('trace', options.trace)) request.flags |= flagTrace;
  if (checkBool('allowConsoleWide', options.allowConsoleWide)) request.flags |= flagAllowConsoleWide;
  if (checkBool('allowEndSession', options.allowEndSession)) request.flags |= flagAllowEndSession;
  if (checkBool('allowThreadQuit', options.allowThreadQuit)) request.flags |= flagAllowThreadQuit;
  if (checkBool('allowCritical', options.allowCritical)) request.flags |= flagAllowCritical;
  if (checkBool('breakIfCtrlCIgnored', options.breakIfCtrlCIgnored)) request.flags |= flagBreakIfCtrlCIgnored;
  if (checkBool('ctrlCExitCode', options.ctrlCExitCode)) request.flags |= flagCtrlCExitCode;
  if (options.methods !== undefined) {
    if (!Array.isArray(options.methods) || options.methods.length === 0) {
      throw argError('ERR_INVALID_ARG_VALUE', 'The "methods" option must be a non-empty array');
    }
    request.methods = 0;
    for (const method of options.methods as unknown[]) {
      const bit =
        typeof method === 'string' && Object.hasOwn(methodBits, method) ? methodBits[method as KillMethod] : undefined;
      if (bit === undefined) {
        throw argError(
          'ERR_INVALID_ARG_VALUE',
          `Unknown method ${String(method)}; the methods are ${Object.keys(methodBits).join(', ')}`,
        );
      }
      request.methods |= bit;
    }
  }

  // The library's number for the signal, for a tree on every platform: trees are Windows only. Else off Windows,
  // process.kill() sends it.
  const byLibrary = isWindows || tree;
  const name = typeof given === 'number' ? (byLibrary ? nodeNumbers[given] : undefined) : given;
  const wkSignal =
    name !== undefined && Object.hasOwn(signalNumbers, name) ? signalNumbers[name as WindowsSignal] : undefined;
  request.wkSignal = byLibrary ? wkSignal : undefined;
  // SIGKILL terminates, as process.kill does; naming it is the opt-in the library's flag stands for.
  if (wkSignal === signalNumbers.SIGKILL) request.flags |= flagAllowTerminate;
  if (closeEndsProcess !== undefined && closeEndsProcess !== false) {
    if (wkSignal !== signalNumbers.SIGCLOSE) {
      throw argError('ERR_INVALID_ARG_VALUE', 'closeEndsProcess applies to SIGCLOSE only');
    }
    request.closeEndMs =
      closeEndsProcess === true ? 5000 : checkMs('closeEndsProcess', closeEndsProcess, 1, maxCloseEnd);
  }
  if (given === 0) {
    if (tree) {
      throw argError('ERR_INVALID_ARG_VALUE', 'killTree does not take signal 0');
    }
    request.exists = isWindows; // nothing is sent: wk_process_exists, which refuses a PID with its low bits set
  } else if (byLibrary) {
    request.unsupported = wkSignal === undefined;
  } else {
    // A number is the system's to judge, and Linux looks for the process first.
    request.unsupported = typeof given === 'string' && !Object.hasOwn(constants.signals, given);
  }
  return request;
}

// ---- Results -----------------------------------------------------------------------------------

function fromNative(request: Request, o: NativeOutcome): KillResult {
  const status = statusName(o.status);
  // ok and status agree by construction; TypeScript can't follow a computed ok into the union.
  return {
    ok: status === 'ok' || status === 'requested',
    requested: status === 'requested',
    pid: o.pid === 0 ? request.pid : o.pid,
    signal: request.signal,
    method: bitMethods.get(o.method) ?? null,
    status,
    reason: reasonName(o.reason),
    win32Error: o.win32Error,
    othersMayHaveReceived: (o.notes & noteOthersMayHaveReceived) !== 0,
    processNotEnded: (o.notes & noteProcessNotEnded) !== 0,
    ctrlCIgnored: (o.notes & noteCtrlCIgnored) !== 0,
    sentBreak: (o.notes & noteSentBreak) !== 0,
    guiProgram: (o.notes & noteGuiProgram) !== 0,
    exited: o.exited < 0 ? undefined : o.exited === 1,
    forced: o.forced,
  } as KillResult;
}

function treeStatus(status: KillStatus | undefined): KillTreeListStatus {
  switch (status) {
    case 'ok':
    case 'no-such-process':
    case 'permission':
    case 'invalid-argument':
    case 'protected-match':
    case 'ancestors-unknown':
    case 'several-matches':
      return status;
    default:
      return 'system';
  }
}

function fromNativeTree(request: Request, t: NativeTree): KillTreeResult {
  const listed = treeStatus(statusName(t.status));
  // The library's own pid, 0 too: that entry is no process, least of all the root.
  const processes = t.entries.map((e): KillTreeEntry => ({
    ...fromNative(request, e),
    pid: e.pid,
    skipped: e.skipped,
  }));
  return {
    ok: t.ok, // the library's rule, which implies listStatus 'ok' and unopened 0
    listStatus: listed,
    pid: request.pid,
    signal: request.signal,
    unopened: t.unopened,
    win32Error: t.win32Error,
    processes,
  } as KillTreeResult;
}

function posixResult(request: Request, status: KillStatus): KillResult {
  return {
    ok: status === 'ok',
    requested: false,
    pid: request.pid,
    signal: request.signal,
    method: status === 'ok' ? 'process.kill' : null,
    status,
    reason: null,
    win32Error: 0,
    othersMayHaveReceived: false,
    processNotEnded: false,
    ctrlCIgnored: false,
    sentBreak: false,
    guiProgram: false,
    exited: undefined,
    forced: false,
  } as KillResult;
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

function describe(result: KillResult): string {
  if (result.pid === 0) {
    return `can't look for children started later, so some may still be running (win32 error ${result.win32Error})`;
  }
  switch (result.status) {
    case 'no-such-process':
      return `no process ${result.pid}`;
    case 'permission':
      return `not allowed to signal process ${result.pid}`;
    case 'invalid-argument':
      if (isWindows && result.pid % 4 !== 0) {
        return `${result.pid} is not a PID Windows gives out`;
      }
      return isWindows && typeof result.signal === 'string' && !Object.hasOwn(signalNumbers, result.signal)
        ? `signal ${result.signal} is not supported on Windows; use SIGINT, SIGBREAK, SIGTERM, SIGKILL, SIGCLOSE or SIGSHUTDOWN`
        : `invalid argument (signal ${String(result.signal)}, pid ${result.pid})`;
    case 'not-attached':
      return `process ${result.pid} has no console this can reach`;
    case 'method-unavailable':
      return (
        `no delivery method succeeded for process ${result.pid}: ` +
        (result.reason === null ? 'unknown reason' : loadNative().reasonString(reasonValue(result.reason)))
      );
    case 'protected-match':
      return (
        `process ${result.pid} is critical to Windows` +
        (result.win32Error === 0 ? '' : `, or that can't be read (win32 error ${result.win32Error})`) +
        '; allowCritical signals it all the same'
      );
    default:
      return `process ${result.pid}: ${result.status} (win32 error ${result.win32Error})`;
  }
}

/** The error kill() rejects with for this result, or undefined when it succeeded. */
function errorFor(result: KillResult): WindowsKillError | undefined {
  if (!result.ok) {
    const code = errorCodes[result.status] ?? 'ERR_WINDOWS_KILL_SYSTEM';
    return new WindowsKillError(code, `kill ${code}: ${describe(result)}`, result.pid, result);
  }
  // It may still have exited within the wait: then it's a success.
  if (result.processNotEnded && result.exited !== true) {
    return new WindowsKillError(
      'ETIMEDOUT',
      `kill ETIMEDOUT: process ${result.pid} was still running after closeEndsProcess ` +
        `and could not be ended (win32 error ${result.win32Error})`,
      result.pid,
      result,
    );
  }
  if (result.exited === false) {
    return new WindowsKillError(
      'ETIMEDOUT',
      `kill ETIMEDOUT: process ${result.pid} is still running after the wait`,
      result.pid,
      result,
    );
  }
  return undefined;
}

function treeErrorFor(result: KillTreeResult, includeRoot: boolean): WindowsKillError | undefined {
  if (result.ok) {
    return undefined;
  }
  const listed = result.listStatus;
  if (listed !== 'ok') {
    const code = errorCodes[listed] ?? 'ERR_WINDOWS_KILL_SYSTEM';
    const text =
      listed === 'no-such-process'
        ? includeRoot
          ? `no process ${result.pid}`
          : `process ${result.pid} has no child processes, or doesn't exist`
        : listed === 'invalid-argument'
          ? isWindows && result.pid % 4 !== 0
            ? `${result.pid} is not a PID Windows gives out`
            : `signal ${String(result.signal)} is not supported on Windows; use SIGINT, SIGBREAK, SIGTERM, SIGKILL, SIGCLOSE or SIGSHUTDOWN`
          : listed === 'protected-match'
            ? `a process of the tree of ${result.pid} is critical to Windows` +
              (result.win32Error === 0 ? '' : `, or that can't be read (win32 error ${result.win32Error})`) +
              '; allowCritical signals it all the same'
            : `can't list the child processes of ${result.pid}`;
    return new WindowsKillError(code, `kill ${code}: ${text}; nothing sent`, result.pid, result);
  }
  const failed = result.processes.find((p) => !p.ok && !p.skipped && p.status !== 'no-such-process');
  if (failed !== undefined) {
    const code = errorCodes[failed.status] ?? 'ERR_WINDOWS_KILL_SYSTEM';
    return new WindowsKillError(code, `kill ${code}: ${describe(failed)}`, result.pid, result);
  }
  if (result.unopened !== 0) {
    return new WindowsKillError(
      'EPERM',
      `kill EPERM: ${result.unopened} child process(es) of ${result.pid} ` +
        "can't be opened by this process and were not signaled",
      result.pid,
      result,
    );
  }
  return new WindowsKillError(
    'ETIMEDOUT',
    `kill ETIMEDOUT: processes of the tree of ${result.pid} are still ` + 'running after the wait',
    result.pid,
    result,
  );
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

/**
 * Off Windows: resolves whether the process exited within ms. A ChildProcess (it has an exitCode) is watched
 * for 'exit'; for any other target, one with a once() of its own too, the PID is polled.
 * Rejects with an AbortError when cancelSignal aborts.
 */
async function waitOffWindows(
  target: unknown,
  pid: number,
  ms: number,
  cancelSignal: AbortSignal | undefined,
): Promise<boolean> {
  throwIfAborted(cancelSignal);
  if (hasExited(target)) {
    return true;
  }
  const child =
    typeof target === 'object' && target !== null && 'once' in target && 'exitCode' in target
      ? (target as ChildProcess)
      : undefined;
  if (child !== undefined) {
    return new Promise((resolve, reject) => {
      const done = (): void => {
        clearTimeout(timer);
        child.off('exit', onExit);
        cancelSignal?.removeEventListener('abort', onAbort);
      };
      // Node's timers hold at most 2^31-1 ms and fire at once past it: a longer wait re-arms in parts.
      let timer: ReturnType<typeof setTimeout>;
      const arm = (left: number): void => {
        timer = setTimeout(
          () => {
            if (left > maxTimerMs) {
              arm(left - maxTimerMs);
            } else {
              done();
              resolve(false);
            }
          },
          Math.min(left, maxTimerMs),
        );
      };
      arm(ms);
      const onExit = (): void => {
        done();
        resolve(true);
      };
      const onAbort = (): void => {
        done();
        if (cancelSignal !== undefined) reject(abortError(cancelSignal));
      };
      child.once('exit', onExit);
      cancelSignal?.addEventListener('abort', onAbort, { once: true });
    });
  }
  const deadline = Date.now() + ms;
  for (;;) {
    throwIfAborted(cancelSignal);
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

/** WK_ERR_INVALID_ARGUMENT: the library checks the arguments before the cancel, and sent nothing. */
const statusInvalidArgument = 1;
/** WK_ERR_CANCELLED: the abort came before the library sent anything. */
const statusCancelled = 9;

/**
 * Awaits a native Promise form, cancelling its wait if cancelSignal aborts; then rejects with an AbortError
 * if it did, with toResult's result unless nothing was sent. Refused arguments are the outcome, aborted or not.
 */
async function cancelable<T extends { status: number; trace?: NativeTraceLine[] }>(
  call: Cancelable<T>,
  cancelSignal: AbortSignal | undefined,
  toResult: (outcome: T) => KillResult | KillTreeResult | StopServiceResult,
): Promise<T> {
  let outcome: T;
  const onAbort = (): void => {
    call.cancel();
  };
  cancelSignal?.addEventListener('abort', onAbort, { once: true });
  try {
    outcome = traced(await call);
  } finally {
    // A native failure (out of memory) is thrown as it is, aborted or not: the signal may have been sent.
    cancelSignal?.removeEventListener('abort', onAbort);
  }
  if (cancelSignal?.aborted === true && outcome.status !== statusInvalidArgument) {
    throw abortError(cancelSignal, outcome.status === statusCancelled ? undefined : toResult(outcome));
  }
  return outcome;
}

const forceGraceMs = 1000;

/** Off Windows, after process.kill() delivered: the wait, and with forceAfter, SIGKILL if still running. */
async function finishOffWindows(target: KillTarget, request: Request, result: KillResult): Promise<void> {
  let waited = 0;
  if (request.forceAfterMs >= 0) {
    const started = Date.now();
    if (await waitOffWindows(target, request.pid, request.forceAfterMs, request.cancelSignal)) {
      result.exited = true;
      return;
    }
    try {
      // A ChildProcess's own kill() sends nothing once it has exited, when its PID may be another process's.
      const child = target as Partial<ChildProcess>;
      if (typeof child === 'object' && typeof child.kill === 'function' && 'exitCode' in child) {
        result.forced = child.kill('SIGKILL');
      } else {
        process.kill(request.pid, 'SIGKILL');
        result.forced = true;
      }
    } catch {
      /* exited meanwhile, or not allowed: the wait below tells */
    }
    waited = Date.now() - started;
  }
  // A SIGKILL'd process still takes a moment to end: after a force, wait at least forceGraceMs for it.
  result.exited = await waitOffWindows(
    target,
    request.pid,
    Math.max(result.forced ? forceGraceMs : 0, request.waitMs - waited),
    request.cancelSignal,
  );
}

async function sendAsync(
  target: KillTarget,
  signal: KillSignal,
  options: KillOptions | undefined,
): Promise<KillResult> {
  const request = prepare(target, signal, options, false, false);
  // Wrong arguments first, then an abort, then the process: the library's order, so it is asked when aborted too.
  if (request.unsupported) {
    return posixResult(request, 'invalid-argument');
  }
  const aborted = request.cancelSignal?.aborted === true;
  if (!aborted && hasExited(target)) {
    return posixResult(request, 'no-such-process');
  }
  if (request.exists) {
    const result = fromNative(request, loadNative().exists(request.pid));
    if (result.status !== 'invalid-argument') {
      throwIfAborted(request.cancelSignal);
    }
    return result;
  }
  if (request.wkSignal === undefined) {
    throwIfAborted(request.cancelSignal);
    const result = viaProcessKill(request);
    if (result.ok && request.waitMs >= 0) {
      try {
        await finishOffWindows(target, request, result);
      } catch (error) {
        // Only an abort rejects, and the signal was sent: the result goes with it, as on Windows.
        throw Object.assign(error as Error, {
          result: { ...result, exited: hasExited(target) || !isRunning(request.pid) },
        });
      }
    }
    return result;
  }
  const outcome = await cancelable(
    loadNative().send(
      nativeTarget(target, request.pid),
      request.wkSignal,
      request.methods,
      request.flags,
      request.closeEndMs,
      request.waitMs,
      request.forceAfterMs,
      true,
      aborted,
      collects(request.flags),
    ),
    request.cancelSignal,
    (o) => fromNative(request, o),
  );
  return fromNative(request, outcome);
}

function sendBlocking(target: KillTarget, signal: KillSignal, options: KillSyncOptions | undefined): KillResult {
  const request = prepare(target, signal, options, false, true);
  if (request.unsupported) {
    return posixResult(request, 'invalid-argument');
  }
  if (hasExited(target)) {
    return posixResult(request, 'no-such-process');
  }
  if (request.exists) {
    return fromNative(request, loadNative().exists(request.pid));
  }
  if (request.wkSignal === undefined) {
    if (request.waitMs >= 0) {
      // A child of this process stays a zombie until Node's event loop reaps it, so a blocking wait
      // could never see it exit.
      throw notOnThisPlatform(
        'the wait and forceAfter options of the Sync functions need the event loop: ' + 'use the Promise form',
        request.pid,
      );
    }
    return viaProcessKill(request);
  }
  return fromNative(
    request,
    traced(
      loadNative().send(
        nativeTarget(target, request.pid),
        request.wkSignal,
        request.methods,
        request.flags,
        request.closeEndMs,
        request.waitMs,
        request.forceAfterMs,
        false,
        undefined,
        collects(request.flags),
      ),
    ),
  );
}

/** Whether a failed result rejects (throws): options.reject, default true. */
function rejects(options: unknown): boolean {
  const value = (options as { reject?: unknown } | null | undefined)?.reject;
  return value === undefined ? true : checkBool('reject', value);
}

function logResult(name: string, result: KillResult): void {
  if (debug.enabled) {
    debug(
      '%s pid %d signal %s: %s, method %s, win32 error %d, exited %s, forced %s',
      name,
      result.pid,
      String(result.signal),
      result.status,
      String(result.method),
      result.win32Error,
      String(result.exited),
      String(result.forced),
    );
  }
}

function logTree(name: string, result: KillTreeResult): void {
  if (debug.enabled) {
    debug(
      '%s pid %d signal %s: list %s, ok %s, %d processes, %d unopened',
      name,
      result.pid,
      String(result.signal),
      result.listStatus,
      String(result.ok),
      result.processes.length,
      result.unopened,
    );
    for (const entry of result.processes) {
      logResult(`${name} entry${entry.skipped ? ' (skipped)' : ''}`, entry);
    }
  }
}

/**
 * Sends a signal, like process.kill(). Resolves the result when it was delivered (or, for SIGTERM,
 * requested), and with `wait`, once the process exited. Rejects with a WindowsKillError otherwise,
 * unless options.reject is false: then it resolves the result either way (check result.ok).
 */
export async function kill(
  target: KillTarget,
  signal: KillSignal = 'SIGTERM',
  options?: KillOptions,
): Promise<KillResult> {
  const reject = rejects(options);
  const result = await sendAsync(target, signal, options);
  logResult('kill', result);
  const error = reject ? errorFor(result) : undefined;
  if (error !== undefined) {
    throw error;
  }
  return result;
}

/** kill(), blocking. */
export function killSync(target: KillTarget, signal: KillSignal = 'SIGTERM', options?: KillSyncOptions): KillResult {
  const reject = rejects(options);
  const result = sendBlocking(target, signal, options);
  logResult('killSync', result);
  const error = reject ? errorFor(result) : undefined;
  if (error !== undefined) {
    throw error;
  }
  return result;
}

/**
 * Whether the process exists, as POSIX kill(pid, 0) tells; nothing is sent. killSync(target, 0) as a boolean: true
 * also for a process this account may not open (another user's, or an elevated one). Throws a WindowsKillError for a
 * PID Windows never gives out (either of its two low bits set) or an open that failed otherwise. The answer can be out
 * of date at once: the process may exit. Off Windows, process.kill(pid, 0). Added in 4.0.0-beta.22.
 */
export function exists(target: KillTarget): boolean {
  const result = sendBlocking(target, 0, undefined);
  if (result.status === 'ok' || result.status === 'permission') {
    return true;
  }
  if (result.status === 'no-such-process') {
    return false;
  }
  throw errorFor(result) ?? new WindowsKillError('ERR_WINDOWS_KILL_SYSTEM', 'kill: no answer', result.pid, result);
}

// ---- The trace -------------------------------------------------------------------------------------

/** What a traced attempt came to (added in 4.0.0-beta.22). */
export type TraceOutcome = 'delivered' | 'not-attempted' | 'failed' | 'requested' | 'unknown';

/**
 * One line of the debug trace (the trace option), as setTrace's function gets it: an attempt with one method, a forced
 * end, a cmd.exe ended at its question, or a service stop. The library's wk_trace_event (added in 4.0.0-beta.22).
 */
export interface TraceEvent {
  /** The process this attempt was for: in a tree, that entry's; for a service, its process, or 0 if it has none. */
  pid: number;
  /** What this attempt was to send; null for a service stop, which sends none. */
  signal: WindowsSignal | null;
  /** A forced end is 'terminate', a service stop 'service'. */
  method: KillMethod | 'service' | null;
  /**
   * 'delivered' (sent, or this attempt ended the process), 'not-attempted' (the method doesn't apply here, or lacks
   * what it needs), 'failed' (tried, and nothing was sent, or it didn't end the process), 'requested' (asked for; the
   * target may still refuse) or 'unknown' (a helper's outcome is unknown: it may have been sent).
   */
  outcome: TraceOutcome;
  /** The attempt's own Windows error, 0 if none is known. */
  win32Error: number;
  /** As in KillResult, for this attempt alone. */
  othersMayHaveReceived: boolean;
  /** As in KillResult, for this attempt alone. */
  processNotEnded: boolean;
  /** The line stderr would get, without its end. For people to read: its words can change in any release. */
  text: string;
}

const traceOutcomes: readonly TraceOutcome[] = ['delivered', 'not-attempted', 'failed', 'requested', 'unknown'];
const signalNames = new Map<number, WindowsSignal>(
  Object.entries(signalNumbers).map(([name, n]) => [n, name as WindowsSignal]),
);
let traceCallback: ((event: TraceEvent) => void) | null = null;

/**
 * Gives the debug trace's lines (the trace option) to callback instead of stderr, for a program that has no stderr to
 * look at, such as a GUI program or a service; null goes back to stderr. One for this thread (a Worker sets its own).
 * Windows only; elsewhere nothing is traced, and it is never called. The library's wk_set_trace (added in
 * 4.0.0-beta.22).
 *
 * It runs on this JavaScript thread, never on the library's: the native call keeps the lines of a traced call, and they
 * reach callback in their order right after it, before a Sync function returns or the promise settles. It may call
 * windows-kill. An exception from it is dropped: that line is lost, and the rest still come.
 */
export function setTrace(callback: ((event: TraceEvent) => void) | null): void {
  if (callback !== null && typeof callback !== 'function') {
    throw argError('ERR_INVALID_ARG_TYPE', 'setTrace takes a function, or null');
  }
  if (callback !== null && isWindows) {
    loadNative().enableTrace();
  }
  traceCallback = callback;
}

/**
 * How long a send waits for a helper program to start and send the event, in milliseconds, instead of 10000: for a
 * machine whose security software holds up new programs. null goes back to 10000; at most 3600000. A helper that takes
 * longer is ended, and the send fails with code ERR_WINDOWS_KILL_SYSTEM (win32Error 1460); no other method is tried,
 * as the signal may have gone out. One for the whole process, Workers included, for the sends that start after it
 * returns. Windows only; elsewhere it only checks ms. The library's wk_set_helper_timeout (added in 4.0.0-beta.24).
 */
export function setHelperTimeout(ms: number | null): void {
  const value = ms === null ? 0 : checkMs('helperTimeout', ms, 1, maxCloseEnd);
  if (isWindows) {
    loadNative().setHelperTimeout(value);
  }
}

/** Whether a call with these flags collects its trace lines for setTrace's function. */
function collects(flags: number): boolean {
  return (flags & flagTrace) !== 0 && traceCallback !== null;
}

/** A native outcome, after its trace lines went to setTrace's function. */
function traced<T extends { trace?: NativeTraceLine[] }>(outcome: T): T {
  for (const line of outcome.trace ?? []) {
    try {
      traceCallback?.({
        pid: line.pid,
        signal: signalNames.get(line.signal) ?? null,
        method: line.method === methodService ? 'service' : (bitMethods.get(line.method) ?? null),
        outcome: traceOutcomes[line.outcome] ?? 'unknown',
        win32Error: line.win32Error,
        othersMayHaveReceived: (line.notes & noteOthersMayHaveReceived) !== 0,
        processNotEnded: (line.notes & noteProcessNotEnded) !== 0,
        text: line.text,
      });
    } catch {
      /* dropped, as setTrace says */
    }
  }
  return outcome;
}

const checkNames: readonly KillCheck[] = ['not-tried', 'passed', 'unsure', 'refused'];

function methodCheck(c: NativeCheck): KillMethodCheck {
  return { check: checkNames[c.check] ?? 'refused', reason: reasonName(c.reason), win32Error: c.win32Error };
}

/** What the package answers itself, as sendBlocking does: nothing is known of the process. */
function nothingKnown(status: number): NativeExplanation {
  const none = { check: 0, reason: 0, win32Error: 0 };
  return {
    status,
    method: 0,
    win32Error: 0,
    reason: 0,
    notes: 0,
    machine: 0,
    subsystem: 0,
    ignoresCtrlC: -1,
    othersOnConsole: -1,
    kernel32: none,
    helper: none,
    window: none,
    terminate: none,
  };
}

/**
 * What kill(target, signal, options) would do, and why; nothing is sent, no helper started and no process ended. The
 * process is opened and read. A send that would fail is the answer, not an error: this throws only for wrong
 * arguments (signal 0: use exists). Windows only: throws a WindowsKillError ENOTSUP elsewhere, where kill() is
 * process.kill(). The library's wk_explain (added in 4.0.0-beta.22).
 */
export function explain(target: KillTarget, signal: KillSignal = 'SIGTERM', options?: ExplainOptions): KillExplanation {
  // Checked as kill() checks them, wait and forceAfter included, so explain refuses what the send would refuse.
  const request = prepare(target, signal, options, false, true);
  if (request.signal === 0) {
    throw argError('ERR_INVALID_ARG_VALUE', 'explain does not take signal 0: exists() checks that a process exists');
  }
  if (!isWindows) {
    throw notOnThisPlatform('explain is supported on Windows only', request.pid);
  }
  // Wrong arguments first, then the process, as in sendBlocking.
  const e =
    request.wkSignal === undefined
      ? nothingKnown(statusInvalidArgument)
      : hasExited(target)
        ? nothingKnown(2)
        : loadNative().explain(request.pid, request.wkSignal, request.methods, request.flags, request.closeEndMs);
  const status = statusName(e.status);
  return {
    ok: status === 'ok' || status === 'requested',
    requested: status === 'requested',
    pid: request.pid,
    signal: request.signal,
    method: bitMethods.get(e.method) ?? null,
    status,
    reason: reasonName(e.reason),
    win32Error: e.win32Error,
    ctrlCIgnored: (e.notes & noteCtrlCIgnored) !== 0,
    sentBreak: (e.notes & noteSentBreak) !== 0,
    guiProgram: (e.notes & noteGuiProgram) !== 0,
    machine: e.machine,
    subsystem: e.subsystem,
    ignoresCtrlC: e.ignoresCtrlC < 0 ? null : e.ignoresCtrlC !== 0,
    othersOnConsole: e.othersOnConsole < 0 ? null : e.othersOnConsole !== 0,
    kernel32: methodCheck(e.kernel32),
    helper: methodCheck(e.helper),
    window: methodCheck(e.window),
    terminate: methodCheck(e.terminate),
  };
}

/**
 * Before a tree is looked for: the library's signal number to go on, or the result when nothing can be
 * sent. Off Windows it throws ENOTSUP for a signal that trees take, reject or not: there is no tree to report on.
 */
function checkTree(target: KillTarget, request: Request): KillTreeResult | number {
  const nothingSent = (status: KillTreeListStatus): KillTreeResult => ({
    ok: false,
    listStatus: status,
    pid: request.pid,
    signal: request.signal,
    unopened: 0,
    win32Error: 0,
    processes: [],
  });
  if (request.wkSignal === undefined) {
    return nothingSent('invalid-argument'); // first, as in sendAsync
  }
  // An exited ChildProcess: its PID may be another process's now, and so would the tree found from it. Aborted, the
  // library looks at no process.
  if (request.cancelSignal?.aborted !== true && hasExited(target)) {
    return nothingSent('no-such-process');
  }
  if (!isWindows) {
    throwIfAborted(request.cancelSignal);
    throw notOnThisPlatform('killTree is supported on Windows only', request.pid);
  }
  return request.wkSignal;
}

/** The tree's result, or its WindowsKillError when it failed and options.reject isn't false. */
function finishTree(name: string, result: KillTreeResult, reject: boolean, includeRoot: boolean): KillTreeResult {
  logTree(name, result);
  const error = reject ? treeErrorFor(result, includeRoot) : undefined;
  if (error !== undefined) {
    throw error;
  }
  return result;
}

/** The library's WK_TREE_* flags for a request. */
function treeFlags(request: Request): number {
  return (request.includeRoot ? 0 : 0x1) | (request.endBatchPrompt ? 0x2 : 0);
}

/**
 * Signals a process and its descendants, as the CLI's --tree: deepest first, the process itself last,
 * each one alone. A cmd.exe with child processes is skipped for SIGINT and SIGBREAK (see
 * KillTreeEntry.skipped). A process that exits before its turn counts as done. Rejects with a
 * WindowsKillError, with the KillTreeResult as `result`, if any process could not be signaled, could not be
 * opened, or (with wait) was still running; with options.reject false it resolves the KillTreeResult either
 * way (check ok, and listStatus for why nothing was sent). With forceAfter, each process still running then
 * (but a skipped cmd.exe) is sent SIGKILL. Windows only: rejects with ENOTSUP elsewhere.
 */
export async function killTree(
  target: KillTarget,
  signal: KillSignal = 'SIGTERM',
  options?: KillTreeOptions,
): Promise<KillTreeResult> {
  const reject = rejects(options);
  const request = prepare(target, signal, options, true, false);
  const wkSignal = checkTree(target, request);
  if (typeof wkSignal !== 'number') {
    return finishTree('killTree', wkSignal, reject, request.includeRoot);
  }
  const tree = await cancelable(
    loadNative().tree(
      nativeTarget(target, request.pid),
      wkSignal,
      request.methods,
      request.flags,
      treeFlags(request),
      request.waitMs,
      request.forceAfterMs,
      true,
      request.cancelSignal?.aborted === true,
      collects(request.flags),
    ),
    request.cancelSignal,
    (t) => fromNativeTree(request, t),
  );
  return finishTree('killTree', fromNativeTree(request, tree), reject, request.includeRoot);
}

/** killTree(), blocking. */
export function killTreeSync(
  target: KillTarget,
  signal: KillSignal = 'SIGTERM',
  options?: KillTreeSyncOptions,
): KillTreeResult {
  const reject = rejects(options);
  const request = prepare(target, signal, options, true, true);
  const wkSignal = checkTree(target, request);
  if (typeof wkSignal !== 'number') {
    return finishTree('killTreeSync', wkSignal, reject, request.includeRoot);
  }
  const tree = traced(
    loadNative().tree(
      nativeTarget(target, request.pid),
      wkSignal,
      request.methods,
      request.flags,
      treeFlags(request),
      request.waitMs,
      request.forceAfterMs,
      false,
      undefined,
      collects(request.flags),
    ),
  );
  return finishTree('killTreeSync', fromNativeTree(request, tree), reject, request.includeRoot);
}

// ---- Searches ------------------------------------------------------------------------------------

/**
 * What find and killMatching look for: processes by what they run or do instead of by PID. Every field given must
 * match, and at least one must be given. Case is ignored, with no wildcards. Never found: this process, the processes
 * that started it, PID 0 and PID 4. Added in 4.0.0-beta.24.
 */
export interface ProcessMatch {
  /** The program's file name, exactly: 'node.exe'. */
  name?: string | undefined;
  /** The program's full path, exactly. */
  path?: string | undefined;
  /** A folder the program is in, at any depth: C:\App finds C:\App\bin\b.exe, not C:\App2\c.exe. */
  directory?: string | undefined;
  /** Text the command line contains. This process and the ones that started it are skipped, not refused. */
  commandLine?: string | undefined;
  /**
   * A variable in its environment (name case ignored; no `=` in it), which children inherit: a program started with
   * MY_JOB=123 is found with what it started. Skips this process and the ones that started it, as commandLine does.
   * Needs a 64-bit Node.js on 64-bit Windows. Added in 4.0.0-beta.24.
   */
  envName?: string | undefined;
  /** With envName: only where the variable has exactly this value (case counts). */
  envValue?: string | undefined;
  /** Listens on this TCP port (1 to 65535), IPv4 or IPv6; clients connected to it don't count. 0: any. */
  port?: number | undefined;
  /** killMatching signals every process that matches; without it, several are refused, as the command line's --all. */
  all?: boolean | undefined;
  /** Search even when who started this process can't be told (Git Bash; see 'ancestors-unknown'). */
  allowUnknownAncestors?: boolean | undefined;
  /**
   * Find critical system processes too (see 'protected-match'). A send to one still needs KillOptions.allowCritical,
   * which is enough for killMatching. Added in 4.0.0-beta.27.
   */
  allowCritical?: boolean | undefined;
}

/** A MatchedProcess's held handle, for the native send; undefined once closed. */
let heldBy: (process: MatchedProcess) => object | undefined;

/**
 * A process find found, held open: while it is, its PID can't go to another process, so kill, killTree and explain
 * given it reach the process that was found. kill and killTree send through the handle (since 4.0.0-beta.25), which
 * a call under way keeps holding until it ends, even if close() is called meanwhile. close() it when done; pid is
 * undefined from then on. Added in 4.0.0-beta.24.
 */
export class MatchedProcess {
  readonly #pid: number;
  #held: object | undefined;

  static {
    heldBy = (process) => process.#held;
  }

  /** @internal The package creates these. */
  constructor(pid: number, held: object) {
    this.#pid = pid;
    this.#held = held;
  }

  get pid(): number | undefined {
    return this.#held === undefined ? undefined : this.#pid;
  }

  close(): void {
    const held = this.#held;
    this.#held = undefined;
    if (held !== undefined) {
      loadNative().closeMatched(held);
    }
  }
}

/**
 * What the native send and tree take: a MatchedProcess's held handle, which the addon duplicates for the call (so a
 * close() while it runs changes nothing), or else the PID.
 */
function nativeTarget(target: KillTarget, pid: number): number | object {
  return (target instanceof MatchedProcess ? heldBy(target) : undefined) ?? pid;
}

function searchText(
  match: ProcessMatch,
  key: 'name' | 'path' | 'directory' | 'commandLine' | 'envName' | 'envValue',
): string | null {
  const value = match[key];
  if (value === undefined) {
    return null;
  }
  if (typeof value !== 'string' || value.includes('\0')) {
    throw argError('ERR_INVALID_ARG_TYPE', `The match.${key} option must be a string with no NUL`);
  }
  return value;
}

interface Search {
  listed: KillTreeListStatus;
  found: MatchedProcess[];
  unopened: number;
}

interface CheckedMatch {
  texts: (string | null)[];
  port: number;
  /** WK_MATCH_ALL and WK_MATCH_ALLOW_* as asked; find adds WK_MATCH_ALL. */
  flags: number;
}

function checkMatch(match: ProcessMatch, name: string): CheckedMatch {
  if (typeof match !== 'object' || (match as unknown) === null) {
    throw argError('ERR_INVALID_ARG_TYPE', 'The match must be an object');
  }
  const port = match.port ?? 0;
  if (!Number.isInteger(port) || port < 0 || port > 65535) {
    throw argError(
      'ERR_OUT_OF_RANGE',
      `The match.port option must be an integer from 0 to 65535 (0: any). Received ${port}`,
    );
  }
  for (const key of ['all', 'allowUnknownAncestors', 'allowCritical'] as const) {
    if (match[key] !== undefined && typeof match[key] !== 'boolean') {
      throw argError('ERR_INVALID_ARG_TYPE', `The match.${key} option must be a boolean`);
    }
  }
  const texts = (['name', 'path', 'directory', 'commandLine', 'envName', 'envValue'] as const).map((key) =>
    searchText(match, key),
  );
  if (!isWindows) {
    throw notOnThisPlatform(`${name} is supported on Windows only`, 0);
  }
  const flags =
    (match.all === true ? 2 : 0) |
    (match.allowUnknownAncestors === true ? 1 : 0) |
    (match.allowCritical === true ? 4 : 0);
  return { texts, port, flags };
}

function search(match: ProcessMatch): Search {
  const { texts, port, flags } = checkMatch(match, 'find');
  const r = loadNative().find(
    texts[0] ?? null,
    texts[1] ?? null,
    texts[2] ?? null,
    texts[3] ?? null,
    texts[4] ?? null,
    texts[5] ?? null,
    port,
    flags | 2,
  );
  return {
    listed: treeStatus(statusName(r.status)),
    found: r.processes.map((p) => new MatchedProcess(p.pid, p.held)),
    unopened: r.unopened,
  };
}

function searchError(listed: KillTreeListStatus, result?: KillTreeResult, matches = 0): WindowsKillError {
  const why = result === undefined || result.win32Error === 0 ? '' : ` (win32 error ${result.win32Error})`;
  const texts: Partial<Record<KillTreeListStatus, string>> = {
    'protected-match':
      'a process that matches is this process, one that started it, PID 0 or 4, or a critical system process, ' +
      `or Windows can't say whether it is critical${why}; allowCritical takes the last two`,
    'ancestors-unknown':
      "can't tell who started this process (an MSYS2 or Cygwin program above it has a parent that has exited), " +
      'so a match could be one of them; allowUnknownAncestors searches all the same',
    'invalid-argument':
      'give at least one of name, path, directory, commandLine, envName and port, none of them empty; ' +
      "envValue only with envName, which can't contain =",
    system: "can't look for the processes (a search by envName needs a 64-bit Node.js on 64-bit Windows)",
    'no-such-process': 'no process matches',
    permission: `${result?.unopened ?? 0} matching process(es) can't be opened by this process`,
    'several-matches': `${matches} processes match; match.all signals all of them`,
  };
  const code = (listed === 'ok' ? undefined : errorCodes[listed]) ?? 'ERR_WINDOWS_KILL_SYSTEM';
  const text = texts[listed] ?? "can't look for the processes";
  return new WindowsKillError(code, `kill ${code}: ${text}; nothing sent`, undefined, result);
}

/**
 * The processes that match, held (see MatchedProcess). No match is []. Throws a WindowsKillError with
 * ERR_WINDOWS_KILL_PROTECTED_MATCH when this process, one that started it, or PID 0 or 4 matches (a search by
 * commandLine or envName skips them instead) or, without allowCritical, a critical system process, and ERR_WINDOWS_KILL_ANCESTORS_UNKNOWN when who started this process can't be told
 * (Git Bash), unless allowUnknownAncestors. Processes this account can't open are left out. Windows only: throws
 * ENOTSUP elsewhere. Added in 4.0.0-beta.24.
 */
export function find(match: ProcessMatch): MatchedProcess[] {
  const { listed, found } = search(match);
  if (listed !== 'ok') {
    throw searchError(listed);
  }
  return found;
}

/** killMatching's request: the match checked, and kill()'s options for a send with no PID. */
function matchingRequest(
  match: ProcessMatch,
  signal: KillSignal,
  options: KillOptions | undefined,
  sync: boolean,
  name: string,
): { request: Request; wkSignal: number; m: CheckedMatch } {
  const m = checkMatch(match, name);
  const request = prepare(4, signal, options, false, sync); // 4 only passes the PID checks: no PID is given
  request.pid = 0;
  if (request.exists) {
    throw argError('ERR_INVALID_ARG_VALUE', `${name} does not take signal 0: find says which processes are there`);
  }
  if (request.unsupported || request.wkSignal === undefined) {
    throw argError('ERR_INVALID_ARG_VALUE', `signal ${String(request.signal)} is not supported on Windows`);
  }
  return { request, wkSignal: request.wkSignal, m };
}

function finishMatching(name: string, result: KillTreeResult, reject: boolean): KillTreeResult {
  logTree(name, result);
  if (!reject || result.ok) {
    return result;
  }
  if (result.listStatus !== 'ok') {
    throw searchError(result.listStatus, result, result.processes.length);
  }
  return throwMatching(result);
}

function throwMatching(result: KillTreeResult): never {
  const failed = result.processes.find((p) => !p.ok && p.status !== 'no-such-process');
  if (failed !== undefined) {
    const code = errorCodes[failed.status] ?? 'ERR_WINDOWS_KILL_SYSTEM';
    throw new WindowsKillError(code, `kill ${code}: ${describe(failed)}`, failed.pid, result);
  }
  if (result.unopened !== 0) {
    throw new WindowsKillError(
      'EPERM',
      `kill EPERM: ${result.unopened} matching process(es) can't be opened by this process and were not signaled`,
      undefined,
      result,
    );
  }
  throw new WindowsKillError(
    'ETIMEDOUT',
    'kill ETIMEDOUT: matching processes are still running after the wait',
    undefined,
    result,
  );
}

/**
 * Sends a signal to the processes find finds, each as kill() does, through the handle the search holds (the library's
 * wk_send_matching; wait and forceAfter have one deadline for them all). Several matches are refused unless match.all,
 * as the command line's --all: listStatus 'several-matches', nothing sent, and an entry per match says which. No match
 * is 'no-such-process' ('permission' if some couldn't be opened). Rejects with a WindowsKillError, with the
 * KillTreeResult as `result`, when nothing was sent or a process wasn't signaled; with options.reject false it
 * resolves the KillTreeResult either way. pid is 0. Windows only. Added in 4.0.0-beta.24.
 */
export async function killMatching(
  match: ProcessMatch,
  signal: KillSignal = 'SIGTERM',
  options?: KillOptions,
): Promise<KillTreeResult> {
  const reject = rejects(options);
  const { request, wkSignal, m } = matchingRequest(match, signal, options, false, 'killMatching');
  const t = await cancelable(
    loadNative().sendMatching(
      m.texts[0] ?? null,
      m.texts[1] ?? null,
      m.texts[2] ?? null,
      m.texts[3] ?? null,
      m.texts[4] ?? null,
      m.texts[5] ?? null,
      m.port,
      m.flags,
      wkSignal,
      request.methods,
      request.flags,
      request.closeEndMs,
      request.waitMs,
      request.forceAfterMs,
      true,
      request.cancelSignal?.aborted === true,
      collects(request.flags),
    ),
    request.cancelSignal,
    (outcome) => fromNativeTree(request, outcome),
  );
  return finishMatching('killMatching', fromNativeTree(request, t), reject);
}

/** killMatching(), blocking. */
export function killMatchingSync(
  match: ProcessMatch,
  signal: KillSignal = 'SIGTERM',
  options?: KillSyncOptions,
): KillTreeResult {
  const reject = rejects(options);
  const { request, wkSignal, m } = matchingRequest(match, signal, options, true, 'killMatchingSync');
  const t = traced(
    loadNative().sendMatching(
      m.texts[0] ?? null,
      m.texts[1] ?? null,
      m.texts[2] ?? null,
      m.texts[3] ?? null,
      m.texts[4] ?? null,
      m.texts[5] ?? null,
      m.port,
      m.flags,
      wkSignal,
      request.methods,
      request.flags,
      request.closeEndMs,
      request.waitMs,
      request.forceAfterMs,
      false,
      undefined,
      collects(request.flags),
    ),
  );
  return finishMatching('killMatchingSync', fromNativeTree(request, t), reject);
}

// ---- Windows services ----------------------------------------------------------------------------

export interface StopServiceOptions {
  /** Wait up to this many milliseconds for the service to stop. With forceAfter, it defaults to forceAfter + 5000. */
  wait?: number | undefined;
  /**
   * End the service's process if it hasn't stopped this many milliseconds after the stop, through a handle held
   * from before it. Only for a service with a process of its own: one that shares its process (svchost) is
   * refused with EINVAL, and nothing is sent. After a stop it didn't answer, only if it reports that it is stopping.
   */
  forceAfter?: number | undefined;
  /** forceAfter ends the process with exit code 0xC000013A (STATUS_CONTROL_C_EXIT) instead of 1. */
  ctrlCExitCode?: boolean | undefined;
  /**
   * Promise form only: aborting it ends the wait, and the call rejects with an AbortError. At once, but for a service
   * that doesn't answer the stop: only when Windows gives up on it (30 seconds, on some machines minutes).
   */
  cancelSignal?: AbortSignal | undefined;
  /** Write what was done to stderr, or give it to setTrace's function. */
  trace?: boolean | undefined;
  /** false: resolve the result even when the stop failed, instead of rejecting; check result.ok. Default true. */
  reject?: boolean | undefined;
}

interface StopServiceResultCommon {
  service: string;
  /** The service's process, 0 if it couldn't be read. */
  pid: number;
  /**
   * 'service' once the stop was asked for, also when the call then failed; null: nothing was asked. Only for results:
   * it is no KillMethod, and methods refuses it (added in 4.0.0-beta.22).
   */
  method: 'service' | null;
  win32Error: number;
  /** With wait: whether the service reached the stopped state in time; undefined without wait. */
  exited: boolean | undefined;
  /** With forceAfter: it hadn't stopped by then, and its process was ended. */
  forced: boolean;
}

/**
 * The outcome of a stopService. ok: the stop was asked for (the service decides how to stop, so it may still be
 * running); it narrows status.
 */
export type StopServiceResult =
  | (StopServiceResultCommon & { ok: true; status: 'ok' | 'requested' })
  | (StopServiceResultCommon & {
      ok: false;
      /** 'no-such-process' for a service that doesn't exist or isn't running. */
      status: Exclude<KillStatus, 'ok' | 'requested'>;
    });

interface ServiceRequest {
  name: string;
  flags: number;
  waitMs: number;
  forceAfterMs: number;
  cancelSignal: AbortSignal | undefined;
}

function prepareService(name: unknown, rawOptions: unknown, sync: boolean): ServiceRequest {
  if (typeof name !== 'string') {
    throw argError('ERR_INVALID_ARG_TYPE', 'The "name" argument must be a non-empty string');
  }
  if (name === '') {
    throw argError('ERR_INVALID_ARG_VALUE', 'The "name" argument must be a non-empty string');
  }
  if (name.includes('\0')) {
    throw argError('ERR_INVALID_ARG_VALUE', 'The "name" argument must not contain NUL'); // C would read only up to it
  }
  const options = checkOptions(rawOptions) as StopServiceOptions;
  const forceAfter = options.forceAfter === undefined ? -1 : checkMs('forceAfter', options.forceAfter, 0, maxWait);
  let wait = options.wait === undefined ? -1 : checkMs('wait', options.wait, 0, maxWait);
  if (forceAfter >= 0) {
    if (wait < 0) {
      wait = Math.min(forceAfter + 5000, maxWait);
    } else if (wait < forceAfter) {
      throw argError('ERR_INVALID_ARG_VALUE', 'The "wait" option must be at least forceAfter');
    }
  }
  const flags =
    (checkBool('trace', options.trace) || debug.enabled ? flagTrace : 0) |
    (checkBool('ctrlCExitCode', options.ctrlCExitCode) ? flagCtrlCExitCode : 0);
  const cancelSignal = checkCancelSignal(options.cancelSignal, sync);
  if (!isWindows) {
    throw new WindowsKillError('ENOTSUP', `stopService ENOTSUP: Windows services on ${process.platform}`);
  }
  return { name, flags, waitMs: wait, forceAfterMs: forceAfter, cancelSignal };
}

function serviceResult(request: ServiceRequest, o: NativeOutcome, reject: boolean): StopServiceResult {
  const status = statusName(o.status);
  const ok = status === 'ok' || status === 'requested';
  const result = {
    ok,
    service: request.name,
    pid: o.pid,
    method: o.method === methodService ? 'service' : null,
    status,
    win32Error: o.win32Error,
    exited: o.exited < 0 ? undefined : o.exited === 1,
    forced: o.forced,
  } as StopServiceResult;
  if (reject && !ok) {
    const code = errorCodes[status] ?? 'ERR_WINDOWS_KILL_SYSTEM';
    throw new WindowsKillError(
      code,
      `stopService ${code}: service ${request.name}: ${status} (win32 error ${o.win32Error})`,
      o.pid,
      result,
    );
  }
  if (reject && result.exited === false) {
    throw new WindowsKillError(
      'ETIMEDOUT',
      `stopService ETIMEDOUT: service ${request.name} has not stopped`,
      o.pid,
      result,
    );
  }
  return result;
}

/**
 * Stops a Windows service through the Service Control Manager, as `sc stop` does. `name` is its service name, as
 * `sc query` shows. With wait, waits for the service to stop (a service that shares its process stops without the
 * process exiting); with forceAfter, ends its process if it hasn't stopped by then. Usually needs administrator
 * rights. Rejects with a WindowsKillError on failure (ESRCH: no such service, or not running; ETIMEDOUT: still
 * running after the wait) unless options.reject is false. Windows only (added in 4.0.0-beta.15).
 */
export async function stopService(name: string, options?: StopServiceOptions): Promise<StopServiceResult> {
  const reject = rejects(options);
  const request = prepareService(name, options, false);
  throwIfAborted(request.cancelSignal);
  const outcome = await cancelable(
    loadNative().stopService(
      request.name,
      request.flags,
      request.waitMs,
      request.forceAfterMs,
      true,
      collects(request.flags),
    ),
    request.cancelSignal,
    (o) => serviceResult(request, o, false),
  );
  return serviceResult(request, outcome, reject);
}

/** stopService(), blocking. */
export function stopServiceSync(name: string, options?: Omit<StopServiceOptions, 'cancelSignal'>): StopServiceResult {
  const reject = rejects(options);
  const request = prepareService(name, options, true);
  const outcome = traced(
    loadNative().stopService(
      request.name,
      request.flags,
      request.waitMs,
      request.forceAfterMs,
      false,
      collects(request.flags),
    ),
  );
  return serviceResult(request, outcome, reject);
}
