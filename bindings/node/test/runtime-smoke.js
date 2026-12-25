// A smoke test for other runtimes, run by CI from an app that installed the packed package: Bun,
// Electron's main process, and a packaged Electron app (asar, with the prebuilds unpacked). Windows only.
// windows-kill loads through import and require(), and sends SIGINT to a Node.js process twice: with the
// default methods, and with the helper method, so a helper program runs from where the package is
// installed (app.asar.unpacked in the packaged app). Prints each check; exits 1 if any failed.
// WK_SMOKE_ASAR says how the packaged app was packed again: 'packed', with nothing unpacked, where the package must
// refuse to load its addon; or 'addon-only', with the .node file unpacked and not the helpers.
import { spawn } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, writeFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { kill, version } from 'windows-kill';

const runtime = 'Bun' in globalThis ? 'Bun' : process.versions.electron === undefined ? 'Node.js' : 'Electron';
setTimeout(() => {
  console.log('FAIL: timed out');
  process.exit(1);
}, 90000).unref();

const dir = mkdtempSync(join(tmpdir(), 'wk-smoke-'));
const childScript = join(dir, 'child.js');
writeFileSync(
  childScript,
  `
const fs = require('node:fs');
const [ready, log] = process.argv.slice(2);
process.on('SIGINT', () => { fs.writeFileSync(log, 'SIGINT'); process.exit(0); });
setInterval(() => {}, 1000);
fs.writeFileSync(ready, String(process.pid));
`,
);

/**
 * Starts a Node.js process (node from PATH: process.execPath is the runtime under test) and resolves its
 * PID and log file once it is ready.
 * @param {string} name
 * @param {boolean} ownConsole in a console of its own (through cmd's start), for the helper method
 */
async function startChild(name, ownConsole) {
  const ready = join(dir, `${name}.ready`);
  const log = join(dir, `${name}.log`);
  if (ownConsole) {
    spawn('cmd.exe', [`/d /c start "" node "${childScript}" "${ready}" "${log}"`], {
      windowsVerbatimArguments: true,
      stdio: 'ignore',
    });
  } else {
    spawn('node', [childScript, ready, log], { stdio: 'ignore' });
  }
  // The file can exist before its PID is written.
  const told = () => (existsSync(ready) ? readFileSync(ready, 'utf8') : '');
  for (let i = 0; i < 300 && told() === ''; i++) {
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
  if (told() === '') throw new Error(`the target of '${name}' wrote no PID within 30 s`);
  return { pid: Number(told()), log };
}

/** @type {string[]} */
const failed = [];
/**
 * @param {string} name
 * @param {() => unknown} run returns (or resolves) true when it passed
 */
async function check(name, run) {
  try {
    const result = await run();
    console.log(`${result === true ? 'ok' : 'FAIL'}: ${name}${result === true ? '' : ` (${String(result)})`}`);
    if (result !== true) failed.push(name);
  } catch (error) {
    console.log(`FAIL: ${name}: ${error instanceof Error ? error.stack : String(error)}`);
    failed.push(name);
  }
}

console.log(
  `windows-kill ${version} on ${runtime} ${process.versions.bun ?? process.versions.electron ?? process.version}`,
  process.arch,
);
await check('require() returns the package', () => {
  const required = /** @type {unknown} */ (createRequire(import.meta.url)('windows-kill'));
  return (
    (typeof required === 'function' && /** @type {{ kill?: unknown }} */ (required).kill === kill) ||
    `got ${typeof required}`
  );
});
const asar = process.env.WK_SMOKE_ASAR;
if (asar === 'packed') {
  const legacy = /** @type {(options: object) => unknown} */ (createRequire(import.meta.url)('windows-kill'));
  for (const [name, load] of /** @type {const} */ ([
    ['kill()', () => kill(0x3ffffffc, 0)], // a PID that no process has, and signal 0, which sends nothing
    ['the 0.3 interface', () => legacy({ replaceNodeKill: false })],
  ])) {
    await check(`${name} refuses an addon inside the .asar`, async () => {
      try {
        await load();
        return 'it loaded';
      } catch (error) {
        const { code } = /** @type {{ code?: unknown }} */ (error);
        return code === 'ERR_WINDOWS_KILL_ADDON_IN_ASAR' || String(error);
      }
    });
  }
}
if (asar === 'addon-only') {
  await check('SIGINT, helper method, without the helpers: not sent', async () => {
    const { pid } = await startChild('no-helper', true);
    const result = await kill(pid, 'SIGINT', { methods: ['helper'], reject: false });
    await kill(pid, 'SIGKILL', { wait: 15000 });
    return (!result.ok && result.reason === 'helper-missing') || `${result.status}, ${String(result.reason)}`;
  });
}
for (const [name, options] of /** @type {const} */ ([
  ['default methods', {}],
  ['helper method', { methods: ['helper'] }],
])) {
  if (asar === 'packed' || (asar === 'addon-only' && name === 'helper method')) continue;
  await check(`SIGINT, ${name}`, async () => {
    const { pid, log } = await startChild(name.replace(' ', '-'), name === 'helper method');
    const result = await kill(pid, 'SIGINT', { ...options, wait: 15000 });
    const logged = existsSync(log) ? readFileSync(log, 'utf8') : '';
    return (
      (result.ok && result.exited === true && logged === 'SIGINT') ||
      `method ${String(result.method)}, exited ${String(result.exited)}, logged '${logged}'`
    );
  });
}
process.exit(failed.length === 0 ? 0 : 1);
