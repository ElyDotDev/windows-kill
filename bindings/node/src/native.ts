// Loads the prebuilt addon for this architecture, on first use (importing the package does nothing).
import { existsSync } from 'node:fs';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { version } from './version.js';

/** One line of the library's trace (wk_trace_event), as a collecting call returns it. */
export interface NativeTraceLine {
  pid: number;
  signal: number;
  method: number;
  outcome: number;
  win32Error: number;
  notes: number;
  text: string;
}

/** One process's outcome, as the addon reports it. */
export interface NativeOutcome {
  pid: number;
  skipped: boolean;
  status: number;
  method: number;
  win32Error: number;
  reason: number;
  notes: number;
  /** -1: not waited for; 0: still running after the wait; 1: exited. */
  exited: number;
  /** Sent SIGKILL after forceAfterMs, successfully. */
  forced: boolean;
  /** A collecting call's trace lines, if any. */
  trace?: NativeTraceLine[];
}

/** A Promise form's promise: cancel() ends its wait at once, and nothing is forced after it. */
export type Cancelable<T> = Promise<T> & { cancel(): void };

export interface NativeTree {
  /** Of opening the process and listing its descendants. */
  status: number;
  win32Error: number;
  unopened: number;
  /** wk_tree_result.ok: the library's rule for a tree's or a matching call's overall ok. */
  ok: boolean;
  entries: NativeOutcome[];
  /** A collecting call's trace lines, if any. */
  trace?: NativeTraceLine[];
}

/** One method's check in a NativeExplanation (wk_method_check). */
export interface NativeCheck {
  check: number;
  reason: number;
  win32Error: number;
}

/** wk_explanation, as the addon reports it. */
export interface NativeExplanation {
  status: number;
  method: number;
  win32Error: number;
  reason: number;
  notes: number;
  machine: number;
  subsystem: number;
  /** 1: yes; 0: no; -1: unknown. */
  ignoresCtrlC: number;
  /** -1: not checked. */
  othersOnConsole: number;
  kernel32: NativeCheck;
  helper: NativeCheck;
  window: NativeCheck;
  terminate: NativeCheck;
}

/** wk_open_matching's outcome: each process held by `held`, which closeMatched (or the GC) closes. */
export interface NativeMatches {
  status: number;
  unopened: number;
  processes: { pid: number; held: object }[];
}

export interface Native {
  send(
    /** A PID, or a NativeMatches process's held, sent through its handle (wk_send_wait_handle). */
    pid: number | object,
    signal: number,
    methods: number,
    flags: number,
    closeEndMs: number,
    waitMs: number,
    forceAfterMs: number,
    async: false,
    cancelled?: undefined,
    /** The trace's lines into the result (needs enableTrace), not stderr. */
    collect?: boolean,
  ): NativeOutcome;
  send(
    /** A PID, or a NativeMatches process's held, sent through its handle (wk_send_wait_handle). */
    pid: number | object,
    signal: number,
    methods: number,
    flags: number,
    closeEndMs: number,
    waitMs: number,
    forceAfterMs: number,
    async: true,
    /** Cancelled from the start: the library checks the arguments, and sends nothing. */
    cancelled: boolean,
    collect?: boolean,
  ): Cancelable<NativeOutcome>;
  tree(
    /** A PID, or a NativeMatches process's held, the root given by its handle (wk_send_tree_handle). */
    pid: number | object,
    signal: number,
    methods: number,
    flags: number,
    treeFlags: number,
    waitMs: number,
    forceAfterMs: number,
    async: false,
    cancelled?: undefined,
    collect?: boolean,
  ): NativeTree;
  tree(
    /** A PID, or a NativeMatches process's held, the root given by its handle (wk_send_tree_handle). */
    pid: number | object,
    signal: number,
    methods: number,
    flags: number,
    treeFlags: number,
    waitMs: number,
    forceAfterMs: number,
    async: true,
    cancelled: boolean,
    collect?: boolean,
  ): Cancelable<NativeTree>;
  stopService(
    name: string,
    flags: number,
    waitMs: number,
    forceAfterMs: number,
    async: false,
    collect?: boolean,
  ): NativeOutcome;
  stopService(
    name: string,
    flags: number,
    waitMs: number,
    forceAfterMs: number,
    async: true,
    collect?: boolean,
  ): Cancelable<NativeOutcome>;
  /** wk_set_trace, once for the process: a collecting call's lines come back in its result, the others' go to stderr. */
  enableTrace(): void;
  /** wk_set_helper_timeout, for the whole process: its status. */
  setHelperTimeout(ms: number): number;
  /** wk_process_exists: signal 0. Nothing is sent. */
  exists(pid: number): NativeOutcome;
  /** wk_explain: what a send would do. Nothing is sent. */
  explain(pid: number, signal: number, methods: number, flags: number, closeEndMs: number): NativeExplanation;
  /** wk_open_matching: the texts null for "any". */
  find(
    name: string | null,
    path: string | null,
    directory: string | null,
    commandLine: string | null,
    envName: string | null,
    envValue: string | null,
    port: number,
    flags: number,
  ): NativeMatches;
  closeMatched(held: object): void;
  /** wk_send_matching: the texts null for "any"; matchFlags WK_MATCH_*. */
  sendMatching(
    name: string | null,
    path: string | null,
    directory: string | null,
    commandLine: string | null,
    envName: string | null,
    envValue: string | null,
    port: number,
    matchFlags: number,
    signal: number,
    methods: number,
    flags: number,
    closeEndMs: number,
    waitMs: number,
    forceAfterMs: number,
    async: false,
    cancelled?: undefined,
    collect?: boolean,
  ): NativeTree;
  sendMatching(
    name: string | null,
    path: string | null,
    directory: string | null,
    commandLine: string | null,
    envName: string | null,
    envValue: string | null,
    port: number,
    matchFlags: number,
    signal: number,
    methods: number,
    flags: number,
    closeEndMs: number,
    waitMs: number,
    forceAfterMs: number,
    async: true,
    cancelled: boolean,
    collect?: boolean,
  ): Cancelable<NativeTree>;
  version(): string;
  /** wk_reason_string: the library's words for a wk_reason. */
  reasonString(reason: number): string;
  /** wk_status_name: a wk_status's kebab-case name, or null for one the library doesn't know. */
  statusName(status: number): string | null;
  /** wk_reason_name: a wk_reason's kebab-case name, or null for none (0) and one the library doesn't know. */
  reasonName(reason: number): string | null;
  /** The command line (addon/cli.cpp) with these arguments, after the program's name; returns its exit code. */
  cli(args: string[]): number;
}

