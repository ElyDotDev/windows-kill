// The shared scenarios (tests/vectors/scenarios.json), each a real send through this package's API. They run where
// WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs); elsewhere
// they're skipped, or fail with WK_SCENARIOS_REQUIRED. Each runs the target of its own architecture: a caller of
// another one takes other paths.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { test } from 'node:test';
import * as wk from 'windows-kill';
import './helpers.js'; // names this process in coverage runs

/**
 * A match scenario's variable, made up per run: only its target has it, never this process.
 * @returns {[string, string]}
 */
function variable() {
  return [`WK_SCENARIO_${process.pid}_${randomBytes(4).toString('hex')}`, randomBytes(8).toString('hex')];
}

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
const wow64 = 'PROCESSOR_ARCHITEW6432' in process.env; // a 32-bit Node.js on 64-bit Windows
const { scenarios } = /** @type {{ scenarios: Scenario[] }} */ (
  JSON.parse(readFileSync(new URL('../../../tests/vectors/scenarios.json', import.meta.url), 'utf8'))
);

/**
 * The target's PID; with `variable`, the target has it too (and its console's host).
 * @param {string} mode
 * @param {[string, string]} [variable]
 */
function start(mode, variable) {
  assert.ok(target, 'WK_SCENARIO_TARGETS is not set');
  const env = variable ? { ...process.env, [variable[0]]: variable[1] } : undefined;
  const run = spawnSync(target, [mode], { encoding: 'utf8', timeout: 60000, env });
  assert.equal(run.status, 0, run.stderr);
  return Number(run.stdout.trim());
}

const skip = !target && !process.env.WK_SCENARIOS_REQUIRED && 'WK_SCENARIO_TARGETS is not set';

// No clean-up: a target left running ends by itself within 60 s, and a PID may be another process's by then.
for (const s of scenarios) {
  test(`scenario ${s.name}`, { skip, timeout: 120000 }, async () => {
    const env = variable();
    const pid = start(s.target, s.call === 'match' ? env : undefined);
    if (s.call === 'exists') {
      assert.equal(wk.exists(pid), s.exists);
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
    if (s.call === 'match') {
      const found = await wk.killMatching({ envName: env[0], envValue: env[1], all: true }, s.signal, options);
      if (wow64 && 'wow64' in s) {
        assert.equal(found.listStatus, s.wow64, JSON.stringify(found));
        return;
      }
      assert.equal(found.listStatus, s.status, JSON.stringify(found));
      assert.equal(found.ok, s.ok);
      assert.deepEqual(
        found.processes.map((p) => p.pid),
        [pid],
        JSON.stringify(found),
      ); // the target, not its console's host
      assert.ok(
        found.processes.every((p) => p.ok && p.exited === true),
        JSON.stringify(found),
      );
      return;
    }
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

const cliJs = fileURLToPath(new URL('../dist/cli.js', import.meta.url));

/**
 * The scenario as the command's arguments, as tests/scenarios.ps1 writes them for windows-kill.exe.
 * @param {Scenario} s
 * @param {number} pid
 * @param {[string, string]} env a match's variable
 */
function cliArgs(s, pid, env) {
  const args = ['--json', s.call === 'exists' ? '-0' : `-${s.signal}`];
  if (s.signal === 'SIGKILL') args.push('--allow-terminate');
  if (s.call === 'tree') args.push(s.descendants_only ? '--descendants-only' : '--tree');
  if (s.wait_ms !== undefined) args.push(`--wait=${s.wait_ms}`);
  if (s.force_after_ms !== undefined) args.push(`--force-after=${s.force_after_ms}`);
  if (s.methods) args.push(`--method=${s.methods}`);
  if (s.break_if_ctrl_c_ignored) args.push('--break-if-ctrl-c-ignored');
  return s.call === 'match' ? [...args, `--env=${env[0]}=${env[1]}`, '--all'] : [...args, String(pid)];
}

// The windows-kill command exits as windows-kill.exe does (cli_exit). It is the exe's own source, so this checks the
// build, not the logic.
for (const s of scenarios.filter((s) => 'cli_exit' in s && !(wow64 && 'wow64' in s))) {
  test(`scenario ${s.name} through the command`, { skip, timeout: 120000 }, () => {
    const env = variable();
    const args = cliArgs(s, start(s.target, s.call === 'match' ? env : undefined), env);
    const run = spawnSync(process.execPath, [cliJs, ...args], { encoding: 'utf8', timeout: 60000 });
    assert.equal(run.status, s.cli_exit, `${args.join(' ')}: ${run.stdout}${run.stderr}`);
  });
}
