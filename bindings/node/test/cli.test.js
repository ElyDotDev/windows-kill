// The package's windows-kill command (src/cli.ts, package.json "bin"). Off Windows it refuses. On Windows it is
// windows-kill.exe's command line inside the addon: compared with the real exe where WK_CLI_EXE names it (CI's Windows
// jobs; with WK_CLI_REQUIRED, a missing exe fails), and run through npm's windows-kill.cmd for the shared scenarios.
// The command runs only as a child process: it turns on the debug privilege in its process, as the exe does. It gets
// only PIDs no process has, or processes the tests started.
import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { closeSync, cpSync, existsSync, openSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath, pathToFileURL } from 'node:url';
import * as wk from 'windows-kill';
import { cleanup, noSuchPid, scratch, started, startReady, targetEnv } from './helpers.js';

const windows = process.platform === 'win32';
const root = fileURLToPath(new URL('..', import.meta.url));
const cliJs = join(root, 'dist', 'cli.js');
const fixture = (/** @type {string} */ name) => fileURLToPath(new URL(`./fixtures/${name}`, import.meta.url));
const exe = process.env.WK_CLI_EXE;
const noExe = !exe && !process.env.WK_CLI_REQUIRED && 'WK_CLI_EXE is not set';
const targets = process.env.WK_SCENARIO_TARGETS;
const noTargets = !targets && !process.env.WK_SCENARIOS_REQUIRED && 'WK_SCENARIO_TARGETS is not set';
const options = { skip: !windows, timeout: 300000 };

// Calls that send nothing: help, version, usage errors, and PIDs no process has.
const N = String(noSuchPid);
const calls = [
  ['-h'],
  ['--version'],
  ['-l'],
  ['-l', '--json'],
  [],
  ['-SIGBOGUS', N],
  ['-1', N],
  ['-21'],
  ['-SIGINT'],
  ['-SIGINT', '5'],
  ['-SIGINT', 'x1'],
  ['--wait=abc', '-SIGINT', N],
  ['--explain', '--wait=5', '-SIGINT', N],
  ['-SIGINT', N],
  ['--json', '-SIGINT', N],
  ['--json', '-0', N],
  ['--json', '-0', '--wait=30s', '--tree', N],
  ['--explain', '-SIGINT', N],
  ['--json', '--explain', '-SIGINT', N],
  ['--json', '--tree', '-SIGINT', N],
  ['--ok-if-missing', '-SIGINT', N],
  ['--ok-if-missing', '--json', '-SIGINT', N],
  ['--ok-if-missing', '-0', N],
  ['--escalate=INT:2s,BREAK:3s,KILL', '--allow-terminate', '--json', N],
  ['--escalate=INT:2s,KILL', N],
  ['--json', '--explain', '-int', N],
  ['--json', '--explain', '-s', 'SigBreak', N],
  ['--json', '-s', '0', N],
  ['-s', '21', N],
  ['-s', '3', N],
  ['-s'],
];

/** The npm that runs this test, or the one next to this node. */
function npmCli() {
  const told = process.env.npm_execpath;
  if (told?.endsWith('npm-cli.js')) return told;
  const bin = dirname(process.execPath);
  const found = [
    join(bin, 'node_modules/npm/bin/npm-cli.js'),
    join(bin, '../lib/node_modules/npm/bin/npm-cli.js'),
  ].find((f) => existsSync(f));
  assert.ok(found, `no npm next to ${process.execPath}`);
  return found;
}

/** @param {string[]} args @param {string} [cwd] */
function npm(args, cwd = root) {
  const run = spawnSync(process.execPath, [npmCli(), ...args], { cwd, encoding: 'utf8', timeout: 240000 });
  assert.equal(run.status, 0, `npm ${args.join(' ')}: ${run.stderr}`);
  return run.stdout;
}

/** @type {string | undefined} */
let shim;
/** npm's windows-kill.cmd, of the packed package installed in a project of its own. */
function installed() {
  if (shim !== undefined) return shim;
  const dir = scratch();
  const [packed] = /** @type {{ filename: string }[]} */ (
    JSON.parse(npm(['pack', '--json', '--pack-destination', dir]))
  );
  assert.ok(packed);
  writeFileSync(join(dir, 'package.json'), '{ "name": "wk-cli-test", "private": true }\n');
  npm(['install', '--no-audit', '--no-fund', '--ignore-scripts', join(dir, packed.filename)], dir);
  shim = join(dir, 'node_modules', '.bin', 'windows-kill.cmd');
  assert.ok(existsSync(shim), shim);
  return shim;
}

/**
 * Runs a program as the command line, with stdout and stderr through pipes, or to one file.
 * @param {string} program dist/cli.js, a .cmd shim or an exe
 * @param {string[]} args
 * @param {boolean} [toFile]
 */
