// The 0.3 interface (removed in 5.0.0, with this file). The factory runs against a fake host here, on
// every OS; windows.test.js sends real signals through it.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { test } from 'node:test';
import windowsKill, * as wk from 'windows-kill';
import { createLegacy } from '../dist/legacy.js';
import './helpers.js'; // names this process in coverage runs

/**
 * A fake host that records what the factory does. killSync throws `throws` when given.
 * @param {{ windows?: boolean, throws?: Error }} [options]
 */
function fakeHost({ windows = true, throws } = {}) {
  /** @type {unknown[][]} */
  const calls = [];
  /** @type {string[]} */
  const warned = [];
  let loads = 0;
  /** @type {(pid: number, signal?: string | number) => boolean} */
  const nodeKill = (...args) => {
    calls.push(['nodeKill', ...args]);
    return true;
  };
  const host = {
    windows,
    process: { kill: nodeKill },
    /** @param {number} pid @param {string} signal */
    killSync: (pid, signal) => {
      calls.push(['killSync', pid, signal]);
      if (throws instanceof Error) throw throws;
    },
    load: () => {
      loads++;
    },
    /** @param {'WK_DEP0001' | 'WK_DEP0002' | 'WK_DEP0003'} code */
    warn: (code) => {
      warned.push(code);
    },
  };
  return { host, nodeKill, calls, warned, loads: () => loads };
}

test('off Windows: returns process.kill and changes nothing', () => {
  const { host, nodeKill, warned, loads } = fakeHost({ windows: false });
  assert.equal(createLegacy(host)(), nodeKill);
  assert.equal(host.process.kill, nodeKill);
  assert.equal(loads(), 0);
  assert.deepEqual(warned, ['WK_DEP0001']);
});

test('options: replaceNodeKill defaults to true, only an exact true counts, the first call wins', () => {
  {
    const { host, nodeKill, warned, loads } = fakeHost();
    const factory = createLegacy(host);
    const legacyKill = factory();
    assert.notEqual(legacyKill, nodeKill);
    assert.equal(host.process.kill, legacyKill);
    assert.equal(loads(), 1);
    assert.equal(factory({ replaceNodeKill: false }), legacyKill);
    assert.equal(loads(), 1);
    assert.deepEqual(warned, ['WK_DEP0001', 'WK_DEP0002', 'WK_DEP0001']);
  }
  for (const replaceNodeKill of [false, 'true', 1]) {
    const { host, nodeKill, warned } = fakeHost();
    const factory = createLegacy(host);
    const legacyKill = factory(/** @type {{ replaceNodeKill: boolean }} */ ({ replaceNodeKill }));
    assert.equal(host.process.kill, nodeKill, String(replaceNodeKill));
    factory({ replaceNodeKill: true });
    assert.equal(host.process.kill, nodeKill, "the first call's options win");
    assert.equal(typeof legacyKill, 'function');
    assert.deepEqual(warned, ['WK_DEP0001', 'WK_DEP0001']);
  }
  {
    const { host } = fakeHost();
    const legacyKill = createLegacy(host)({ replaceNodeKill: true });
    assert.equal(host.process.kill, legacyKill);
  }
  {
    const { host, warned } = fakeHost();
    createLegacy(host)({ replaceNodeKill: false, warmUp: true });
    assert.deepEqual(warned, ['WK_DEP0001', 'WK_DEP0003']);
  }
});

test('signals: SIGINT and SIGBREAK go to windows-kill, every other one to process.kill', () => {
  const { host, calls } = fakeHost();
  const legacyKill = createLegacy(host)({ replaceNodeKill: false });
  assert.equal(legacyKill(1234, 'SIGINT'), true);
  assert.equal(legacyKill(1234, 'SIGBREAK'), true);
  assert.equal(legacyKill(1234, 'SIGTERM'), true);
  assert.equal(legacyKill(1234, 2), true);
  assert.equal(legacyKill(1234, 0), true);
  assert.equal(legacyKill(1234), true);
  assert.deepEqual(calls, [
    ['killSync', 1234, 'SIGINT'],
    ['killSync', 1234, 'SIGBREAK'],
    ['nodeKill', 1234, 'SIGTERM'],
    ['nodeKill', 1234, 2],
    ['nodeKill', 1234, 0],
    ['nodeKill', 1234, undefined],
  ]);
});

