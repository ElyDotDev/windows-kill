// Runs on every platform: the package's shape, argument checks, and off Windows the process.kill path.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { spawn, spawnSync } from 'node:child_process';
import { once } from 'node:events';
import { createRequire } from 'node:module';
import { join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import * as wk from 'windows-kill';
import { childScript, cleanup, noSuchPid, logged, scratch, startReady, targetEnv } from './helpers.js';

const isWindows = process.platform === 'win32';
const pkg = /** @type {{ version: string }} */ (
  JSON.parse(readFileSync(new URL('../package.json', import.meta.url), 'utf8'))
);

test('exports', () => {
  for (const name of [
    'exists',
    'explain',
    'kill',
    'killSync',
    'killTree',
    'killTreeSync',
    'setHelperTimeout',
    'setTrace',
    'stopService',
    'stopServiceSync',
  ]) {
    assert.equal(typeof wk[name], 'function', name);
  }
  assert.equal(typeof wk.WindowsKillError, 'function');
  assert.equal(wk.send, undefined, 'send was replaced by { reject: false }');
  assert.equal(wk.version, pkg.version);
});

test('require() loads the same module', () => {
  const required = /** @type {typeof wk} */ (createRequire(import.meta.url)('windows-kill'));
  assert.equal(required.kill, wk.kill);
  assert.equal(required.exists, wk.exists);
  assert.equal(required.explain, wk.explain);
  assert.equal(required.version, pkg.version);
});

test('importing has no side effects', () => {
  assert.equal(process.kill.name, 'kill');
});

test('argument checks', async () => {
  await assert.rejects(wk.kill('123', 'SIGINT'), { name: 'TypeError', code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.kill({}, 'SIGINT'), { name: 'TypeError', code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.kill(0, 'SIGINT'), { name: 'RangeError', code: 'ERR_OUT_OF_RANGE' });
  await assert.rejects(wk.kill(-4, 'SIGINT'), { code: 'ERR_OUT_OF_RANGE' });
  await assert.rejects(wk.kill(1.5, 'SIGINT'), { code: 'ERR_OUT_OF_RANGE' });
  await assert.rejects(wk.kill(4, {}), { code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.kill(4, 'SIGINT', null), { code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { methods: [] }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { methods: ['bogus'] }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { methods: ['toString'] }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { methods: ['service'] }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { wait: -1 }), { code: 'ERR_OUT_OF_RANGE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { trace: 1 }), { code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.killTree(4, 'SIGINT', { endBatchPrompt: 1 }), { code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.kill(4, 'SIGKILL', { ctrlCExitCode: 1 }), { code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { closeEndsProcess: 1000 }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 'SIGCLOSE', { closeEndsProcess: 0 }), { code: 'ERR_OUT_OF_RANGE' });
  await assert.rejects(wk.killTree(4, 'SIGINT', { allowConsoleWide: true }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.killTree(4, 'SIGINT', { allowConsoleWide: 1 }), { code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.killTree(4, 'SIGINT', { closeEndsProcess: true }), { code: 'ERR_INVALID_ARG_VALUE' });
  // The beta name, which would otherwise be ignored and signal the root it meant to spare (removed in 5.0.0).
  const renamed = /** @type {import('windows-kill').KillTreeOptions} */ (
    /** @type {unknown} */ ({ includeRoot: false })
  );
  await assert.rejects(wk.killTree(4, 'SIGINT', renamed), {
    code: 'ERR_INVALID_ARG_VALUE',
    message: /descendantsOnly/,
  });
  assert.throws(() => wk.killTreeSync(4, 'SIGINT', renamed), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.killTree(4, 'SIGINT', { descendantsOnly: 'yes' }), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => wk.killSync('4'), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => wk.killSync(4, 'SIGINT', { methods: 'helper' }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { reject: 'no' }), { code: 'ERR_INVALID_ARG_TYPE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { reject: false, wait: -1 }), { code: 'ERR_OUT_OF_RANGE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { forceAfter: -1 }), { code: 'ERR_OUT_OF_RANGE' });
  await assert.rejects(wk.kill(4, 'SIGINT', { forceAfter: 1000, wait: 500 }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 'SIGKILL', { forceAfter: 1000 }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 9, { forceAfter: 1000 }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 0, { forceAfter: 1000 }), { code: 'ERR_INVALID_ARG_VALUE' });
  await assert.rejects(wk.kill(4, 0, { wait: 0 }), { code: 'ERR_INVALID_ARG_VALUE', message: /signal 0/ });
  assert.throws(() => wk.killSync(4, 0, { wait: 1000 }), { code: 'ERR_INVALID_ARG_VALUE', message: /signal 0/ });
  await assert.rejects(wk.kill(4, 'SIGINT', { cancelSignal: {} }), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => wk.killSync(4, 'SIGINT', { cancelSignal: new AbortController().signal }), {
    code: 'ERR_INVALID_ARG_VALUE',
  });
  assert.throws(() => wk.killTreeSync(4, 'SIGINT', { cancelSignal: new AbortController().signal }), {
    code: 'ERR_INVALID_ARG_VALUE',
  });
});

test('searches check the port and the text before the platform', async () => {
  for (const port of [-1, 65536, 2 ** 32, 2 ** 32 + 80, 1.5]) {
    assert.throws(() => wk.find({ port }), { code: 'ERR_OUT_OF_RANGE', message: /0 to 65535 \(0: any\)/ });
  }
  for (const key of ['name', 'path', 'directory', 'commandLine', 'envName', 'envValue']) {
    assert.throws(() => wk.find({ [key]: 'a.exe\0b' }), { code: 'ERR_INVALID_ARG_TYPE', message: /NUL/ });
  }
  await assert.rejects(wk.killMatching({ name: 'a.exe', port: 2 ** 32 }, 'SIGKILL'), { code: 'ERR_OUT_OF_RANGE' });
  assert.throws(() => wk.killMatchingSync({ name: 'a.exe\0b' }, 'SIGKILL'), { code: 'ERR_INVALID_ARG_TYPE' });
});

// The same call without the option fails the same way: false changes nothing.
test('killTree accepts allowConsoleWide: false and closeEndsProcess: false', async () => {
  const code = isWindows ? 'ESRCH' : 'ENOTSUP';
  for (const off of /** @type {const} */ ([{ allowConsoleWide: false }, { closeEndsProcess: false }])) {
    for (const signal of /** @type {const} */ (['SIGINT', 'SIGCLOSE'])) {
      await assert.rejects(wk.killTree(noSuchPid, signal, off), { code });
      assert.throws(() => wk.killTreeSync(noSuchPid, signal, off), { code });
    }
  }
});

// Ignored, descendantsOnly: true would signal the process it means to spare.
test('kill refuses the tree options, unless they are off', async () => {
  for (const name of ['descendantsOnly', 'endBatchPrompt']) {
    const error = { code: 'ERR_INVALID_ARG_VALUE', message: /killTree/ };
    await assert.rejects(wk.kill(noSuchPid, 'SIGINT', { [name]: true }), error);
    await assert.rejects(wk.kill(noSuchPid, 'SIGINT', { [name]: true, reject: false }), error);
    assert.throws(() => wk.killSync(noSuchPid, 'SIGINT', { [name]: true }), error);
    for (const off of [false, undefined]) {
      await assert.rejects(wk.kill(noSuchPid, 'SIGINT', { [name]: off }), { code: 'ESRCH' });
      assert.throws(() => wk.killSync(noSuchPid, 'SIGINT', { [name]: off }), { code: 'ESRCH' });
    }
  }
});

test('cancelSignal aborted before the call: nothing is sent', async () => {
  const reason = new Error('stop');
  // A PID with no process: had anything been sent, this would be ESRCH.
  await assert.rejects(
    wk.kill(noSuchPid, 'SIGINT', { cancelSignal: AbortSignal.abort(reason) }),
    (error) =>
      error instanceof Error &&
      error.name === 'AbortError' &&
      /** @type {{ code?: unknown }} */ (error).code === 'ABORT_ERR' &&
      /** @type {{ result?: unknown }} */ (error).result === undefined &&
      error.cause === reason,
  );
  await assert.rejects(wk.killTree(noSuchPid, 'SIGINT', { cancelSignal: AbortSignal.abort() }), { name: 'AbortError' });
  // reject: false doesn't turn an abort into a result.
  await assert.rejects(wk.kill(noSuchPid, 'SIGINT', { reject: false, cancelSignal: AbortSignal.abort() }), {
    name: 'AbortError',
  });
});

test('a process a test signals or ends writes no coverage', (t) => {
  const saved = process.env.NODE_V8_COVERAGE;
  t.after(() => {
    if (saved === undefined) delete process.env.NODE_V8_COVERAGE;
  });
  process.env.NODE_V8_COVERAGE ??= scratch();
  const run = spawnSync(process.execPath, ['-p', "'NODE_V8_COVERAGE' in process.env"], {
    encoding: 'utf8',
    env: targetEnv(),
  });
  assert.equal(run.stdout.trim(), 'false', run.stderr);
});

test('NODE_DEBUG=windows-kill logs each call', () => {
  const run = spawnSync(
    process.execPath,
    [
      '--input-type=module',
      '-e',
      `import { killSync } from 'windows-kill'; killSync(${noSuchPid}, 'SIGINT', { reject: false });`,
    ],
    {
      cwd: fileURLToPath(new URL('..', import.meta.url)),
      encoding: 'utf8',
      env: { ...process.env, NODE_DEBUG: 'windows-kill' },
    },
  );
  assert.equal(run.status, 0, run.stderr);
  assert.match(run.stderr, new RegExp(`WINDOWS-KILL \\d+: killSync pid ${noSuchPid} signal SIGINT: no-such-process`));
});

test('WindowsKillError', () => {
  const error = new wk.WindowsKillError('ESRCH', 'kill ESRCH: no process 4', 4);
  assert.ok(error instanceof Error);
  assert.equal(error.name, 'WindowsKillError');
  assert.equal(error.code, 'ESRCH');
  assert.equal(error.syscall, 'kill');
  assert.equal(error.pid, 4);
});

/** tests/vectors/result-names.json: the library's names, which the stand-in addon gives. */
const resultNames = /** @type {{ statuses: Record<string, string>, reasons: Record<string, string> }} */ (
  JSON.parse(readFileSync(new URL('../../../tests/vectors/result-names.json', import.meta.url), 'utf8'))
);

/**
 * Runs body in a process of its own, with members as a stand-in for the addon: nothing is sent, on any platform.
 * @param {string} members @param {string} body
 */
function withAddon(members, body) {
  const script = `
    import fs from 'node:fs';
    import Module, { syncBuiltinESMExports } from 'node:module';
    const names = ${JSON.stringify(resultNames)};
    const addon = {
      version: () => ${JSON.stringify(pkg.version)},
      statusName: (n) => names.statuses[n] ?? null,
      reasonName: (n) => names.reasons[n] ?? null,
      ${members}
    };
    Object.defineProperty(process, 'platform', { value: 'win32' });
    fs.existsSync = () => true;
    syncBuiltinESMExports();
    Module._load = () => addon;
    const { explain, find, kill, killMatchingSync, killSync, killTree, killTreeSync, stopServiceSync } = await import('windows-kill');
    ${body}`;
  const { stdout, stderr } = spawnSync(process.execPath, ['--input-type=module', '-e', script], {
    cwd: fileURLToPath(new URL('..', import.meta.url)),
    encoding: 'utf8',
  });
  return { stdout: stdout.trim(), stderr };
}

test('a process that exits after its forced end failed is a success', () => {
  const { stdout, stderr } = withAddon(
    'send: () => ({ pid: 0, skipped: false, status: 0, method: 2, win32Error: 5, reason: 0, notes: 2, exited, forced: false })',
    `
    var exited;
    const outcomes = [];
    for (exited of [1, 0, -1]) {
      try {
        const result = killSync(${noSuchPid}, 'SIGCLOSE', { closeEndsProcess: true, wait: 10 });
        outcomes.push([result.processNotEnded, result.exited]);
      } catch (error) {
        outcomes.push(error.code);
      }
    }
    console.log(JSON.stringify(outcomes));`,
  );
  assert.equal(stdout, '[[true,true],"ETIMEDOUT","ETIMEDOUT"]', stderr);
});

test('a service stop names its method once the stop was asked for', () => {
  const { stdout, stderr } = withAddon(
    'stopService: () => ({ pid: 4, skipped: false, ...next, win32Error: 5, reason: 0, notes: 0, exited: -1, forced: false })',
    `
    var next;
    const outcomes = [];
    for (next of [{ status: 7, method: 0x40 }, { status: 6, method: 0x40 }, { status: 6, method: 0 }]) {
      const { ok, status, method } = stopServiceSync('x', { reject: false });
      outcomes.push([ok, status, method]);
      try {
        stopServiceSync('x');
      } catch (error) {
        outcomes.push([error.code, error.result.method]);
      }
    }
    console.log(JSON.stringify(outcomes));`,
  );
  const code = 'ERR_WINDOWS_KILL_SYSTEM';
  assert.deepEqual(
    JSON.parse(stdout || 'null'),
    [
      [true, 'requested', 'service'],
      [false, 'system', 'service'],
      [code, 'service'],
      [false, 'system', null],
      [code, null],
    ],
    stderr,
  );
});

test('a tree entry for no process keeps PID 0', () => {
  const { stdout, stderr } = withAddon(
    `tree: () => ({ status: 0, win32Error: 0, unopened: 0, ok: false, entries: [
      { pid: ${noSuchPid}, skipped: false, status: 0, method: 0x20, win32Error: 0, reason: 0, notes: 0, exited: 1, forced: true },
      { pid: 0, skipped: false, status: 6, method: 0, win32Error: 1223, reason: 0, notes: 0, exited: -1, forced: false },
    ] }),
    send: () => ({ pid: 0, skipped: false, status: 0, method: 2, win32Error: 0, reason: 0, notes: 0, exited: -1, forced: false })`,
    `
    const { ok, processes } = killTreeSync(${noSuchPid}, 'SIGINT', { forceAfter: 1, reject: false });
    const outcomes = [ok, processes.map((p) => [p.pid, p.status])];
    try {
      killTreeSync(${noSuchPid}, 'SIGINT', { forceAfter: 1 });
    } catch (error) {
      outcomes.push(error.code, error.message);
    }
    console.log(JSON.stringify([...outcomes, killSync(${noSuchPid}, 'SIGINT').pid]));`,
  );
  assert.deepEqual(
    JSON.parse(stdout || 'null'),
    [
      false,
      [
        [noSuchPid, 'ok'],
        [0, 'system'],
      ],
      'ERR_WINDOWS_KILL_SYSTEM',
      "kill ERR_WINDOWS_KILL_SYSTEM: can't look for children started later, so some may still be running " +
        '(win32 error 1223)',
      noSuchPid, // a single send falls back to the PID it was given
    ],
    stderr,
  );
});

test('a MatchedProcess is sent through its held handle, explained by its PID, and refused once closed', () => {
  // The stand-in records what each native call was given as its target: the held object, or a PID.
  const { stdout, stderr } = withAddon(
    `find: () => ({ status: 0, unopened: 0, processes: [{ pid: 8, held }] }),
    closeMatched: (h) => calls.push(['closeMatched', h === held]),
    send: (target, ...args) => answer('send', target, args[6], { pid: 8, skipped: false, status: 0, method: 1, win32Error: 0, reason: 0, notes: 0, exited: -1, forced: false }),
    tree: (target, ...args) => answer('tree', target, args[6], { status: 0, win32Error: 0, unopened: 0, ok: true, entries: [
      { pid: 8, skipped: false, status: 0, method: 1, win32Error: 0, reason: 0, notes: 0, exited: -1, forced: false },
    ] }),
    explain: (target) => (calls.push(['explain', target]), { status: 0, method: 1, win32Error: 0, reason: 0, notes: 0,
      machine: 0, subsystem: 3, ignoresCtrlC: 0, othersOnConsole: 0,
      kernel32: { check: 1, reason: 0, win32Error: 0 }, helper: { check: 0, reason: 0, win32Error: 0 },
      window: { check: 0, reason: 0, win32Error: 0 }, terminate: { check: 0, reason: 0, win32Error: 0 } })`,
    `
    var held = {};
    var calls = [];
    function answer(name, target, async, outcome) {
      calls.push([name, target === held ? 'held' : target]);
      return async ? Object.assign(Promise.resolve(outcome), { cancel() {} }) : outcome;
    }
    const [match] = find({ commandLine: 'x' });
    const results = [
      killSync(match, 'SIGINT').pid,
      (await kill(match, 'SIGINT')).pid,
      killTreeSync(match, 'SIGINT').pid,
      (await killTree(match, 'SIGINT')).pid,
      explain(match, 'SIGINT').pid,
      killSync({ pid: 8 }, 'SIGINT').pid,
    ];
    match.close();
    for (const call of [() => killSync(match, 'SIGINT'), () => kill(match, 'SIGINT'), () => killTree(match, 'SIGINT')]) {
      results.push(await Promise.resolve().then(call).then(() => 'sent', (error) => error.code));
    }
    console.log(JSON.stringify({ calls, results }));`,
  );
  assert.deepEqual(
    JSON.parse(stdout || 'null'),
    {
      calls: [
        ['send', 'held'],
        ['send', 'held'],
        ['tree', 'held'],
        ['tree', 'held'],
        ['explain', 8], // wk_explain has no handle form: the held PID is still the process's
        ['send', 8],
        ['closeMatched', true],
      ],
      results: [8, 8, 8, 8, 8, 8, 'ERR_INVALID_ARG_TYPE', 'ERR_INVALID_ARG_TYPE', 'ERR_INVALID_ARG_TYPE'],
    },
    stderr,
  );
});

test('allowCritical reaches the library, and its errors name it', () => {
  const { stdout, stderr } = withAddon(
    `find: (...args) => (flags.push(args[7]), { status: 10, unopened: 0, processes: [] }),
    send: (pid, signal, methods, sent) => (flags.push(sent), { pid, skipped: false, status: 10, method: 0, win32Error: pid === 8 ? 0 : 5, reason: 0, notes: 0, exited: -1, forced: false }),
    tree: (pid) => ({ status: 10, win32Error: pid === 8 ? 0 : 5, unopened: 0, ok: false, entries: [] }),
    sendMatching: () => ({ status: 10, win32Error: 5, unopened: 0, ok: false, entries: [] })`,
    `
    var flags = [];
    const said = [];
    for (const call of [
      () => find({ name: 'a.exe' }),
      () => find({ name: 'a.exe', allowCritical: true }),
      () => killSync(8, 'SIGINT', { allowCritical: true }),
      () => killSync(12, 'SIGINT'),
      () => killTreeSync(8, 'SIGINT'),
      () => killTreeSync(12, 'SIGINT'),
      () => killMatchingSync({ name: 'a.exe' }, 'SIGINT'),
    ]) {
      try { call(); } catch (error) { said.push([error.code, error.message.includes('allowCritical'), error.message.includes('(win32 error 5)'), error.win32Error]); }
    }
    console.log(JSON.stringify({ flags, said }));`,
  );
  const refused = ['ERR_WINDOWS_KILL_PROTECTED_MATCH', true, false, 0];
  const untold = ['ERR_WINDOWS_KILL_PROTECTED_MATCH', true, true, 5]; // not known whether it is critical
  assert.deepEqual(
    JSON.parse(stdout || 'null'),
    {
      flags: [2, 2 | 4, 0x200, 0], // WK_MATCH_ALL, WK_MATCH_ALLOW_CRITICAL; WK_FLAG_ALLOW_CRITICAL
      said: [refused, refused, refused, untold, refused, untold, untold],
    },
    stderr,
  );
});

test('aborted before the call: the library is asked with its cancel set, and wrong arguments win', () => {
  // As the library answers with a set cancel: 1 (invalid argument) for a PID Windows never gives out, else 9.
  const { stdout, stderr } = withAddon(
    `send: (...args) => answer(args, { skipped: false, method: 0, reason: 0, notes: 0, exited: -1, forced: false }),
    tree: (...args) => answer(args, { unopened: 0, ok: false, entries: [] }),
    exists: (pid) => ({ pid, skipped: false, status: pid % 4 ? 1 : 0, method: 0, win32Error: 0, reason: 0, notes: 0, exited: -1, forced: false })`,
    `
    function answer(args, rest) {
      if (args[7] !== true || args[8] !== true) throw new Error('not cancelled from the start');
      return Promise.resolve({ pid: args[0], status: args[0] % 4 ? 1 : 9, win32Error: 0, ...rest });
    }
    const cancelSignal = AbortSignal.abort();
    const outcomes = [];
    for (const [call, signals] of [[kill, ['SIGINT', 'SIGHUP', 0]], [killTree, ['SIGINT', 'SIGHUP']]]) {
      for (const signal of signals) {
        for (const target of [${noSuchPid}, { pid: ${noSuchPid}, exitCode: 0 }, 5]) {
          outcomes.push(await call(target, signal, { cancelSignal }).then(() => 'sent', (error) => error.code));
        }
      }
    }
    outcomes.push((await kill(5, 'SIGINT', { cancelSignal, reject: false })).status);
    outcomes.push((await killTree(5, 'SIGINT', { cancelSignal, reject: false })).listStatus);
    console.log(JSON.stringify(outcomes));`,
  );
  const abort = ['ABORT_ERR', 'ABORT_ERR', 'EINVAL'];
  const unsupported = ['EINVAL', 'EINVAL', 'EINVAL'];
  assert.deepEqual(
    JSON.parse(stdout || 'null'),
    [...abort, ...unsupported, ...abort, ...abort, ...unsupported, 'invalid-argument', 'invalid-argument'],
    stderr,
  );
});

test('off Windows: forceAfter and cancelSignal', { skip: isWindows }, async (t) => {
  const stubborn = [
    '-e',
    "process.on('SIGTERM', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid)",
  ];
  const pids = [];
  t.after(() => {
    cleanup(pids);
  });
  const {
    child,
    pids: [pid],
  } = await startReady(process.execPath, stubborn, 1);
  pids.push(pid);
  const result = await wk.kill(child, 'SIGTERM', { forceAfter: 300 });
  assert.equal(result.forced, true);
  assert.equal(result.exited, true);

  // wait no longer than forceAfter: the forced process is still waited for.
  const {
    child: tight,
    pids: [tightPid],
  } = await startReady(process.execPath, stubborn, 1);
  pids.push(tightPid);
  const exact = await wk.kill(tight, 'SIGTERM', { forceAfter: 300, wait: 300 });
  assert.equal(exact.forced, true);
  assert.equal(exact.exited, true);

  const {
    child: second,
    pids: [secondPid],
  } = await startReady(process.execPath, stubborn, 1);
  pids.push(secondPid);
  const started = Date.now();
  await assert.rejects(
    wk.kill(second, 'SIGTERM', { wait: 60000, cancelSignal: AbortSignal.timeout(300) }),
    (/** @type {Error & { code: string, result: import('windows-kill').KillResult }} */ error) => {
      assert.equal(error.name, 'AbortError');
      assert.deepEqual([error.result.ok, error.result.exited, error.result.forced], [true, false, false]);
      return true;
    },
  );
  assert.ok(Date.now() - started < 10000);
  assert.equal(second.exitCode, null, 'still running: nothing forced');
});

test('off Windows: wait: Infinity really waits (past the longest timer Node holds)', { skip: isWindows }, async (t) => {
  // Ends 300 ms after SIGTERM: a wait that fired at once would report it still running.
  const slow = [
    '-e',
    "process.on('SIGTERM', () => setTimeout(() => process.exit(0), 300)); setInterval(() => {}, 1000); console.log('ready ' + process.pid)",
  ];
  const {
    child,
    pids: [pid],
  } = await startReady(process.execPath, slow, 1);
  t.after(() => {
    cleanup([pid]);
  });
  const result = await wk.kill(child, 'SIGTERM', { wait: Infinity });
  assert.equal(result.exited, true);
});

// No signal given is SIGTERM, as for process.kill (a missing process names it in its result).
test('the signal defaults to SIGTERM', async () => {
  assert.equal((await wk.kill(noSuchPid, undefined, { reject: false })).signal, 'SIGTERM');
  assert.equal(wk.killSync(noSuchPid, undefined, { reject: false }).signal, 'SIGTERM');
});

// A PID number has no 'exit' event to watch: the wait polls it.
test('off Windows: a PID number is waited for by polling', { skip: isWindows }, async (t) => {
  const stubborn = [
    '-e',
    "process.on('SIGTERM', () => {}); setInterval(() => {}, 1000); console.log('ready ' + process.pid)",
  ];
  const pids = [];
  t.after(() => {
    cleanup(pids);
  });
  const {
    pids: [pid],
  } = await startReady(process.execPath, stubborn, 1);
  pids.push(pid);
  const ran = await wk.kill(pid, 'SIGTERM', { wait: 200, reject: false });
  assert.equal(ran.ok, true);
  assert.equal(ran.exited, false);
  await assert.rejects(
    wk.kill(pid, 'SIGTERM', { wait: 60000, cancelSignal: AbortSignal.timeout(200) }),
    (/** @type {Error & { code: string, result: import('windows-kill').KillResult }} */ error) => {
      assert.equal(error.name, 'AbortError');
      assert.deepEqual([error.result.ok, error.result.exited, error.result.forced], [true, false, false]);
      return true;
    },
  );
  const forced = await wk.kill(pid, 'SIGTERM', { forceAfter: 200 });
  assert.equal(forced.forced, true);
  assert.equal(forced.exited, true);

  // Aborted as the process exits, before the next poll: the error's result says that it exited.
  const {
    child: ending,
    pids: [endingPid],
  } = await startReady(process.execPath, stubborn, 1);
  pids.push(endingPid);
  const controller = new AbortController();
  ending.once('exit', () => {
    controller.abort();
  });
  await assert.rejects(
    wk.kill(endingPid, 'SIGKILL', { wait: 60000, cancelSignal: controller.signal }),
    (/** @type {Error & { result: import('windows-kill').KillResult }} */ error) => {
      assert.deepEqual([error.name, error.result.ok, error.result.exited], ['AbortError', true, true]);
      return true;
    },
  );
});

// process.kill is a stand-in, so nothing is signaled. The target never emits 'exit': only polling sees it end.
test('off Windows: a target with once() that is no ChildProcess is polled', { skip: isWindows }, async (t) => {
  let running = true;
  /** @type {unknown[]} */
  const sent = [];
  t.mock.method(process, 'kill', (/** @type {number} */ _pid, /** @type {unknown} */ signal) => {
    if (!running) throw Object.assign(new Error('kill ESRCH'), { code: 'ESRCH' });
    if (signal !== 0) sent.push(signal);
    if (signal === 'SIGKILL') running = false;
    return true;
  });
  const target = { pid: noSuchPid, once: () => target, off: () => target };
  const waited = await wk.kill(target, 'SIGTERM', { wait: 50, reject: false });
  assert.deepEqual([waited.exited, waited.forced], [false, false]);
  const forced = await wk.kill(target, 'SIGTERM', { forceAfter: 50 });
  assert.deepEqual([forced.exited, forced.forced], [true, true]);
  assert.deepEqual(sent, ['SIGTERM', 'SIGTERM', 'SIGKILL']);
});

// A ChildProcess is forced through its own kill(), which sends nothing once it has exited (its PID may be reused).
test('off Windows: forceAfter ends a ChildProcess through its kill()', { skip: isWindows }, async (t) => {
  /** @type {unknown[]} */
  const sent = [];
  t.mock.method(process, 'kill', (/** @type {number} */ _pid, /** @type {unknown} */ signal) => {
    sent.push(signal);
    return true;
  });
  /** @type {unknown[]} */
  const killed = [];
  const target = {
    pid: noSuchPid,
    exitCode: null,
    signalCode: null,
    once: () => target,
    off: () => target,
    kill: (/** @type {unknown} */ signal) => {
      killed.push(signal);
      return false; // exited and reaped meanwhile: nothing sent
    },
  };
  const result = await wk.kill(target, 'SIGTERM', { forceAfter: 20, wait: 20, reject: false });
  assert.deepEqual([result.forced, result.exited], [false, false]);
  assert.deepEqual(sent, ['SIGTERM']);
  assert.deepEqual(killed, ['SIGKILL']);
});

test('off Windows: process.kill', { skip: isWindows }, async (t) => {
  const dir = scratch();
  const log = join(dir, 'log.txt');
  const pids = [];
  t.after(() => {
    cleanup(pids);
  });

  const {
    child,
    pids: [pid],
  } = await startReady(process.execPath, [childScript, 'SIGINT', '0', log], 1);
  pids.push(pid);
  const result = await wk.kill(child, 'SIGINT', { wait: 10000 });
  assert.equal(result.ok, true);
  assert.equal(result.method, 'process.kill');
  assert.equal(result.exited, true);
  assert.deepEqual(logged(log), [`${pid} SIGINT`]);

  const gone = noSuchPid;
  await assert.rejects(wk.kill(gone, 'SIGINT'), { name: 'WindowsKillError', code: 'ESRCH' });
  const sent = await wk.kill(gone, 'SIGINT', { reject: false });
  assert.equal(wk.killSync(gone, 'SIGINT', { reject: false }).status, 'no-such-process');
  assert.equal(sent.ok, false);
  assert.equal(sent.status, 'no-such-process');
  await assert.rejects(wk.kill(gone, 'SIGBREAK'), { code: 'EINVAL' });
  await assert.rejects(wk.kill(gone, 'SIGCLOSE'), { code: 'EINVAL' });
  await assert.rejects(wk.kill(gone, 'SIGSHUTDOWN'), { code: 'EINVAL' });
  await assert.rejects(wk.killTree(gone, 'SIGINT'), { code: 'ENOTSUP' });
  assert.throws(() => wk.killTreeSync(gone, 'SIGINT'), { code: 'ENOTSUP' });
  assert.throws(() => wk.killSync(gone, 'SIGINT', { wait: 100 }), { code: 'ENOTSUP' });
  assert.throws(() => wk.killSync(gone, 'SIGINT'), { code: 'ESRCH' });
  await assert.rejects(wk.kill(0x80000000, 'SIGINT'), { code: 'ERR_OUT_OF_RANGE' });
});

// An exited ChildProcess is not signaled: its PID may be another process's by now.
test('an exited ChildProcess is not signaled', async () => {
  const { spawn } = await import('node:child_process');
  const child = spawn(process.execPath, ['-e', '0'], { stdio: 'ignore' });
  await new Promise((resolve) => child.once('exit', resolve));
  await assert.rejects(wk.kill(child, 'SIGINT'), { name: 'WindowsKillError', code: 'ESRCH' });
  assert.throws(() => wk.killSync(child, 'SIGINT'), { code: 'ESRCH' });
  const result = await wk.kill(child, 'SIGTERM', { reject: false });
  assert.equal(result.ok, false);
  assert.equal(result.status, 'no-such-process');
  await assert.rejects(wk.killTree(child, 'SIGINT'), { code: 'ESRCH' });
  assert.equal((await wk.killTree(child, 'SIGINT', { reject: false })).listStatus, 'no-such-process');
  assert.throws(() => wk.killTreeSync(child, 'SIGINT'), { code: 'ESRCH' });
});

// Wrong arguments, then an abort, then the process. Real child, and off Windows a process.kill that only takes notes.
test('a signal that is not supported comes before an exited ChildProcess', async (t) => {
  const { spawn } = await import('node:child_process');
  const child = spawn(process.execPath, ['-e', '0'], { stdio: 'ignore' });
  await new Promise((resolve) => child.once('exit', resolve));
  const sent = t.mock.method(process, 'kill', () => true);
  // Aborted, the library is asked, with the PID: one that nobody has, since the child's may be another process's by now.
  const gone = { pid: noSuchPid, exitCode: 0 };
  const cancelSignal = AbortSignal.abort();
  const wrong = isWindows ? 'SIGHUP' : 'SIGCLOSE';
  for (const [call, callSync, unsupported, status] of /** @type {const} */ ([
    [wk.kill, wk.killSync, [wrong, 'SIGNOPE'], 'status'],
    [wk.killTree, wk.killTreeSync, ['SIGHUP', 'SIGNOPE', 1], 'listStatus'], // Windows' signals, on every platform
  ])) {
    for (const signal of unsupported) {
      await assert.rejects(call(child, signal), { name: 'WindowsKillError', code: 'EINVAL' });
      assert.throws(() => callSync(child, signal), { name: 'WindowsKillError', code: 'EINVAL' });
      await assert.rejects(call(child, signal, { cancelSignal }), { code: 'EINVAL' });
      assert.equal((await call(child, signal, { reject: false }))[status], 'invalid-argument');
      assert.equal(callSync(child, signal, { reject: false })[status], 'invalid-argument');
    }
    for (const signal of ['SIGINT', 9]) {
      await assert.rejects(call(child, signal), { code: 'ESRCH' });
      assert.throws(() => callSync(child, signal), { code: 'ESRCH' });
      await assert.rejects(call(gone, signal, { cancelSignal }), { code: 'ABORT_ERR' });
      assert.equal((await call(child, signal, { reject: false }))[status], 'no-such-process');
      assert.equal(callSync(child, signal, { reject: false })[status], 'no-such-process');
    }
  }
  assert.equal(sent.mock.callCount(), 0);
});

test('on Windows, the addon is not asked for an exited ChildProcess', () => {
  const { stdout, stderr } = withAddon(
    '', // no send and no tree: a call would throw
    `
    const child = { pid: ${noSuchPid}, exitCode: 0 };
    const reject = false;
    const outcomes = [];
    for (const signal of ['SIGHUP', 1, 'SIGINT', 'SIGKILL']) {
      outcomes.push([
        (await kill(child, signal, { reject })).status,
        killSync(child, signal, { reject }).status,
        (await killTree(child, signal, { reject })).listStatus,
        killTreeSync(child, signal, { reject }).listStatus,
      ]);
    }
    console.log(JSON.stringify(outcomes));`,
  );
  const all = (/** @type {string} */ status) => [status, status, status, status];
  assert.deepEqual(
    JSON.parse(stdout || 'null'),
    [all('invalid-argument'), all('invalid-argument'), all('no-such-process'), all('no-such-process')],
    stderr,
  );
});

test('exists is signal 0 as a boolean', async () => {
  assert.equal(wk.exists(process.pid), true); // this process: nothing is sent, so the test goes on
  assert.equal(wk.exists(noSuchPid), false);
  const ended = spawn(process.execPath, ['-e', '']);
  await once(ended, 'exit');
  assert.equal(wk.exists(ended), false); // an exited ChildProcess: its PID may be another process's now
  assert.throws(() => wk.exists(0), { code: 'ERR_OUT_OF_RANGE' });
  if (isWindows) {
    assert.throws(() => wk.exists(noSuchPid + 1), { code: 'EINVAL' }); // a PID Windows never gives out
  }
});

test('setTrace takes a function or null', () => {
  assert.throws(
    () => {
      wk.setTrace(/** @type {(e: wk.TraceEvent) => void} */ (/** @type {unknown} */ ('console.log')));
    },
    { code: 'ERR_INVALID_ARG_TYPE' },
  );
  wk.setTrace(null);
});

test('setHelperTimeout takes 1 to 3600000 ms, or null for the default', () => {
  for (const bad of [0, -1, 1.5, 3600001, Infinity, '10']) {
    assert.throws(
      () => {
        wk.setHelperTimeout(/** @type {number} */ (bad));
      },
      { code: 'ERR_OUT_OF_RANGE' },
      String(bad),
    );
  }
  wk.setHelperTimeout(3600000);
  wk.setHelperTimeout(1);
  wk.setHelperTimeout(null);
});

test('explain checks its arguments, and is for Windows only', () => {
  assert.throws(() => wk.explain(noSuchPid, 0), { code: 'ERR_INVALID_ARG_VALUE', message: /signal 0/ });
  assert.throws(() => wk.explain('123', 'SIGINT'), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => wk.explain(noSuchPid, 'SIGINT', { methods: [] }), { code: 'ERR_INVALID_ARG_VALUE' });
  assert.throws(() => wk.explain(noSuchPid, 'SIGINT', { closeEndsProcess: true }), { code: 'ERR_INVALID_ARG_VALUE' });
  // Refused as kill() refuses them; a wait kill() takes is checked, then doesn't apply.
  assert.throws(() => wk.explain(noSuchPid, 'SIGKILL', { forceAfter: 10 }), { code: 'ERR_INVALID_ARG_VALUE' });
  assert.throws(() => wk.explain(noSuchPid, 'SIGINT', { wait: 5, forceAfter: 10 }), { code: 'ERR_INVALID_ARG_VALUE' });
  if (!isWindows) {
    assert.throws(() => wk.explain(noSuchPid, 'SIGINT', { wait: 10, forceAfter: 5 }), { code: 'ENOTSUP' });
  }
  if (!isWindows) {
    assert.throws(() => wk.explain(noSuchPid, 'SIGINT'), { code: 'ENOTSUP' });
  }
});

test("an explanation is the library's, and what the package answers itself asks nothing of it", () => {
  const { stdout, stderr } = withAddon(
    `explain: (...args) => {
      calls.push(args);
      const check = (c, reason = 0, win32Error = 0) => ({ check: c, reason, win32Error });
      return { status: 7, method: 2, win32Error: 0, reason: 0, notes: 0x1c, machine: 0x8664, subsystem: 3,
        ignoresCtrlC: 1, othersOnConsole: -1, kernel32: check(2), helper: check(3, 4), window: check(3, 0, 5),
        terminate: check(0) };
    }`,
    `
    var calls = [];
    const e = explain(${noSuchPid}, 'SIGINT', { breakIfCtrlCIgnored: true });
    explain(${noSuchPid}, 'SIGKILL', { methods: ['terminate'] });
    explain(${noSuchPid}, 'SIGCLOSE', { closeEndsProcess: 2000 });
    const unsupported = explain(${noSuchPid}, 'SIGHUP');
    const ended = explain({ pid: ${noSuchPid}, exitCode: 0 }, 'SIGINT');
    console.log(JSON.stringify({ e, calls, unsupported: unsupported.status, ended }));`,
  );
  const out =
    /** @type {{ e: wk.KillExplanation, calls: number[][], unsupported: string, ended: wk.KillExplanation } | null} */ (
      JSON.parse(stdout || 'null')
    );
  assert.deepEqual(
    out?.calls,
    [
      [noSuchPid, 2, 0x80000000, 0x40, 0],
      [noSuchPid, 9, 0x20, 0x08, 0],
      [noSuchPid, 0x101, 0x80000000, 0, 2000],
    ],
    stderr,
  );
  /** @type {(c: wk.KillCheck, reason?: wk.KillReason | null, win32Error?: number) => wk.KillMethodCheck} */
  const check = (c, reason = null, win32Error = 0) => ({ check: c, reason, win32Error });
  assert.deepEqual(out.e, {
    ok: true,
    requested: true,
    pid: noSuchPid,
    signal: 'SIGINT',
    method: 'kernel32',
    status: 'requested',
    reason: null,
    win32Error: 0,
    ctrlCIgnored: true,
    sentBreak: true,
    guiProgram: true,
    machine: 0x8664,
    subsystem: 3,
    ignoresCtrlC: true,
    othersOnConsole: null,
    kernel32: check('unsure'),
    helper: check('refused', 'shared-console'),
    window: check('refused', null, 5),
    terminate: check('not-tried'),
  });
  assert.equal(out.unsupported, 'invalid-argument');
  assert.deepEqual(
    [out.ended.status, out.ended.method, out.ended.ignoresCtrlC, out.ended.kernel32],
    ['no-such-process', null, null, check('not-tried')],
  );
});

test('killTree refuses signal 0, and names the signal it does not take', async () => {
  await assert.rejects(wk.killTree(noSuchPid, 0), { code: 'ERR_INVALID_ARG_VALUE', message: /signal 0/ });
  assert.throws(() => wk.killTreeSync(noSuchPid, 0), { code: 'ERR_INVALID_ARG_VALUE', message: /signal 0/ });
  // Off Windows any PID will do: one that isn't a multiple of 4 is not what is wrong.
  const pid = isWindows ? noSuchPid : noSuchPid + 1;
  await assert.rejects(wk.killTree(pid, 'SIGHUP'), { code: 'EINVAL', message: /signal SIGHUP is not supported/ });
});

test("the package's bits for the Ctrl+C note and the end-session flag are the header's", () => {
  const header = readFileSync(new URL('../../../include/windows_kill.h', import.meta.url), 'utf8');
  // The built kill.js of the package this suite tests (the installed one in CI), not the checkout's source.
  const source = readFileSync(new URL('kill.js', import.meta.resolve('windows-kill')), 'utf8');
  /** @param {string} text @param {RegExp} pattern */
  const value = (text, pattern) => {
    const match = pattern.exec(text);
    assert.ok(match, String(pattern));
    return Number(match[1]);
  };
  assert.equal(
    value(source, /const noteCtrlCIgnored = (0x[0-9a-f]+);/i),
    value(header, /#define WK_NOTE_CTRL_C_IGNORED (0x[0-9a-f]+)u/i),
  );
  assert.equal(
    value(source, /const noteGuiProgram = (0x[0-9a-f]+);/i),
    value(header, /#define WK_NOTE_GUI_PROGRAM (0x[0-9a-f]+)u/i),
  );
  assert.equal(
    value(source, /const flagAllowEndSession = (0x[0-9a-f]+);/i),
    value(header, /#define WK_FLAG_ALLOW_END_SESSION (0x[0-9a-f]+)u/i),
  );
  assert.equal(
    value(source, /const flagAllowThreadQuit = (0x[0-9a-f]+);/i),
    value(header, /#define WK_FLAG_ALLOW_THREAD_QUIT (0x[0-9a-f]+)u/i),
  );
  assert.equal(
    value(source, /const flagAllowCritical = (0x[0-9a-f]+);/i),
    value(header, /#define WK_FLAG_ALLOW_CRITICAL (0x[0-9a-f]+)u/i),
  );
  assert.equal(
    value(source, /const noteSentBreak = (0x[0-9a-f]+);/i),
    value(header, /#define WK_NOTE_SENT_BREAK (0x[0-9a-f]+)u/i),
  );
  assert.equal(
    value(source, /const flagBreakIfCtrlCIgnored = (0x[0-9a-f]+);/i),
    value(header, /#define WK_FLAG_BREAK_IF_CTRL_C_IGNORED (0x[0-9a-f]+)u/i),
  );
});

test('stopService checks its arguments first', async () => {
  assert.throws(() => wk.stopServiceSync(''), { code: 'ERR_INVALID_ARG_VALUE' });
  assert.throws(() => wk.stopServiceSync('wk-no-such-service-here\0other'), { code: 'ERR_INVALID_ARG_VALUE' });
  assert.throws(() => wk.stopServiceSync('wk-no-such-service-here', { wait: 1, forceAfter: 2 }), {
    code: 'ERR_INVALID_ARG_VALUE',
  });
  await assert.rejects(wk.stopService('wk-no-such-service-here', { wait: -1 }), { code: 'ERR_OUT_OF_RANGE' });
  if (!isWindows) {
    await assert.rejects(wk.stopService('wk-no-such-service-here'), { code: 'ENOTSUP' });
  }
});

test('the package checks its options as the library does: tests/vectors/options.json', () => {
  /** @typedef {{ name: string, call: string, signal: import('windows-kill').KillSignal, problem: string, close_end_ms?: number, allow_console_wide?: boolean, wait_ms?: number, force_after_ms?: number, descendants_only?: boolean, end_batch_prompt?: boolean }} OptionCase */
  const { cases } = /** @type {{ cases: OptionCase[] }} */ (
    JSON.parse(readFileSync(new URL('../../../tests/vectors/options.json', import.meta.url), 'utf8'))
  );
  assert.ok(cases.length >= 20);
  for (const c of cases) {
    /** @type {Record<string, unknown>} */
    const options = {
      wait: c.wait_ms,
      forceAfter: c.force_after_ms,
      closeEndsProcess: c.close_end_ms,
      allowConsoleWide: c.allow_console_wide,
      descendantsOnly: c.descendants_only,
      endBatchPrompt: c.end_batch_prompt,
    };
    // Nothing is sent: explain looks only, and a tree of a PID that can't exist has nothing to signal.
    const call = () =>
      c.call === 'tree' ? wk.killTreeSync(noSuchPid, c.signal, options) : wk.explain(noSuchPid, c.signal, options);
    // A refusal is ERR_INVALID_ARG_VALUE, or ERR_OUT_OF_RANGE for a number past its limit.
    const refused = (/** @type {unknown} */ error) =>
      ['ERR_INVALID_ARG_VALUE', 'ERR_OUT_OF_RANGE'].includes(String(/** @type {{ code?: string }} */ (error).code));
    if (c.problem !== 'ok') {
      assert.throws(call, refused, c.name);
      continue;
    }
    try {
      call();
    } catch (error) {
      assert.ok(!refused(error), `${c.name}: ${String(error)}`);
    }
  }
});

test("the names the package needs before the addon loads are tests/vectors/names.json's", () => {
  // Arguments are checked off Windows too, where no addon loads: those tables are the package's own. The status and
  // reason names come from the library (windows.test.js).
  const names = /** @type {{ signals: Record<string, number>, methods: Record<string, string> }} */ (
    JSON.parse(readFileSync(new URL('../../../tests/vectors/names.json', import.meta.url), 'utf8'))
  );
  // The built kill.js of the package this suite tests, as above.
  const source = readFileSync(new URL('kill.js', import.meta.resolve('windows-kill')), 'utf8');
  /** @param {string} name @returns {Record<string, number>} */
  const table = (name) => {
    const match = new RegExp(`const ${name} = \\{([^}]*)\\}`).exec(source);
    assert.ok(match, name);
    /** @type {Record<string, number>} */
    const found = {};
    for (const m of (match[1] ?? '').matchAll(/(\w+): (0x[0-9a-f]+|\d+)/g)) found[m[1] ?? ''] = Number(m[2]);
    return found;
  };
  assert.deepEqual(table('signalNumbers'), names.signals);
  assert.deepEqual(
    table('methodBits'),
    Object.fromEntries(Object.entries(names.methods).map(([bit, name]) => [name, Number(bit)])),
  );
});
