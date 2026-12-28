// Sends Ctrl+C to the PID given, by the helper alone, and waits up to 5 s for it to exit, with the package from the
// folder given. Usage: node probe.cjs <folder holding windows-kill> <pid>
// Exits with 0 only if the helper delivered it and the process exited.
const path = require('node:path');
const wk = require(path.join(process.argv[2], 'windows-kill'));

wk.kill(Number(process.argv[3]), 'SIGINT', { methods: ['helper'], wait: 5000, reject: false }).then((r) => {
  console.log(`status=${r.status} method=${r.method} exited=${r.exited}`);
  process.exit(r.method === 'helper' && r.exited ? 0 : 1);
});