test("errors: 0.3's messages, with code and cause", () => {
  for (const [code, legacy] of [
    ['ESRCH', 'ESRCH'],
    ['EPERM', 'EPERM'],
    ['EINVAL', 'ESRCH'],
    ['ERR_WINDOWS_KILL_NO_METHOD', 'ESYS'],
    ['ERR_WINDOWS_KILL_SYSTEM', 'ESYS'],
  ]) {
    const cause = new wk.WindowsKillError(/** @type {wk.WindowsKillErrorCode} */ (code), 'v4 message', 1234);
    const { host } = fakeHost({ throws: cause });
    const legacyKill = createLegacy(host)();
    assert.throws(
      () => legacyKill(1234, 'SIGINT'),
      (error) => {
        assert.ok(error instanceof Error);
        assert.equal(error.message, `windows-kill ${legacy}`);
        assert.equal(/** @type {{ code?: unknown }} */ (error).code, legacy);
        assert.equal(error.cause, cause);
        return true;
      },
    );
  }
  // killSync, a stand-in here, isn't called for these. -1234 is a process group elsewhere.
  for (const [pid, legacy, code, message] of /** @type {const} */ ([
    [-1234, 'ESRCH', 'ESRCH', 'kill ESRCH: no process -1234'],
    [0, 'ESYS', 'ERR_WINDOWS_KILL_SYSTEM', "kill ERR_WINDOWS_KILL_SYSTEM: can't open process 0"],
  ])) {
    for (const signal of ['SIGINT', 'SIGBREAK']) {
      const { host, calls } = fakeHost();
      assert.throws(
        () => createLegacy(host)()(pid, signal),
        (error) => {
          assert.ok(error instanceof Error);
          assert.equal(error.message, `windows-kill ${legacy}`);
          assert.equal(/** @type {{ code?: unknown }} */ (error).code, legacy);
          assert.ok(error.cause instanceof wk.WindowsKillError);
          assert.equal(error.cause.pid, pid);
          assert.equal(error.cause.code, code);
          assert.equal(error.cause.message, message);
          return true;
        },
      );
      assert.deepEqual(calls, []);
    }
  }
  const other = new TypeError('not a WindowsKillError');
  const { host } = fakeHost({ throws: other });
  assert.throws(
    () => createLegacy(host)()(1234, 'SIGINT'),
    (error) => error === other,
  );

  const { host: plain, calls } = fakeHost();
  const legacyKill = createLegacy(plain)();
  for (const pid of [1.5, {}, '1234']) {
    assert.throws(() => legacyKill(/** @type {number} */ (pid), 'SIGINT'), {
      name: 'TypeError',
      message: 'invalid pid.',
    });
  }
  assert.deepEqual(calls, []);
});

test('require() returns the 0.3 factory, carrying the v4 API', () => {
  const required = /** @type {typeof windowsKill} */ (createRequire(import.meta.url)('windows-kill'));
  assert.equal(required, windowsKill);
  assert.equal(typeof required, 'function');
  assert.deepEqual(
    Object.keys(required).sort(),
    Object.keys(wk)
      .filter((k) => k !== 'default' && k !== 'module.exports')
      .sort(),
  );
  for (const key of Object.keys(required)) {
    assert.equal(required[/** @type {keyof typeof required} */ (key)], wk[/** @type {keyof typeof wk} */ (key)], key);
  }
});

test('off Windows: the factory returns process.kill', { skip: process.platform === 'win32' }, () => {
  // oxlint-disable-next-line typescript/no-deprecated, typescript/unbound-method -- the 0.3 interface; compared only
  assert.equal(windowsKill(), process.kill);
  assert.equal(process.kill.name, 'kill', 'not replaced (the replacement is legacyKill)');
});

test('WK_DEP0001 is printed once, and --no-deprecation silences it', () => {
  const cwd = fileURLToPath(new URL('..', import.meta.url));
  const script = "import wk from 'windows-kill'; wk({ replaceNodeKill: false }); wk({ replaceNodeKill: false });";
  const run = (/** @type {string[]} */ ...flags) =>
    spawnSync(process.execPath, [...flags, '--input-type=module', '-e', script], { cwd, encoding: 'utf8' });
  const warned = run();
  assert.equal(warned.status, 0, warned.stderr);
  assert.equal(warned.stderr.split('[WK_DEP0001]').length - 1, 1, warned.stderr);
  const silent = run('--no-deprecation');
  assert.equal(silent.status, 0, silent.stderr);
  assert.doesNotMatch(silent.stderr, /WK_DEP/);
});

test('each deprecation warning says what to use instead', () => {
  const script = `
    process.on('warning', ({ code, message }) => console.log(code + ' ' + message));
    import('windows-kill').then(({ default: wk }) => wk({ warmUp: true }));`;
  const cwd = fileURLToPath(new URL('..', import.meta.url));
  const run = spawnSync(process.execPath, ['-e', script], { cwd, encoding: 'utf8' });
  assert.equal(run.status, 0, run.stderr);
  const upgrade = `https://github.com/ElyDotDev/windows-kill/blob/v${wk.version}/bindings/node/README.md#upgrading-from-03`;
  const removed = `It will be removed in windows-kill 5.0.0. How to upgrade: ${upgrade}`;
  const expected = [
    "WK_DEP0001 require('windows-kill')(options), the 0.3 interface, is deprecated: " +
      `call kill() or killSync() from windows-kill instead. ${removed}`,
    "WK_DEP0002 windows-kill's replaceNodeKill (on by default) replaces process.kill, and is deprecated: " +
      `call kill() or killSync() from windows-kill instead of process.kill. ${removed}`,
    `WK_DEP0003 windows-kill's warmUp option does nothing since 4.0.0. ${removed}`,
  ];
  // Off Windows the factory returns process.kill before it looks at the options.
  assert.deepEqual(run.stdout.trim().split(/\r?\n/), process.platform === 'win32' ? expected : expected.slice(0, 1));
});
