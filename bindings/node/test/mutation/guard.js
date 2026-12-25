// Loaded first into every process of a mutation run (run.js), Workers included. A mutant can drop a check or change a
// PID, and the tests hand calls like kill(4, ...) to checks that must refuse them. So what Stryker doesn't change, the
// addon and process.kill, is guarded here: a call that could reach a process the tests didn't start throws instead.
import Module from 'node:module';
import { basename } from 'node:path';

const noSuchPid = 0x3ffffffc; // helpers.js: Windows and Linux never hand out one this large
const flagAllowConsoleWide = 0x10; // the signal goes to every process on the target's console

/** @param {unknown} pid */
function started(pid) {
  // helpers.js lists the running processes the tests started in WK_STARTED_PIDS; Workers and child processes inherit it.
  return typeof pid === 'number' && (process.env.WK_STARTED_PIDS ?? '').split(' ').includes(String(pid));
}

/** Nobody's PID. From 2 ** 31 on, the addon or Node could wrap it around to a real one. @param {unknown} pid */
function nobodys(pid) {
  return typeof pid === 'number' && Number.isInteger(pid) && pid >= noSuchPid && pid < 2 ** 31;
}

/** @param {string} what */
function refuse(what) {
  throw new Error(`mutation guard: ${what}`);
}

/** @param {unknown} pid @param {unknown} flags */
function check(pid, flags) {
  // The library refuses a PID with its low bits set, before it opens anything.
  const lowBits = typeof pid === 'number' && Number.isInteger(pid) && pid > 0 && pid % 4 !== 0;
  if (!lowBits && !nobodys(pid) && !started(pid)) refuse(`the tests started no process ${String(pid)}`);
  if (typeof flags !== 'number' || (flags & flagAllowConsoleWide) !== 0) refuse(`flags ${String(flags)}`);
}

/**
 * The command line's arguments (the windows-kill command, src/cli.ts): every PID as check() lets it through, and no
 * service or console-wide send. Anything else that isn't an option, the command line refuses.
 * @param {unknown} args
 */
function checkCli(args) {
  if (!Array.isArray(args)) refuse(`command line ${String(args)}`);
  for (const arg of /** @type {unknown[]} */ (args)) {
    if (typeof arg !== 'string') refuse(`argument ${String(arg)}`);
    // A NUL ends the argument for the command line, which would read the digits before it as the PID.
    else if (arg.includes('\0') || arg.startsWith('--service') || arg.startsWith('--allow-console-wide')) {
      refuse(`argument ${arg}`);
    } else if (/^[0-9]+$/.test(arg)) check(Number(arg), 0);
  }
}

/** @typedef {(...args: unknown[]) => unknown} Call */
/** @typedef {{ exports: Record<'send' | 'tree' | 'stopService' | 'cli', Call> }} AddonModule */
const { _extensions: extensions } =
  /** @type {{ _extensions: Record<'.node', (module: AddonModule, file: string) => void> }} */ (
    /** @type {unknown} */ (Module)
  );
const loadAddon = extensions['.node'];
extensions['.node'] = (module, file) => {
  loadAddon(module, file);
  if (basename(file) !== 'windows_kill.node') return;
  const addon = module.exports;
  module.exports = {
    ...addon,
    send: (pid, signal, methods, flags, ...rest) => {
      check(pid, flags);
      return addon.send(pid, signal, methods, flags, ...rest);
    },
    tree: (pid, signal, methods, flags, ...rest) => {
      check(pid, flags);
      return addon.tree(pid, signal, methods, flags, ...rest);
    },
    stopService: (name, ...rest) => {
      if (name !== 'wk-no-such-service-here') refuse(`service ${String(name)}`);
      return addon.stopService(name, ...rest);
    },
    cli: (args, ...rest) => {
      checkCli(args);
      return addon.cli(args, ...rest);
    },
  };
};

const nodeKill = process.kill.bind(process);
process.kill = function kill(pid, signal) {
  // Signal 0 sends nothing. No low bits here: Windows opens the process they are left out of.
  if (signal !== 0 && !nobodys(pid) && !started(pid)) {
    refuse(`the tests started no process ${pid}`);
  }
  return nodeKill(pid, signal);
};
