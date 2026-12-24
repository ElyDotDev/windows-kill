// Temporary: how often the killTree chain leaves an empty coverage file, with the old targetEnv and the new one.
import { spawn } from 'node:child_process';
import { mkdtempSync, readFileSync, readdirSync, statSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const helpers = readFileSync('test/helpers.js', 'utf8');
const tests = readFileSync('test/windows.test.js', 'utf8');
const swap = (text, from, to) => {
  if (!text.includes(from)) throw new Error(`not found: ${from}`);
  return text.replace(from, to);
};
const fixed = 'return { ...process.env, ...extra, NODE_V8_COVERAGE: undefined };';
const variants = {
  old: swap(helpers, fixed, 'const env = { ...process.env, ...extra }; delete env.NODE_V8_COVERAGE; return env;'),
  new: helpers,
};
const chain = "[childScript, 'SIGINT', '2', log], 3);";
for (const [name, text] of Object.entries(variants)) {
  writeFileSync(`test/helpers-${name}.js`, text);
  writeFileSync(
    `test/windows-${name}.js`,
    swap(swap(tests, './helpers.js', `./helpers-${name}.js`), chain, `${chain}\n  console.log('chain ' + pids);`),
  );
  const count = { runs: 0, failed: 0, files: 0, empty: 0 };
  const roles = {};
  const one = () =>
    new Promise((resolve) => {
      const dir = mkdtempSync(join(tmpdir(), 'wk-cov-'));
      const child = spawn(process.execPath, ['--test-name-pattern=killTree: deepest first', `test/windows-${name}.js`], {
        env: { ...process.env, NODE_V8_COVERAGE: dir },
        stdio: ['ignore', 'pipe', 'inherit'],
      });
      let out = '';
      child.stdout.on('data', (chunk) => (out += chunk));
      child.on('close', (code) => {
        const pids = (/chain ([\d,]+)/.exec(out)?.[1] ?? '').split(',');
        count.runs++;
        if (code !== 0 || pids.length !== 3) {
          count.failed++;
          console.log(out);
        }
        for (const file of readdirSync(dir)) {
          const role = ['deepest', 'middle', 'root'][pids.indexOf(file.split('-')[1])] ?? 'test file';
          roles[role] ??= { files: 0, empty: 0 };
          roles[role].files++;
          count.files++;
          if (statSync(join(dir, file)).size === 0) {
            roles[role].empty++;
            count.empty++;
          }
        }
        resolve();
      });
    });
  let left = 200;
  const started = Date.now();
  await Promise.all(
    Array.from({ length: 4 }, async () => {
      while (left-- > 0) await one();
    }),
  );
  console.log(`RESULT ${name}`, JSON.stringify({ ...count, roles, seconds: (Date.now() - started) / 1000 }));
}