function run(program, args, toFile = false) {
  const [command, line, verbatim] = program.endsWith('.js')
    ? [process.execPath, [program, ...args], false]
    : program.endsWith('.cmd') // only through cmd.exe; every argument here is plain ASCII, with no space
      ? ['cmd.exe', ['/d', '/s', '/c', `""${program}" ${args.join(' ')}"`], true]
      : [program, args, false];
  const file = toFile ? join(scratch(), 'out.txt') : '';
  const fd = toFile ? openSync(file, 'w') : 'pipe';
  const result = spawnSync(command, line, {
    encoding: 'utf8',
    stdio: ['ignore', fd, fd],
    windowsVerbatimArguments: verbatim,
    windowsHide: true,
    timeout: 60000,
  });
  if (typeof fd === 'number') closeSync(fd);
  return {
    status: result.status,
    stdout: toFile ? readFileSync(file, 'utf8') : result.stdout,
    stderr: toFile ? '' : result.stderr,
  };
}

/** @param {string} program */
function sameAsExe(program) {
  assert.ok(exe, 'WK_CLI_EXE is not set');
  for (const args of calls) {
    for (const toFile of [false, true]) {
      assert.deepEqual(
        run(program, args, toFile),
        run(exe, args, toFile),
        `${args.join(' ')}${toFile ? ' > file' : ''}`,
      );
    }
  }
}

test('off Windows, the command refuses, whatever the arguments', { skip: windows }, () => {
  for (const args of [[], ['-h'], ['--version'], ['-SIGINT', N]]) {
    const r = spawnSync(process.execPath, [cliJs, ...args], { encoding: 'utf8' });
    assert.equal(r.status, 1);
    assert.equal(r.stdout, '');
    assert.equal(r.stderr, 'windows-kill: this command works on Windows only. Here, use kill.\n');
  }
});

test('the packed package has the command', { timeout: 300000 }, () => {
  const pkg = /** @type {{ bin?: unknown }} */ (JSON.parse(readFileSync(join(root, 'package.json'), 'utf8')));
  assert.deepEqual(pkg.bin, { 'windows-kill': 'dist/cli.js' });
  // npm's shims read this line; without it, Windows opens the file with whatever program .js belongs to.
  assert.ok(readFileSync(cliJs, 'utf8').startsWith('#!/usr/bin/env node\n'));
  const [packed] = /** @type {{ files: { path: string }[] }[]} */ (JSON.parse(npm(['pack', '--dry-run', '--json'])));
  assert.ok(packed?.files.some((f) => f.path === 'dist/cli.js'));
});

test('the command says its version, and refuses a bad PID', options, () => {
  const version = run(cliJs, ['--version']);
  assert.equal(version.status, 0);
  assert.match(version.stdout, new RegExp(`^Windows Kill ${wk.version.replaceAll('.', '\\.')}\\r?\\n`));
  assert.equal(run(cliJs, ['-SIGINT', '5']).status, 1); // a usage error, as the exe says
  const missing = run(cliJs, ['--json', '-SIGINT', N]);
  assert.equal(missing.status, 3);
  assert.equal(/** @type {{ ok: boolean }} */ (JSON.parse(missing.stdout)).ok, false);
  const fine = run(cliJs, ['--json', '--ok-if-missing', '-SIGINT', N]);
  assert.equal(fine.status, 0); // the exit code alone changes
  assert.equal(fine.stdout, missing.stdout);
  assert.equal(run(cliJs, ['--ok-if-missing', '-0', N]).status, 1);
  // Node.js hands an argument that isn't valid UTF-16 on as U+FFFD; the exe refuses the argument itself.
  const bad = run(cliJs, ['-SIGINT', '\uFFFD']);
  assert.equal(bad.status, 1);
  assert.match(bad.stderr, /^Argument 2 is not valid UTF-16\. Use -h for help\.\r?\n$/);
  // A timer from a preloaded module doesn't keep it running.
  const preload = pathToFileURL(fixture('cli-preload.js')).href;
  const kept = spawnSync(process.execPath, ['--import', preload, cliJs, '--version'], {
    encoding: 'utf8',
    timeout: 30000,
  });
  assert.equal(kept.status, 0, kept.error?.message);
});

test('without its addon, the command says why and exits with 7', options, () => {
  const copy = scratch();
  cpSync(join(root, 'dist'), join(copy, 'dist'), { recursive: true });
  cpSync(join(root, 'package.json'), join(copy, 'package.json'));
  const r = run(join(copy, 'dist', 'cli.js'), ['--version']);
  assert.equal(r.status, 7);
  assert.equal(r.stdout, '');
  assert.match(r.stderr, /no prebuilt addon/);
});

