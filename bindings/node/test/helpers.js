import { spawn } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { WindowsKillError } from 'windows-kill';

// Coverage runs: each test file's process names itself, so an empty coverage-<pid>-*.json (the run fails on one,
// though every test passed) can be traced to its process, or shown to be a child's.
if (process.env.NODE_V8_COVERAGE) {
  console.log(`coverage process ${process.pid}: ${process.argv[1] ?? ''}`);
}

/**
 * The environment for a process a test signals or ends: without NODE_V8_COVERAGE, since one ended while writing its
 * coverage leaves an empty file, which fails `node --test` though every test passed. Processes that run the package
 * itself and exit on their own keep it, so their coverage counts.
 * Set to undefined, not deleted: spawn copies this process's NODE_V8_COVERAGE into an env without that key.
 * @param {NodeJS.ProcessEnv} [extra]
 * @returns {NodeJS.ProcessEnv}
 */
export function targetEnv(extra = {}) {
  return { ...process.env, ...extra, NODE_V8_COVERAGE: undefined };
}

export const childScript = fileURLToPath(new URL('./fixtures/node-child.js', import.meta.url));

/**
 * Lists processes a test started and is about to signal, for the mutation run's guard (mutation/guard.js): it lets
 * no signal through to any other. A child leaves the list when it exits, and the rest in cleanup(), at the end of the
 * test: a PID may then be another process's.
 * @param {readonly number[]} pids
 * @param {import('node:child_process').ChildProcess} [child]
 */
export function started(pids, child) {
  process.env.WK_STARTED_PIDS = `${process.env.WK_STARTED_PIDS ?? ''} ${pids.join(' ')} ${child?.pid ?? ''}`;
  child?.once('exit', () => {
    ended([Number(child.pid)]);
  });
}

/** @param {readonly number[]} pids */
function ended(pids) {
  process.env.WK_STARTED_PIDS = (process.env.WK_STARTED_PIDS ?? '')
    .split(' ')
    .filter((pid) => !pids.includes(Number(pid)))
    .join(' ');
}

export function scratch() {
  return mkdtempSync(join(tmpdir(), 'wk-node-test-'));
}

/**
 * The signals each process logged: lines "<pid> <signal>".
 * @param {string} log
 * @returns {string[]}
 */
export function logged(log) {
  return existsSync(log) ? readFileSync(log, 'utf8').split('\n').filter(Boolean) : [];
}

/**
 * Starts command and resolves { child, pids } once it printed `count` "ready <pid>" lines (deepest
 * process first, the started one last).
 * @param {string} command
 * @param {readonly string[]} args
 * @param {number} count
 * @param {import('node:child_process').SpawnOptions} [options]
 * @returns {Promise<{ child: import('node:child_process').ChildProcess, pids: number[] }>}
 */
export function startReady(command, args, count, options = {}) {
  const child = spawn(command, args, {
    stdio: ['ignore', 'pipe', 'inherit'],
    windowsHide: true,
    ...options,
    env: targetEnv(options.env),
  });
  return new Promise((resolve, reject) => {
    let text = '';
    const timer = setTimeout(() => {
      child.kill();
      reject(new Error(`not ready in time: ${text}`));
    }, 30000);
    child.on('error', (error) => {
      clearTimeout(timer);
      reject(error);
    });
    child.on('exit', (code) => {
      clearTimeout(timer);
      reject(new Error(`exited with ${code} before ready: ${text}`));
    });
    child.stdout.setEncoding('utf8');
    child.stdout.on('data', (chunk) => {
      text += chunk;
      const pids = text
        .split('\n')
        .filter((l) => l.startsWith('ready '))
        .map((l) => Number(l.slice(6)));
      if (pids.length >= count) {
        clearTimeout(timer);
        child.removeAllListeners('exit');
        started(pids, child);
        resolve({ child, pids });
      }
    });
  });
}

/**
 * Resolves once the child has exited (at once if it already has).
 * @param {import('node:child_process').ChildProcess} child
 * @returns {Promise<void>}
 */
export function exited(child) {
  if (child.exitCode !== null || child.signalCode !== null) return Promise.resolve();
  return new Promise((resolve) => {
    child.once('exit', () => {
      resolve();
    });
  });
}

/**
 * Ends whatever is left of a test's processes.
 * @param {readonly (number | undefined)[]} pids
 */
export function cleanup(pids) {
  for (const pid of pids) {
    try {
      process.kill(pid, 'SIGKILL');
    } catch {
      /* already gone */
    }
  }
  ended(pids);
}

/**
 * A PID no process has. Not that of a process that just exited: Windows may give it to a new process
 * at once, and the test would signal that one. Windows and Linux never hand out one this large.
 */
export const noSuchPid = 0x3ffffffc;

/**
 * Windows: starts node-child.js in a console of its own, through cmd's start, and resolves its PID once
 * it is ready. (Not with start /min: Microsoft Defender has been seen to refuse that command line.)
 * @param {string} signals
 * @param {string} log
 * @returns {Promise<number>}
 */
export async function startInOwnConsole(signals, log) {
  const ready = join(scratch(), 'ready.txt');
  const line = `/d /c start "" "${process.execPath}" "${childScript}" ${signals} 0 "${log}"`;
  const starter = spawn('cmd.exe', [line], {
    windowsVerbatimArguments: true,
    stdio: 'ignore',
    env: targetEnv({ WK_READY_FILE: ready }),
  });
  await new Promise((resolve) => starter.once('exit', resolve));
  const deadline = Date.now() + 30000;
  while (Date.now() < deadline) {
    const pid = logged(ready).map((l) => Number(l.slice(6)))[0];
    if (pid !== undefined) {
      started([pid]);
      return pid;
    }
    await new Promise((resolve) => setTimeout(resolve, 50));
  }
  throw new Error('the process in its own console did not get ready in time');
}

/**
 * The WindowsKillError a call rejects with. Fails the test if it resolves, or rejects with anything else.
 * @param {Promise<unknown>} promise
 * @returns {Promise<WindowsKillError>}
 */
export async function rejection(promise) {
  try {
    await promise;
  } catch (error) {
    if (error instanceof WindowsKillError) return error;
    throw error;
  }
  throw new Error('expected a WindowsKillError, and the call succeeded');
}
