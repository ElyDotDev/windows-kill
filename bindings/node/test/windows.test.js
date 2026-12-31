// Windows: real signals to real processes, through the prebuilt addon for this Node's architecture.
import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { existsSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import * as wk from 'windows-kill';
import {
  childScript,
  cleanup,
  noSuchPid,
  exited,
  logged,
  scratch,
  rejection,
  startInOwnConsole,
  started,
  startReady,
  targetEnv,
} from './helpers.js';

const skip = process.platform !== 'win32';
const options = { skip, timeout: 120000 };

/**
 * One node-child.js with handlers for `signals`.
 * @param {import('node:test').TestContext} t
 * @param {string} [signals]
 */
async function startChild(t, signals = 'SIGINT') {
  const log = join(scratch(), 'log.txt');
  const { child, pids } = await startReady(process.execPath, [childScript, signals, '0', log], 1);
  t.after(() => {
    cleanup(pids);
  });
  return { child, pid: pids[0], log };
}

test('the library names every status and reason as the shared vectors do', { skip }, async () => {
  const vectors = /** @type {{ statuses: Record<string, string>, reasons: Record<string, string> }} */ (
    JSON.parse(readFileSync(new URL('../../../tests/vectors/result-names.json', import.meta.url), 'utf8'))
  );
  const { loadNative } = /** @type {typeof import('../dist/native.js')} */ (
    await import(new URL('native.js', import.meta.resolve('windows-kill')).href)
  );
  const native = loadNative();
  for (const [value, name] of Object.entries(vectors.statuses)) assert.equal(native.statusName(Number(value)), name);
  for (const [value, name] of Object.entries(vectors.reasons)) assert.equal(native.reasonName(Number(value)), name);
  assert.equal(native.reasonName(0), null);
  assert.equal(native.statusName(0xffff), null);
});

test('the addon and its helpers are in place', { skip }, () => {
  const dir = fileURLToPath(new URL(`../prebuilds/win32-${process.arch}/`, import.meta.url));
  /** @type {Partial<Record<string, string[]>>} */
  const helpers = {
    x64: ['wk-helper-x64.exe', 'wk-helper-x86.exe'],
    ia32: ['wk-helper-x86.exe'],
    arm64: ['wk-helper-arm64.exe'],
  };
  for (const file of ['windows_kill.node', ...(helpers[process.arch] ?? [])]) {
    assert.ok(existsSync(join(dir, file)), `${file} in ${dir}`);
  }
});

test('cleanup ends a process known only by its PID, and not one that got the PID later', options, async (t) => {
  const pid = await startInOwnConsole('SIGINT', join(scratch(), 'log.txt'));
  t.after(() => {
    cleanup([pid]);
  });
  const isRunning = () => wk.killSync(pid, 0, { reject: false }).ok;
  started([pid], undefined, Date.now() - 3600000); // told before this process started: not the one it was told of
  cleanup([pid]);
  await new Promise((resolve) => setTimeout(resolve, 500));
  assert.equal(isRunning(), true);
  started([pid]);
  cleanup([pid]);
  for (let i = 0; i < 100 && isRunning(); i++) await new Promise((resolve) => setTimeout(resolve, 50));
  assert.equal(isRunning(), false);
});

test('SIGINT reaches the target once', options, async (t) => {
  const { child, pid, log } = await startChild(t);
  const result = await wk.kill(child, 'SIGINT', { wait: 15000 });
  assert.equal(result.ok, true);
  assert.equal(result.status, 'ok');
  assert.equal(result.pid, pid);
  assert.equal(result.signal, 'SIGINT');
  assert.equal(result.method, 'kernel32');
  assert.equal(result.exited, true);
  await exited(child);
  assert.deepEqual(logged(log), [`${pid} SIGINT`]);
});

test('setTrace gets the trace on this thread, before the call returns or its promise settles', options, async (t) => {
  t.after(() => {
    wk.setTrace(null);
  });
  /** @type {import('windows-kill').TraceEvent[]} */
  const lines = [];
  wk.setTrace((e) => {
    lines.push(e);
    wk.exists(e.pid); // it runs after the native call, so it may call windows-kill
    throw new Error('dropped'); // and the next line still comes
  });
  const delivered = () => lines.filter((e) => e.outcome === 'delivered');
  for (const blocking of [true, false]) {
    lines.length = 0;
    const { child, pid } = await startChild(t);
    const result = blocking
      ? wk.killSync(pid, 'SIGINT', { trace: true })
      : await wk.kill(pid, 'SIGINT', { trace: true, wait: 15000 });
    assert.equal(delivered().length, 1, JSON.stringify(lines));
    assert.equal(delivered()[0].pid, pid);
    assert.equal(delivered()[0].method, result.method);
    assert.equal(delivered()[0].signal, 'SIGINT');
    assert.match(delivered()[0].text, /^\[windows-kill\] method=/);
    await exited(child);
  }
  lines.length = 0;
  const { child, pid } = await startChild(t);
  wk.killSync(pid, 'SIGINT'); // not traced
  assert.deepEqual(lines, []);
  await exited(child);
});

test("SIGBREAK, by Node's signal number, blocking", options, async (t) => {
  const { child, pid, log } = await startChild(t, 'SIGBREAK');
  const result = wk.killSync(pid, 21, { wait: 15000 });
  assert.equal(result.ok, true);
  assert.equal(result.exited, true);
  await exited(child);
  assert.deepEqual(logged(log), [`${pid} SIGBREAK`]);
});

test('the helper method, on a process with its own console', options, async (t) => {
  const log = join(scratch(), 'log.txt');
  const pid = await startInOwnConsole('SIGBREAK', log);
  t.after(() => {
    cleanup([pid]);
  });
  const result = await wk.kill(pid, 'SIGBREAK', { methods: ['helper'], wait: 15000 });
  assert.equal(result.method, 'helper');
  assert.equal(result.exited, true);
  assert.deepEqual(logged(log), [`${pid} SIGBREAK`]);
});

test('the helper method refuses a process on this console', options, async (t) => {
  const { pid, log } = await startChild(t);
  const result = await wk.kill(pid, 'SIGINT', { methods: ['helper'], reject: false });
  assert.equal(result.ok, false);
  assert.equal(result.status, 'method-unavailable');
  assert.equal(result.reason, 'shared-console');
  const error = await rejection(wk.kill(pid, 'SIGINT', { methods: ['helper'] }));
  assert.ok(error instanceof wk.WindowsKillError);
  assert.equal(error.code, 'ERR_WINDOWS_KILL_NO_METHOD');
  assert.equal(error.reason, 'shared-console');
  assert.match(error.message, /: the caller shares the target's console$/); // the library's wk_reason_string
  assert.deepEqual(logged(log), []);
});

test('SIGSHUTDOWN reaches a process through kernel32', options, async (t) => {
  // No listener for it: Windows' default handler ends the process.
  const { child, pids } = await startReady(
    process.execPath,
    ['-e', "console.log('ready ' + process.pid); setInterval(() => {}, 1000)"],
    1,
  );
  t.after(() => {
    cleanup(pids);
  });
  const exitCode = new Promise((resolve) => {
    child.on('exit', resolve);
  });
  const result = await wk.kill(child, 'SIGSHUTDOWN', { wait: 15000 });
  assert.equal(result.method, 'kernel32');
  assert.equal(result.exited, true);
  assert.equal(await exitCode, 0xc000013a);
});

test('SIGKILL terminates', options, async (t) => {
  const { child, pid } = await startChild(t);
  const result = await wk.kill(pid, 'SIGKILL', { wait: 15000 });
  assert.equal(result.method, 'terminate');
  assert.equal(result.exited, true);
  await exited(child);
  const { child: second, pid: secondPid } = await startChild(t);
  assert.equal(wk.killSync(secondPid, 9, { wait: 15000 }).exited, true, "Node's number for SIGKILL");
  await exited(second);
  const { child: third, pid: thirdPid } = await startChild(t);
  const thirdExit = new Promise((resolve) => {
    third.on('exit', resolve);
  });
  assert.equal(wk.killSync(thirdPid, 'SIGKILL', { wait: 15000, ctrlCExitCode: true }).exited, true);
  assert.equal(await thirdExit, 0xc000013a);
});

test('wait: ETIMEDOUT when the process stays', options, async (t) => {
  // A process that handles Ctrl+C by doing nothing.
  const {
    pids: [pid],
  } = await startReady(
    process.execPath,
    ['-e', "process.on('SIGINT', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid)"],
    1,
  );
  t.after(() => {
    cleanup([pid]);
  });
  const error = await rejection(wk.kill(pid, 'SIGINT', { wait: 500 }));
  assert.ok(error instanceof wk.WindowsKillError);
  assert.equal(error.code, 'ETIMEDOUT');
  assert.equal(error.result.ok, true);
  assert.equal(error.result.exited, false);
  const sent = await wk.kill(pid, 'SIGINT', { wait: 200, reject: false });
  assert.equal(sent.ok, true);
  assert.equal(sent.exited, false);
});

/**
 * A process that handles Ctrl+C by doing nothing.
 * @param {import('node:test').TestContext} t
 */
async function startStubborn(t) {
  const {
    child,
    pids: [pid],
  } = await startReady(
    process.execPath,
    [
      '-e',
      "process.on('SIGINT', () => console.log('got it')); setInterval(() => {}, 1000); console.log('ready ' + process.pid)",
    ],
    1,
  );
  t.after(() => {
    cleanup([pid]);
  });
  return { child, pid: /** @type {number} */ (pid) };
}

test('forceAfter: SIGKILL when the process stays', options, async (t) => {
  const { pid } = await startStubborn(t);
  const result = await wk.kill(pid, 'SIGINT', { forceAfter: 300 });
  assert.equal(result.ok, true);
  assert.equal(result.forced, true);
  assert.equal(result.exited, true);

  const { pid: second } = await startStubborn(t);
  const blocking = wk.killSync(second, 'SIGINT', { forceAfter: 300, wait: 10000 });
  assert.equal(blocking.forced, true);
  assert.equal(blocking.exited, true);

  // One that exits on the signal is not forced.
  const { child, pid: third } = await startChild(t);
  const exiting = await wk.kill(child, 'SIGINT', { forceAfter: 10000 });
  assert.equal(exiting.forced, false);
  assert.equal(exiting.exited, true);
  assert.equal(third, exiting.pid);

  // wait no longer than forceAfter: the forced process is still waited for.
  const { pid: tight } = await startStubborn(t);
  const exact = await wk.kill(tight, 'SIGINT', { forceAfter: 300, wait: 300 });
  assert.equal(exact.forced, true);
  assert.equal(exact.exited, true);

  const { pid: root } = await startStubborn(t);
  const tree = await wk.killTree(root, 'SIGINT', { forceAfter: 300, wait: 300 });
  assert.equal(tree.ok, true);
  assert.deepEqual(
    tree.processes.map((p) => [p.pid, p.forced, p.exited]),
    [[root, true, true]],
  );
});

// A process that outlives its wait (here a skipped cmd.exe that goes on to run ping for 5 s, past the wait) must not hold up
// forcing the others: the root is forced at forceAfter, not at the end of the wait.
test('killTree with forceAfter forces every process on time', options, async (t) => {
  const dir = scratch();
  const stubborn = join(dir, 'stubborn.js');
  writeFileSync(
    stubborn,
    "process.on('SIGINT', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid);\n",
  );
  const line = `/d /c ""${process.execPath}" "${stubborn}" & ping -n 6 127.0.0.1 >nul"`;
  const root = join(dir, 'root.js');
  writeFileSync(
    root,
    `const { spawn } = require('node:child_process');
process.on('SIGINT', () => {});
setInterval(() => {}, 1000);
spawn('cmd.exe', [${JSON.stringify(line)}], { windowsVerbatimArguments: true, stdio: ['ignore', 'inherit', 'inherit'] });
console.log('ready ' + process.pid);
`,
  );
  const { child, pids } = await startReady(process.execPath, [root], 2);
  t.after(() => {
    cleanup(pids); // the cmd.exe and its ping end by themselves, 5 s after the script
  });
  const rootExit = new Promise((resolve) => {
    child.once('exit', () => {
      resolve(Date.now());
    });
  });
  const started = Date.now();
  const result = await wk.killTree(child, 'SIGINT', { forceAfter: 300, wait: 4000, reject: false });
  const cmd = result.processes.find((p) => p.skipped);
  assert.ok(cmd !== undefined, 'the cmd.exe was skipped');
  assert.equal(cmd.forced, false);
  const rootEntry = result.processes.at(-1);
  assert.equal(rootEntry?.pid, child.pid);
  assert.equal(rootEntry?.forced, true);
  const exitedAfter = /** @type {number} */ (await rootExit) - started;
  assert.ok(exitedAfter < 2500, `the root ended ${exitedAfter} ms after the call`);
});

test('cancelSignal ends a wait at once', options, async (t) => {
  const { child, pid } = await startStubborn(t);
  // Aborts once the process has the signal: an abort before the send would send nothing.
  const abortOnceSignaled = () => {
    const controller = new AbortController();
    child.stdout?.on('data', (chunk) => {
      if (String(chunk).includes('got it')) controller.abort();
    });
    return controller.signal;
  };
  const started = Date.now();
  await assert.rejects(
    wk.kill(pid, 'SIGINT', { wait: 60000, forceAfter: 30000, cancelSignal: abortOnceSignaled() }),
    (/** @type {Error & { code: string, result: import('windows-kill').KillResult }} */ error) => {
      assert.deepEqual([error.name, error.code], ['AbortError', 'ABORT_ERR']);
      // The signal was sent: the error says so.
      assert.deepEqual([error.result.ok, error.result.exited, error.result.forced], [true, false, false]);
      return true;
    },
  );
  assert.ok(Date.now() - started < 10000, `took ${Date.now() - started} ms`);
  // Nothing was forced after the abort: the process is still running.
  assert.equal((await wk.kill(pid, 0)).ok, true);

  const treeStarted = Date.now();
  await assert.rejects(
    wk.killTree(pid, 'SIGINT', { wait: 60000, cancelSignal: abortOnceSignaled() }),
    (/** @type {Error & { result: import('windows-kill').KillTreeResult }} */ error) => {
      assert.equal(error.name, 'AbortError');
      assert.equal(error.result.listStatus, 'ok');
      assert.ok(error.result.processes.every((p) => p.ok && p.exited === false));
      return true;
    },
  );
  assert.ok(Date.now() - treeStarted < 10000, `took ${Date.now() - treeStarted} ms`);
});

test('ESRCH and signal 0', options, async () => {
  const gone = noSuchPid;
  await assert.rejects(wk.kill(gone, 'SIGINT'), { name: 'WindowsKillError', code: 'ESRCH' });
  assert.throws(() => wk.killSync(gone, 'SIGINT', { wait: 100 }), { code: 'ESRCH' });
  assert.equal((await wk.kill(gone, 'SIGBREAK', { reject: false })).status, 'no-such-process');
  await assert.rejects(wk.kill(gone, 0), { code: 'ESRCH' });
  const self = await wk.kill(process.pid, 0);
  assert.deepEqual([self.ok, self.method, self.signal], [true, null, 0], 'nothing sent: the library checked');
  // System: it exists, though an unelevated process can't open it.
  const system = wk.killSync(4, 0, { reject: false });
  assert.ok(system.status === 'ok' || (system.status === 'permission' && system.win32Error === 5), system.status);
  await assert.rejects(wk.kill(gone, 'SIGHUP'), { code: 'EINVAL', message: /not supported on Windows/ });
  assert.equal((await wk.kill(gone, 'SIGHUP', { reject: false })).status, 'invalid-argument');
  await assert.rejects(wk.killTree(gone, 'SIGHUP'), { code: 'EINVAL' });
});

test('killTree: deepest first, each process once', options, async (t) => {
  const log = join(scratch(), 'log.txt');
  const { child, pids } = await startReady(process.execPath, [childScript, 'SIGINT', '2', log], 3);
  t.after(() => {
    cleanup(pids);
  });
  const result = await wk.killTree(child, 'SIGINT', { wait: 15000 });
  assert.equal(result.ok, true);
  assert.equal(result.unopened, 0);
  assert.deepEqual(
    result.processes.map((p) => p.pid),
    pids,
  );
  assert.ok(result.processes.every((p) => p.ok && !p.skipped && p.exited === true));
  // Sent deepest first, but each process runs its handler in its own time: compare as a set.
  assert.deepEqual(logged(log).sort(), pids.map((pid) => `${pid} SIGINT`).sort());
});

test('killTree with descendantsOnly, blocking', options, async (t) => {
  const log = join(scratch(), 'log.txt');
  const { pids } = await startReady(process.execPath, [childScript, 'SIGINT', '1', log], 2);
  t.after(() => {
    cleanup(pids);
  });
  const result = wk.killTreeSync(pids[1], 'SIGINT', { descendantsOnly: true, wait: 15000 });
  assert.deepEqual(
    result.processes.map((p) => p.pid),
    [pids[0]],
  );
  assert.deepEqual(logged(log), [`${pids[0]} SIGINT`]);
  assert.doesNotThrow(() => process.kill(pids[1], 0), 'the root still runs');
});

test("killTree skips a batch file's cmd.exe", options, async (t) => {
  const dir = scratch();
  const log = join(dir, 'log.txt');
  const batch = join(dir, 'run.cmd');
  writeFileSync(batch, `@"${process.execPath}" "${childScript}" SIGINT 0 "${log}"\r\n@echo after\r\n`);
  const { child, pids } = await startReady('cmd.exe', ['/d', '/c', batch], 1);
  t.after(() => {
    cleanup([...pids, child.pid]);
  });
  const result = await wk.killTree(child, 'SIGINT', { wait: 15000 });
  assert.equal(result.ok, true);
  const [node, cmd] = result.processes;
  assert.equal(node.pid, pids[0]);
  assert.equal(node.skipped, false);
  assert.equal(cmd.pid, child.pid);
  assert.equal(cmd.skipped, true);
  assert.equal(cmd.exited, true, 'cmd.exe went on and ended, with no "Terminate batch job" question');
  assert.deepEqual(logged(log), [`${pids[0]} SIGINT`]);
});

/* A batch file whose node child has no SIGINT listener: Ctrl+C ends it with STATUS_CONTROL_C_EXIT, after which
   cmd.exe asks "Terminate batch job (Y/N)?". */
async function batchWithASleepingNode() {
  const batch = join(scratch(), 'sleep.cmd');
  const code = "console.log('ready ' + process.pid); setTimeout(() => {}, 30000)";
  writeFileSync(batch, `@"${process.execPath}" -e "${code}"\r\n@echo after\r\n`);
  // stdin a pipe left open: at the question cmd.exe reads it, and NUL's end of file would end the batch itself.
  return startReady('cmd.exe', ['/d', '/c', batch], 1, { stdio: ['pipe', 'pipe', 'inherit'] });
}

test('killTree ends a cmd.exe left at the batch prompt', options, async (t) => {
  const { child, pids } = await batchWithASleepingNode();
  t.after(() => {
    cleanup([...pids, child.pid]);
  });
  const exited = new Promise((resolve) => {
    child.removeAllListeners('exit');
    child.on('exit', resolve);
  });
  // Each step with its own limit, so a hang says where it is.
  /** @type {<T>(promise: Promise<T>, ms: number, what: string) => Promise<T>} */
  const within = (promise, ms, what) =>
    Promise.race([
      promise,
      new Promise((_, reject) => {
        setTimeout(() => {
          reject(new Error(`${what}: nothing after ${ms} ms`));
        }, ms).unref();
      }),
    ]);
  // A wait, for slow (emulated) runners: there the child can take longer than the 5 s watched without one.
  const result = await within(wk.killTree(child, 'SIGINT', { endBatchPrompt: true, wait: 30000 }), 60000, 'killTree');
  const cmd = result.processes[1];
  assert.equal(cmd.skipped, true, JSON.stringify(result));
  assert.equal(cmd.forced, true, JSON.stringify(result));
  assert.equal(cmd.exited, true, JSON.stringify(result)); // seen on the library's own handle
  // shortcut: x64 Node emulated on ARM64 sometimes never emits 'exit' for the native cmd.exe; the exit code is
  // checked there only when it does (the C and Python tests check it too).
  /** @type {NodeJS.Timeout | undefined} */
  let timer;
  /** @type {unknown} */
  const code = await Promise.race([
    exited,
    new Promise((resolve) => {
      timer = setTimeout(resolve, 15000);
    }),
  ]);
  clearTimeout(timer);
  if (code === undefined) {
    t.diagnostic("Node reported no 'exit' for cmd.exe within 15 s: its exit code is not checked on this runner");
  } else {
    assert.equal(code, 0xc000013a);
  }
});

test('killTree leaves a cmd.exe at the batch prompt by default', options, async (t) => {
  const { child, pids } = await batchWithASleepingNode();
  t.after(() => {
    cleanup([...pids, child.pid]);
  });
  const result = wk.killTreeSync(child, 'SIGINT');
  assert.equal(result.processes[1].forced, false);
  await new Promise((resolve) => setTimeout(resolve, 3000));
  assert.equal(child.exitCode, null, 'still at the prompt');
});

test('killTree: ESRCH for no process', options, async () => {
  const gone = noSuchPid;
  const error = await rejection(wk.killTree(gone, 'SIGINT'));
  assert.equal(error.code, 'ESRCH');
  const result = /** @type {import('windows-kill').KillTreeResult} */ (error.result);
  assert.equal(result.listStatus, 'no-such-process');
  assert.equal(result.processes.length, 0);
});

test('killTree with reject: false resolves a failed tree', options, async (t) => {
  const gone = noSuchPid;
  const missing = await wk.killTree(gone, 'SIGINT', { reject: false });
  assert.equal(missing.ok, false);
  assert.equal(missing.listStatus, 'no-such-process');
  assert.equal(wk.killTreeSync(gone, 'SIGINT', { reject: false }).listStatus, 'no-such-process');
  assert.equal((await wk.killTree(gone, 'SIGHUP', { reject: false })).listStatus, 'invalid-argument');
  // A tree that is signaled but still running after the wait: ok false, every process listed.
  const {
    pids: [pid],
  } = await startReady(
    process.execPath,
    ['-e', "process.on('SIGINT', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid)"],
    1,
  );
  t.after(() => {
    cleanup([pid]);
  });
  const stays = await wk.killTree(pid, 'SIGINT', { wait: 200, reject: false });
  assert.equal(stays.ok, false);
  assert.equal(stays.listStatus, 'ok');
  assert.deepEqual(
    stays.processes.map((p) => [p.pid, p.ok, p.exited]),
    [[pid, true, false]],
  );
  await assert.rejects(wk.killTree(pid, 'SIGINT', { wait: 200 }), { code: 'ETIMEDOUT' });
});

// A 64-bit caller reaches a 32-bit target through wk-helper-x86.exe. Needs a 32-bit node.exe, named by
// WK_TEST_NODE_X86.
test(
  'x64: a 32-bit target',
  { ...options, skip: skip || process.arch !== 'x64' || !process.env.WK_TEST_NODE_X86 },
  async (t) => {
    const log = join(scratch(), 'log.txt');
    const { child, pids } = await startReady(process.env.WK_TEST_NODE_X86, [childScript, 'SIGINT', '0', log], 1);
    t.after(() => {
      cleanup(pids);
    });
    const result = await wk.kill(child, 'SIGINT', { wait: 15000 });
    assert.equal(result.method, 'kernel32');
    assert.equal(result.exited, true);
    assert.deepEqual(logged(log), [`${pids[0]} SIGINT`]);
  },
);

// The Promise forms run on threads of their own: long waits don't hold libuv's pool (fs, dns, crypto).
test('long waits leave the thread pool free', options, async (t) => {
  const { readFile } = await import('node:fs/promises');
  const {
    pids: [pid],
  } = await startReady(
    process.execPath,
    ['-e', "process.on('SIGINT', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid)"],
    1,
  );
  t.after(() => {
    cleanup([pid]);
  });
  const waits = Array.from({ length: 8 }, () => wk.kill(pid, 'SIGINT', { wait: 3000, reject: false }));
  const started = Date.now();
  await readFile(childScript);
  assert.ok(Date.now() - started < 1500, `readFile took ${Date.now() - started} ms`);
  const results = await Promise.all(waits);
  assert.ok(results.every((r) => r.ok && r.exited === false));
});

// A Worker that ends while one of its calls is still waiting: the thread finishes after the Worker's
// environment is gone, and must neither crash this process nor touch what Node freed with it.
test('a Worker ending while a call waits', options, async (t) => {
  const { Worker } = await import('node:worker_threads');
  const {
    pids: [pid],
  } = await startReady(
    process.execPath,
    ['-e', "process.on('SIGINT', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid)"],
    1,
  );
  t.after(() => {
    cleanup([pid]);
  });
  const url = new URL('../dist/index.js', import.meta.url).href;
  for (let i = 0; i < 3; i++) {
    const worker = new Worker(
      `
      const { parentPort, workerData } = require('node:worker_threads');
      import(workerData.url).then((wk) => {
        wk.kill(workerData.pid, 'SIGINT', { wait: 1500, reject: false });
        wk.killTree(workerData.pid, 'SIGINT', { wait: 1500 }).catch(() => {});
        parentPort.postMessage('waiting');
      });
    `,
      { eval: true, workerData: { url, pid } },
    );
    await new Promise((resolve, reject) => {
      worker.once('message', resolve);
      worker.once('error', reject);
    });
    await worker.terminate();
  }
  await new Promise((resolve) => setTimeout(resolve, 2500)); // the threads finish their waits
  const after = await wk.kill(pid, 'SIGINT', { wait: 100, reject: false });
  assert.equal(after.ok, true);
  assert.equal(after.exited, false);
});

// The same, in a process where only the Worker loads the package: when the Worker ends, Node unloads
// the addons it loaded, while the call's thread is still waiting in the addon's code. The addon keeps
// itself loaded, so the thread returns into code that is still there (0xC0000005 otherwise).
test('a Worker that alone loaded the addon ends while a call waits', options, async (t) => {
  const {
    pids: [pid],
  } = await startReady(
    process.execPath,
    ['-e', "process.on('SIGINT', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid)"],
    1,
  );
  t.after(() => {
    cleanup([pid]);
  });
  const url = new URL('../dist/index.js', import.meta.url).href;
  const workerCode = `
    const { parentPort, workerData } = require('node:worker_threads');
    import(workerData.url).then((wk) => {
      wk.kill(workerData.pid, 'SIGINT', { wait: 1500, reject: false }).catch(() => {});
      parentPort.postMessage('waiting');
    });`;
  const main = `
    const { Worker } = require('node:worker_threads');
    const worker = new Worker(${JSON.stringify(workerCode)},
                              { eval: true, workerData: { url: ${JSON.stringify(url)}, pid: ${pid} } });
    worker.once('message', () => worker.terminate().then(() => setTimeout(() => {}, 2500)));`;
  // Without NODE_V8_COVERAGE: a process that unloads an addon under a waiting thread may leave its coverage file empty.
  const { status, stderr } = spawnSync(process.execPath, ['-e', main], {
    encoding: 'utf8',
    timeout: 60000,
    env: targetEnv(),
  });
  assert.equal(status, 0, `exit ${status} (0xC0000005 is 3221225477): ${stderr}`);
});

// Ending the Worker cancels its calls: a wait under way ends, and its forceAfter never comes.
test('a Worker ending cancels its calls', options, async (t) => {
  const { Worker } = await import('node:worker_threads');
  const {
    pids: [pid],
  } = await startReady(
    process.execPath,
    ['-e', "process.on('SIGINT', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid)"],
    1,
  );
  t.after(() => {
    cleanup([pid]);
  });
  const url = new URL('../dist/index.js', import.meta.url).href;
  const worker = new Worker(
    `
    const { parentPort, workerData } = require('node:worker_threads');
    import(workerData.url).then((wk) => {
      wk.kill(workerData.pid, 'SIGINT', { wait: 6000, forceAfter: 1500, reject: false }).catch(() => {});
      parentPort.postMessage('waiting');
    });
  `,
    { eval: true, workerData: { url, pid } },
  );
  await new Promise((resolve, reject) => {
    worker.once('message', resolve);
    worker.once('error', reject);
  });
  await worker.terminate();
  await new Promise((resolve) => setTimeout(resolve, 3000)); // past forceAfter
  const after = await wk.kill(pid, 0, { reject: false });
  assert.equal(after.ok, true, 'still running: the call was cancelled, not forced');
});

// OpenProcess ignores a PID's two low bits: 1233 would open 1232. Every path refuses such a PID, the
// ones that open the process themselves (wait, killTree) too, and the process with the PID's low bits
// cleared gets nothing.
test('a PID with its low bits set is refused, with wait and in killTree', options, async (t) => {
  const { pid, log } = await startChild(t);
  for (const alias of [pid + 1, pid + 2, pid + 3]) {
    await assert.rejects(wk.kill(alias, 'SIGINT'), { code: 'EINVAL' });
    await assert.rejects(wk.kill(alias, 0), { code: 'EINVAL', message: /not a PID Windows gives out/ });
    await assert.rejects(wk.kill(alias, 'SIGINT', { wait: 1000 }), { code: 'EINVAL' });
    assert.throws(() => wk.killSync(alias, 'SIGINT', { wait: 1000 }), { code: 'EINVAL' });
    await assert.rejects(wk.killTree(alias, 'SIGINT'), { code: 'EINVAL', message: /not a PID Windows gives out/ });
    assert.throws(() => wk.killTreeSync(alias, 'SIGINT', { wait: 1000 }), { code: 'EINVAL' });
  }
  assert.deepEqual(logged(log), []);
});

// The 0.3 interface (removed in 5.0.0, with this test). It replaces process.kill, so the test puts it back.
test('0.3 interface: the replaced process.kill', options, async (t) => {
  const saved = /** @type {PropertyDescriptor} */ (Object.getOwnPropertyDescriptor(process, 'kill'));
  t.after(() => {
    Object.defineProperty(process, 'kill', saved);
  });
  const { default: windowsKill } = await import('windows-kill');
  // oxlint-disable-next-line typescript/no-deprecated -- the 0.3 interface under test
  const legacyKill = windowsKill();
  assert.equal(legacyKill.name, 'legacyKill');
  assert.equal(process.kill.name, 'legacyKill');

  const { child, pid, log } = await startChild(t);
  assert.equal(process.kill(pid, 'SIGINT'), true);
  await exited(child);
  assert.deepEqual(logged(log), [`${pid} SIGINT`]);

  assert.throws(() => process.kill(noSuchPid, 'SIGINT'), { message: 'windows-kill ESRCH', code: 'ESRCH' });
  // Signal 0 is Node's own, as every signal but SIGINT and SIGBREAK.
  assert.throws(() => process.kill(noSuchPid, 0), { message: 'kill ESRCH', code: 'ESRCH', syscall: 'kill' });
});

test('a detached child ignores Ctrl+C, and the result says so', options, async (t) => {
  // detached: a new process group with no console of its own, which Windows starts with Ctrl+C off.
  // Node itself, so the child has the caller's architecture: an x64 Node emulated on ARM64 can't reach a
  // native ARM64 one (ping, say) without a console.
  const code = "console.log('ready ' + process.pid); setTimeout(() => {}, 30000)";
  const { child, pids } = await startReady(process.execPath, ['-e', code], 1, { detached: true, windowsHide: false });
  t.after(() => {
    cleanup(pids);
  });
  const result = wk.killSync(/** @type {number} */ (child.pid), 'SIGINT', { reject: false });
  assert.equal(result.status, 'ok', JSON.stringify(result));
  assert.equal(result.ctrlCIgnored, true, JSON.stringify(result));
});

test('explain says what a send would do, and sends nothing', options, async (t) => {
  const { child, pid, log } = await startChild(t);
  const e = wk.explain(child, 'SIGINT');
  assert.deepEqual(
    [e.ok, e.status, e.method, e.pid, e.signal],
    [true, 'ok', 'kernel32', pid, 'SIGINT'],
    JSON.stringify(e),
  );
  assert.equal(e.kernel32.check, 'passed');
  assert.equal(e.terminate.check, 'not-tried');
  assert.deepEqual([e.subsystem, e.othersOnConsole], [3, null]);
  assert.notEqual(e.machine, 0);
  const killing = wk.explain(pid, 'SIGKILL');
  assert.deepEqual([killing.method, killing.terminate.check], ['terminate', 'passed']);
  const gone = wk.explain(noSuchPid, 'SIGINT');
  assert.deepEqual([gone.ok, gone.status, gone.kernel32.check], [false, 'no-such-process', 'not-tried']);
  assert.equal(wk.explain(noSuchPid, 'SIGHUP').status, 'invalid-argument');
  await new Promise((resolve) => setTimeout(resolve, 500));
  assert.equal(child.exitCode, null);
  assert.deepEqual(logged(log), []);

  // A detached child ignores Ctrl+C: the explanation says so, and that SIGBREAK would go with the flag.
  const code = "console.log('ready ' + process.pid); setTimeout(() => {}, 30000)";
  const detached = await startReady(process.execPath, ['-e', code], 1, { detached: true, windowsHide: false });
  t.after(() => {
    cleanup(detached.pids);
  });
  const ignored = wk.explain(detached.pids[0], 'SIGINT', { breakIfCtrlCIgnored: true });
  assert.deepEqual(
    [ignored.ignoresCtrlC, ignored.ctrlCIgnored, ignored.sentBreak],
    [true, true, true],
    JSON.stringify(ignored),
  );
});

test('breakIfCtrlCIgnored sends SIGBREAK to a detached child, whose handler runs', options, async (t) => {
  // The child writes its ready file once the handler is in, and exits 42 from the handler: Windows' default
  // Ctrl+Break handling would end it with another code.
  const ready = join(scratch(), 'break.ready');
  const script =
    "process.on('SIGBREAK', () => process.exit(42)); require('fs').writeFileSync(process.argv[1], ''); setTimeout(() => {}, 30000)";
  const child = spawn(process.execPath, ['-e', script, ready], { detached: true, stdio: 'ignore', env: targetEnv() });
  started([], child);
  const exitCode = new Promise((resolve) => {
    child.on('exit', (code) => {
      resolve(code);
    });
  });
  t.after(() => {
    child.kill();
  });
  for (let i = 0; i < 100 && !existsSync(ready); ++i)
    await new Promise((resolve) => {
      setTimeout(resolve, 100);
    });
  assert.ok(existsSync(ready), 'the child never got ready');
  const result = wk.killSync(/** @type {number} */ (child.pid), 'SIGINT', {
    breakIfCtrlCIgnored: true,
    wait: 5000,
    reject: false,
  });
  assert.equal(result.ctrlCIgnored, true, JSON.stringify(result));
  assert.equal(result.sentBreak, true, JSON.stringify(result));
  assert.equal(result.exited, true, JSON.stringify(result));
  assert.equal(await exitCode, 42, 'the SIGBREAK handler ran');
});

test('wrong arguments with a cancelSignal already aborted', options, async () => {
  const cancelSignal = AbortSignal.abort();
  for (const call of [wk.kill, wk.killTree]) {
    await assert.rejects(call(noSuchPid + 1, 'SIGINT', { cancelSignal }), { code: 'EINVAL' });
    await assert.rejects(call(noSuchPid, 'SIGHUP', { cancelSignal }), { code: 'EINVAL' });
    await assert.rejects(call(noSuchPid, 'SIGINT', { cancelSignal, wait: 1000 }), { code: 'ABORT_ERR' });
  }
  await assert.rejects(wk.kill(noSuchPid + 1, 0, { cancelSignal }), { code: 'EINVAL' });
  await assert.rejects(wk.kill(noSuchPid, 0, { cancelSignal }), { code: 'ABORT_ERR' });
});

test('stopService of a missing service', options, async () => {
  await assert.rejects(wk.stopService('wk-no-such-service-here'), { code: 'ESRCH', win32Error: 1060 });
  const result = wk.stopServiceSync('wk-no-such-service-here', { reject: false });
  assert.equal(result.ok, false);
  assert.equal(result.status, 'no-such-process');
  assert.equal(result.method, null, 'nothing was asked');
  assert.equal(result.win32Error, 1060);
  assert.equal(result.exited, undefined, 'not waited for: undefined, as in kill');

  // Aborted while the call runs: before or after the library found no such service, whichever came first.
  const controller = new AbortController();
  const aborted = wk.stopService('wk-no-such-service-here', { cancelSignal: controller.signal });
  controller.abort();
  await assert.rejects(
    aborted,
    (/** @type {Error & { result?: import('windows-kill').StopServiceResult }} */ error) => {
      assert.equal(error.name, 'AbortError');
      assert.ok(error.result === undefined || error.result.status === 'no-such-process');
      return true;
    },
  );
});

test('find and killMatching reach only the processes started here', options, async (t) => {
  // A token only these processes' command lines hold: a search never names a common program such as node.exe.
  const token = `wk-match-${process.pid}-${Date.now()}`;
  const children = [0, 1].map(() => spawn(process.execPath, ['-e', 'setInterval(() => {}, 1000)', token]));
  t.after(() => {
    for (const child of children) child.kill();
  });
  await Promise.all(children.map((child) => new Promise((resolve) => child.once('spawn', resolve))));
  const ids = children.map((child) => child.pid).sort((a, b) => (a ?? 0) - (b ?? 0));
  const found = wk.find({ commandLine: token });
  assert.deepEqual(
    found.map((p) => p.pid).sort((a, b) => (a ?? 0) - (b ?? 0)),
    ids,
  );
  for (const p of found) p.close();
  assert.equal(found[0]?.pid, undefined);

  const refused = await rejection(wk.killMatching({ commandLine: token }, 'SIGKILL'));
  assert.equal(refused.code, 'ERR_WINDOWS_KILL_SEVERAL_MATCHES');
  const several = /** @type {wk.KillTreeResult} */ (refused.result);
  assert.equal(several.listStatus, 'several-matches');
  assert.deepEqual(
    several.processes.map((p) => p.pid).sort((a, b) => a - b),
    ids,
    'the entries say which match',
  );
  for (const id of ids) assert.ok(wk.exists(/** @type {number} */ (id)), 'nothing was sent');

  const result = await wk.killMatching({ commandLine: token, all: true }, 'SIGKILL', { wait: 10000 });
  assert.ok(result.ok, JSON.stringify(result));
  assert.deepEqual(
    result.processes.map((p) => p.pid).sort((a, b) => a - b),
    ids,
  );
  assert.deepEqual(wk.find({ commandLine: token }), []);
  const none = wk.killMatchingSync({ commandLine: token }, 'SIGKILL', { reject: false });
  assert.equal(none.listStatus, 'no-such-process');
});

test(
  'kill and killTree send through a MatchedProcess, held while a close() comes during the call',
  options,
  async (t) => {
    const token = `wk-held-${process.pid}-${Date.now()}`;
    const children = [0, 1].map(() => spawn(process.execPath, ['-e', 'setInterval(() => {}, 1000)', token]));
    t.after(() => {
      for (const child of children) child.kill();
    });
    await Promise.all(children.map((child) => new Promise((resolve) => child.once('spawn', resolve))));
    const found = wk.find({ commandLine: token });
    t.after(() => {
      for (const p of found) p.close();
    });
    const [first, second] = [...found].sort((a, b) => (a.pid ?? 0) - (b.pid ?? 0));
    assert.ok(first !== undefined && second !== undefined, 'both children found');
    const ids = [first.pid, second.pid];

    // Closed as soon as the call has started: the call holds its own handle, so the send still reaches the child.
    const sending = wk.kill(first, 'SIGKILL', { wait: 10000 });
    first.close();
    const sent = await sending;
    assert.deepEqual([sent.ok, sent.pid, sent.exited], [true, ids[0], true]);
    await assert.rejects(wk.kill(first, 'SIGKILL'), { code: 'ERR_INVALID_ARG_TYPE' });

    const tree = wk.killTreeSync(second, 'SIGKILL', { wait: 10000 });
    assert.ok(tree.ok, JSON.stringify(tree));
    assert.equal(tree.pid, ids[1]);
    assert.deepEqual(
      tree.processes.map((p) => p.pid),
      [ids[1]],
    );
    // The root has exited, but the match still holds it: its entry says so, and nothing goes to another process.
    const again = wk.killTreeSync(second, 'SIGKILL', { reject: false });
    assert.deepEqual(
      again.processes.map((p) => [p.pid, p.status]),
      [[ids[1], 'no-such-process']],
    );
    assert.equal(wk.killSync(second, 'SIGKILL', { reject: false }).status, 'no-such-process');
  },
);
