// What Stryker runs for each mutant (stryker.config.json): the tests, with guard.js in every process. The quick,
// portable ones first: most mutants fail there, and then the real sends of windows.test.js don't run.
import { spawnSync } from 'node:child_process';

const windows = process.platform === 'win32';
if (windows && !process.env.GITHUB_ACTIONS) {
  // The guard can't tell a process the tests started from one that got its PID right after it exited.
  console.error('On Windows, only in CI, on a machine that is thrown away.');
  process.exit(1);
}
const env = { ...process.env, NODE_OPTIONS: `--import ${new URL('guard.js', import.meta.url).href}` };
// Not run: the test that reads the names in dist/, which Stryker rewrites, and the ones that take seconds each (packed:
// the command's tests that pack and install the package).
const skipped = ['result-names.json', 'batch prompt', 'Worker', 'long waits', 'packed'].map(
  (p) => `--test-skip-pattern=${p}`,
);
for (const files of [['portable', 'legacy', 'native', 'properties', 'cli'], windows ? ['windows'] : []]) {
  if (files.length === 0) continue;
  const tests = files.map((f) => `test/${f}.test.js`);
  const run = spawnSync(process.execPath, ['--test', '--test-concurrency=1', ...skipped, ...tests], {
    env,
    stdio: 'inherit',
  });
  if (run.status !== 0) process.exit(1);
}
