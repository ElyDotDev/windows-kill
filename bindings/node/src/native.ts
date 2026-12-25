// Loads the prebuilt addon for this architecture, on first use (importing the package does nothing).
import { existsSync } from 'node:fs';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { version } from './version.js';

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
}

/** A Promise form's promise: cancel() ends its wait at once, and nothing is forced after it. */
export type Cancelable<T> = Promise<T> & { cancel(): void };

export interface NativeTree {
  /** Of opening the process and listing its descendants. */
  status: number;
  win32Error: number;
  unopened: number;
  entries: NativeOutcome[];
}

export interface Native {
  send(
    pid: number,
    signal: number,
    methods: number,
    flags: number,
    closeEndMs: number,
    waitMs: number,
    forceAfterMs: number,
    async: false,
  ): NativeOutcome;
  send(
    pid: number,
    signal: number,
    methods: number,
    flags: number,
    closeEndMs: number,
    waitMs: number,
    forceAfterMs: number,
    async: true,
    /** Cancelled from the start: the library checks the arguments, and sends nothing. */
    cancelled: boolean,
  ): Cancelable<NativeOutcome>;
  tree(
    pid: number,
    signal: number,
    methods: number,
    flags: number,
    treeFlags: number,
    waitMs: number,
    forceAfterMs: number,
    async: false,
  ): NativeTree;
  tree(
    pid: number,
    signal: number,
    methods: number,
    flags: number,
    treeFlags: number,
    waitMs: number,
    forceAfterMs: number,
    async: true,
    cancelled: boolean,
  ): Cancelable<NativeTree>;
  stopService(name: string, flags: number, waitMs: number, forceAfterMs: number, async: false): NativeOutcome;
  stopService(
    name: string,
    flags: number,
    waitMs: number,
    forceAfterMs: number,
    async: true,
  ): Cancelable<NativeOutcome>;
  /** wk_process_exists: signal 0. Nothing is sent. */
  exists(pid: number): NativeOutcome;
  version(): string;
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

/** The addon, from prebuilds/win32-<arch>/ next to dist/. Windows only. */
export function loadNative(): Native {
  if (loaded !== undefined) {
    return loaded;
  }
  let file = fileURLToPath(new URL(`../prebuilds/win32-${process.arch}/windows_kill.node`, import.meta.url));
  // Electron loads an addon that is inside an .asar from a copy in the user's temp folder. The library would run its
  // helpers from there, and any program of the user can put files there. So load the unpacked file by its own path.
  if (!onDisk(file)) {
    const inside = file;
    file = file.replace(/^(.*\.asar)(?=[\\/])/i, '$1.unpacked');
    if (!onDisk(file)) {
      throw existsSync(inside)
        ? Object.assign(
            new Error(
              `windows-kill can't run from inside an .asar archive (looked for ${file}). Unpack its prebuilds folder: ` +
                '"asarUnpack": ["**/node_modules/windows-kill/prebuilds/**"] in electron-builder, or ' +
                "asar: { unpack: '**/node_modules/windows-kill/prebuilds/**' } in Electron Packager and Forge.",
            ),
            { code: 'ERR_WINDOWS_KILL_ADDON_IN_ASAR' },
          )
        : Object.assign(
            new Error(
              `windows-kill has no prebuilt addon for win32-${process.arch} (looked for ${inside}). ` +
                'The package supports x64, ia32 and arm64.',
            ),
            { code: 'ERR_WINDOWS_KILL_NO_ADDON' },
          );
    }
  }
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
