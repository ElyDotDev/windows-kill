// A test process: node-child.js <signals> <depth> <log>
// Logs "<pid> <signal>" to <log> for each listed signal it gets, then exits. With depth > 0 it starts a
// copy of itself (depth - 1) first. It prints "ready <pid>" for each process in its chain, deepest
// first, once all of them have their handlers in place.
import { spawn } from 'node:child_process';
import { appendFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const [signals = 'SIGINT', depthText = '0', log = ''] = process.argv.slice(2);
const depth = Number(depthText);
for (const signal of signals.split(',')) {
  process.on(signal, () => {
    if (log) appendFileSync(log, `${process.pid} ${signal}\n`);
    process.exit(0);
  });
}
setInterval(() => { /* keeps the process running until it is signaled */ }, 1000);

if (depth > 0) {
  const child = spawn(process.execPath, [fileURLToPath(import.meta.url), signals, String(depth - 1), log],
                      { stdio: ['ignore', 'pipe', 'inherit'] });
  let text = '';
  let done = false;
  child.stdout.setEncoding('utf8');
  child.stdout.on('data', (chunk) => {
    text += chunk;
    if (!done && text.split('\n').filter((l) => l.startsWith('ready ')).length >= depth) {
      done = true;
      process.stdout.write(`${text.trim()}\nready ${process.pid}\n`);
    }
  });
} else {
  process.stdout.write(`ready ${process.pid}\n`);
  // Started where its output can't be read (in a console of its own): say so in a file instead.
  if (process.env.WK_READY_FILE) appendFileSync(process.env.WK_READY_FILE, `ready ${process.pid}\n`);
}