let loaded: Native | undefined;

/** existsSync without Electron's: there, node:fs finds the files inside an .asar archive too, unless noAsar is set. */
function onDisk(file: string): boolean {
  const electron = process as typeof process & { noAsar?: boolean | undefined };
  const { noAsar } = electron;
  electron.noAsar = true;
  const found = existsSync(file);
  electron.noAsar = noAsar;
  return found;
}

/**
 * The addon file to load, for the one next to dist/: itself, or its unpacked copy if that is inside an Electron .asar.
 * Electron loads an addon that is inside an .asar from a copy in the user's temp folder. The library would run its
 * helpers from there, and any program of the user can put files there. So the unpacked file is loaded by its own path.
 */
export function addonFile(file: string): string {
  if (onDisk(file)) {
    return file;
  }
  const unpacked = file.replace(/^(.*\.asar)(?=[\\/])/i, '$1.unpacked');
  if (onDisk(unpacked)) {
    return unpacked;
  }
  if (existsSync(file)) {
    throw Object.assign(
      new Error(
        `windows-kill can't run from inside an .asar archive (looked for ${unpacked}). Unpack its prebuilds folder: ` +
          '"asarUnpack": ["**/node_modules/windows-kill/prebuilds/**"] in electron-builder, or ' +
          "asar: { unpack: '**/node_modules/windows-kill/prebuilds/**' } in Electron Packager and Forge.",
      ),
      { code: 'ERR_WINDOWS_KILL_ADDON_IN_ASAR' },
    );
  }
  throw Object.assign(
    new Error(
      `windows-kill has no prebuilt addon for win32-${process.arch} (looked for ${file}). ` +
        'The package supports x64, ia32 and arm64.',
    ),
    { code: 'ERR_WINDOWS_KILL_NO_ADDON' },
  );
}

/** The addon, from prebuilds/win32-<arch>/ next to dist/. Windows only. */
export function loadNative(): Native {
  if (loaded !== undefined) {
    return loaded;
  }
  const file = addonFile(
    fileURLToPath(new URL(`../prebuilds/win32-${process.arch}/windows_kill.node`, import.meta.url)),
  );
  const native = createRequire(import.meta.url)(file) as Native;
  // The addon and this code ship together; a mismatch means a partly replaced install.
  const nativeVersion = native.version();
  if (nativeVersion !== version) {
    throw Object.assign(
      new Error(`windows-kill: the addon is version ${nativeVersion} but the package is ${version}; reinstall it.`),
      { code: 'ERR_WINDOWS_KILL_ADDON_VERSION' },
    );
  }
  loaded = native;
  return native;
}