test(
  "the command's output and exit codes are the exe's, through a pipe and to a file",
  { ...options, skip: !windows || noExe },
  () => {
    sameAsExe(cliJs);
  },
);

test(
  "the packed package's windows-kill.cmd gives the exe's output and exit codes",
  { ...options, skip: !windows || noExe },
  () => {
    sameAsExe(installed());
  },
);

test(
  "the shared scenarios through the packed package's windows-kill.cmd",
  { ...options, skip: !windows || noTargets },
  () => {
    assert.ok(targets, 'WK_SCENARIO_TARGETS is not set');
    const arch = { ia32: 'x86', arm64: 'arm64' }[process.arch] ?? 'x64';
    const script = fileURLToPath(new URL('../../../tests/scenarios.ps1', import.meta.url));
    const r = spawnSync(
      'powershell.exe',
      [
        '-NoProfile',
        '-NonInteractive',
        '-ExecutionPolicy',
        'Bypass',
        '-File',
        script,
        installed(),
        join(targets, arch, 'wk_scenario_target.exe'),
        // A 32-bit Node on 64-bit Windows runs the command 32-bit: a search by --env is refused there.
        ...(process.arch === 'ia32' && process.env.PROCESSOR_ARCHITEW6432 ? ['-Wow64'] : []),
      ],
      { encoding: 'utf8', timeout: 240000, env: targetEnv() },
    );
    assert.equal(r.status, 0, `${r.stdout}\n${r.stderr}`);
  },
);

test('Ctrl+C ends the command at once while it waits, also with a SIGINT listener preloaded', options, async (t) => {
  // The target takes Ctrl+Break and stays, so the command waits for it.
  const hold =
    "process.on('SIGBREAK',()=>console.log('got SIGBREAK'));console.log('ready '+process.pid);setInterval(()=>{},1000)";
  const { child: target, pids } = await startReady(process.execPath, ['-e', hold], 1);
  t.after(() => {
    cleanup(pids);
  });
  const got = new Promise((resolve) => {
    target.stdout?.on('data', (/** @type {string} */ chunk) => {
      if (chunk.includes('got SIGBREAK')) resolve(undefined);
    });
  });
  // The command in a console of its own (Start-Process), and its exit code. Paths here have no quote.
  const args = `"--import" "${pathToFileURL(fixture('cli-preload.js')).href}" "${cliJs}" -SIGBREAK --wait=60000 ${pids[0]}`;
  const script = `$p = Start-Process -FilePath '${process.execPath}' -ArgumentList '${args}' -PassThru
    $null = $p.Handle
    $p.Id
    $p.WaitForExit()
    $p.ExitCode`;
  const starter = spawn('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', script], {
    stdio: ['ignore', 'pipe', 'inherit'],
    env: targetEnv(),
  });
  let text = '';
  starter.stdout.setEncoding('utf8');
  const lines = () => text.split(/\r?\n/).filter(Boolean);
  const done = new Promise((resolve) => starter.once('exit', resolve));
  starter.stdout.on('data', (chunk) => {
    text += chunk;
  });
  const deadline = Date.now() + 30000;
  while (lines().length === 0 && Date.now() < deadline) await new Promise((resolve) => setTimeout(resolve, 50));
  const pid = Number(lines()[0]);
  assert.ok(pid > 0, text);
  started([pid]);
  t.after(() => {
    cleanup([pid]);
  });
  await got;
  const r = await wk.kill(pid, 'SIGINT', { wait: 10000, reject: false });
  assert.equal(r.ok, true, JSON.stringify(r));
  assert.equal(r.exited, true, 'still running 10 s after Ctrl+C');
  await done;
  assert.equal(Number(lines()[1]) >>> 0, 0xc000013a, text); // STATUS_CONTROL_C_EXIT, as windows-kill.exe ends
  assert.equal(target.exitCode, null, 'the target was left alone');
});

test('a tree that holds the command: the command is left out, and reports', options, () => {
  const r = spawnSync(process.execPath, [fixture('cli-tree-root.js'), cliJs], {
    encoding: 'utf8',
    timeout: 60000,
    env: targetEnv(),
  });
  assert.equal(r.status, 0, r.stderr);
  assert.match(r.stdout, /got SIGBREAK/);
  const line = /^command (\d+) (\d+) (.*)$/m.exec(r.stdout);
  assert.ok(line, r.stdout);
  const [, commandPid, code, json] = line;
  assert.equal(code, '0', r.stdout);
  const { processes } = /** @type {{ processes: { pid: number, ok: boolean }[] }} */ (JSON.parse(json ?? ''));
  assert.deepEqual(
    processes.map((p) => p.pid),
    [r.pid],
  );
  assert.ok(processes.every((p) => p.ok && p.pid !== Number(commandPid)));
});
