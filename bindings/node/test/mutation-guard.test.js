// The mutation run's guard (mutation/guard.js), over an addon and a process.kill that only note what reaches them.
import assert from 'node:assert/strict';
import Module from 'node:module';
import test from 'node:test';

/** @type {unknown[][]} */
const reached = [];
/** @param {string} name */
const note =
  (name) =>
  /** @param {unknown[]} args */
  (...args) => {
    reached.push([name, ...args]);
    return true;
  };
process.kill = note('kill');
const { _extensions: extensions } =
  /** @type {{ _extensions: Record<'.node', (module: { exports: unknown }, file: string) => void> }} */ (
    /** @type {unknown} */ (Module)
  );
extensions['.node'] = (module) => {
  module.exports = {
    send: note('send'),
    tree: note('tree'),
    stopService: note('stopService'),
    cli: note('cli'),
    other: 1,
  };
};
await import('./mutation/guard.js');
/** @typedef {(...args: unknown[]) => unknown} Call */
const loaded = { exports: /** @type {Record<'send' | 'tree' | 'stopService' | 'cli', Call>} */ ({}) };
extensions['.node'](loaded, 'windows_kill.node');
const addon = loaded.exports;

test('the mutation guard refuses a process the tests did not start', () => {
  process.env.WK_STARTED_PIDS = ' 400 ';
  for (const call of [addon.send, addon.tree]) {
    for (const pid of [4, 0, -1, -400, 40, 4000, 4.5, 2 ** 32 + 4, NaN, '', '400', undefined]) {
      assert.throws(() => call(pid, 1, 1, 0), /mutation guard/, String(pid));
    }
    for (const flags of [0x10, 0x11, -1, undefined]) {
      assert.throws(() => call(400, 1, 1, flags), /mutation guard/, String(flags));
    }
  }
  assert.throws(() => addon.stopService('Spooler'), /mutation guard/);
  for (const args of [
    ['-SIGINT', '4'],
    ['-0', '4'],
    ['--tree', '-SIGKILL', '--allow-terminate', '0'],
    ['-SIGINT', '400', '4000'],
    ['-SIGINT', '00400', '8'],
    ['--allow-console-wide', '-SIGINT', '400'],
    ['--allow-console-wide=1', '-SIGINT', '400'],
    ['--service=Spooler'],
    ['--service', 'Spooler'],
    ['-SIGINT', '4\0'],
    ['-SIGINT', '400\0' + '4'],
    '-SIGINT 4',
    [['-SIGINT', '4']],
    ['-SIGINT', 4],
    undefined,
  ]) {
    assert.throws(() => addon.cli(args), /mutation guard/, String(args));
  }
  for (const pid of [4, 5, 0, -400, 2 ** 32 + 5, process.pid, process.ppid]) {
    assert.throws(() => process.kill(pid), /mutation guard/, String(pid));
    assert.throws(() => process.kill(pid, 'SIGKILL'), /mutation guard/, String(pid));
  }
  assert.deepEqual(reached, []);

  addon.send(400, 1, 1, 1);
  addon.send(0x3ffffffc, 1, 1, 0);
  addon.tree(5, 1, 1, 0);
  addon.stopService('wk-no-such-service-here');
  process.kill(400, 'SIGKILL');
  process.kill(process.pid, 0);
  addon.cli(['--json', '-SIGINT', '400']);
  addon.cli(['-SIGINT', String(0x3ffffffc), '-h', '--version', '--wait=5000', '5']);
  addon.cli([]);
  assert.equal(reached.length, 9);
});
