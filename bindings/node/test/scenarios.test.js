// The shared scenarios (tests/vectors/scenarios.json), each a real send through this package's API. They run where
// WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs); elsewhere
// they're skipped, or fail with WK_SCENARIOS_REQUIRED. Each runs the target of its own architecture: a caller of
// another one takes other paths.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';
import * as wk from 'windows-kill';
import './helpers.js'; // names this process in coverage runs

/**
 * @typedef {{
 *   name: string, target: string, call: string, signal: import('windows-kill').WindowsSignal,
 *   wait_ms?: number, force_after_ms?: number, methods?: string, break_if_ctrl_c_ignored?: boolean,
 *   descendants_only?: boolean, ok?: boolean, count?: number, exists?: boolean,
 * } & Record<string, unknown>} Scenario
 */

const targets = process.env.WK_SCENARIO_TARGETS;
const arch = { ia32: 'x86', arm64: 'arm64' }[process.arch] ?? 'x64';
const target = targets && join(targets, arch, 'wk_scenario_target.exe');
const { scenarios } = /** @type {{ scenarios: Scenario[] }} */ (
  JSON.parse(readFileSync(new URL('../../../tests/vectors/scenarios.json', import.meta.url), 'utf8'))
);

/** @param {string} mode */
function start(mode) {
  assert.ok(target, 'WK_SCENARIO_TARGETS is not set');
  const run = spawnSync(target, [mode], { encoding: 'utf8', timeout: 60000 });
  assert.equal(run.status, 0, run.stderr);
  return Number(run.stdout.trim());
}

const skip = !target && !process.env.WK_SCENARIOS_REQUIRED && 'WK_SCENARIO_TARGETS is not set';

// No clean-up: a target left running ends by itself within 60 s, and a PID may be another process's by then.
for (const s of scenarios) {
  test(`scenario ${s.name}`, { skip, timeout: 120000 }, async () => {
    const pid = start(s.target);
    if (s.call === 'exists') {
      assert.equal(wk.killSync(pid, 0, { reject: false }).ok, s.exists);
      return;
    }
    /** @type {import('windows-kill').KillTreeOptions} */
    const options = {
      reject: false,
      wait: s.wait_ms,
      forceAfter: s.force_after_ms,
      methods: /** @type {import('windows-kill').KillMethod[] | undefined} */ (s.methods?.split(',')),
      breakIfCtrlCIgnored: s.break_if_ctrl_c_ignored === true,
    };
    if (s.call === 'tree') {
      const tree = await wk.killTree(pid, s.signal, { ...options, descendantsOnly: s.descendants_only === true });
      assert.equal(tree.ok, s.ok);
      assert.equal(tree.processes.length, s.count);
      assert.ok(
        tree.processes.every((p) => p.ok && p.exited === true),
        JSON.stringify(tree),
      );
      return;
    }
    const r = await wk.kill(pid, s.signal, options);
    /** @type {Record<string, unknown>} */
    const actual = {
      ok: r.ok,
      status: r.status,
      method: r.method,
      exited: r.exited ?? null,
      forced: r.forced,
      ctrl_c_ignored: r.ctrlCIgnored,
      sent_break: r.sentBreak,
    };
    for (const [key, value] of Object.entries(actual)) {
      if (key in s) assert.equal(value, s[key], `${key}: ${JSON.stringify(r)}`);
    }
  });
}
