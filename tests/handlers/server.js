// The server that the recipes stop. It takes no notice of its stdin's end, as a server that must be signaled does.
// Usage: node server.js [save|close|plain|stubborn]
//   save: on Ctrl+C, saves for a second, then exits; close: on a console close, saves for 6 seconds, then exits;
//   plain: no handler, so Ctrl+C ends it; stubborn: takes Ctrl+C and stays
const fs = require('node:fs');

const mode = process.argv[2] ?? 'save';
const log = (text) => fs.appendFileSync(process.env.PROBE_LOG, text + '\n');
const save = (name, ms) =>
  process.once(name, () => {
    log(name);
    setTimeout(() => {
      log('saved');
      process.exit(0);
    }, ms);
  });

if (mode === 'save') save('SIGINT', 1000);
if (mode === 'close') save('SIGHUP', 6000);
if (mode === 'stubborn') process.on('SIGINT', () => log('SIGINT'));
process.stdin.on('error', () => {}).resume();
setTimeout(() => process.exit(3), 90000);
fs.writeFileSync(process.env.PROBE_LOG + '.ready', '');
