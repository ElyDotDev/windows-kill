// A shell session as an agent keeps one: PowerShell or Python reading commands from a pipe. It sets a variable,
// starts a command that would run for a minute, sends the recipe's windows-kill line to the session, and asks for the
// variable again.
// Usage: node session.mjs "<windows-kill's arguments>" powershell|python <command> [args...]
import { execFile, spawn } from 'node:child_process';
import { appendFileSync, openSync } from 'node:fs';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';

const [send, language, ...command] = process.argv.slice(2);
const log = (text) => appendFileSync(process.env.PROBE_LOG, text + '\n');
const [state, long, ask, quit] = {
  powershell: ['$state = 42', "'sleeping'; Start-Sleep 60; 'slept to the end'", '"state=$state"', 'exit 7'],
  python: [
    'import time; state = 42',
    "print('sleeping', flush=True); time.sleep(60); print('slept to the end')",
    "print(f'state={state}', flush=True)",
    'raise SystemExit(7)',
  ],
}[language];

const stderr = openSync(process.env.PROBE_LOG + '.stderr', 'a');
const child = spawn(command[0], command.slice(1), { stdio: ['pipe', 'pipe', stderr] });
let out = '';
child.stdout.setEncoding('utf8').on('data', (chunk) => (out += chunk));
child.stdin.on('error', () => {}); // a session that has exited
const exited = new Promise((resolve) => child.once('exit', (code) => resolve(code)));
exited.then((code) => log('exited ' + code));
const write = (line) => child.stdin.write(line + '\n');
const seen = async (text, ms) => {
  for (const end = Date.now() + ms; Date.now() < end; await sleep(50)) if (out.includes(text)) return true;
  return false;
};

write(state);
write(long);
if (await seen('sleeping', 20000)) {
  await sleep(500);
  const wk = fileURLToPath(new URL('windows-kill.exe', import.meta.url));
  const code = await new Promise((resolve) =>
    execFile(wk, [...send.split(' '), String(child.pid)], (error) => resolve(error ? error.code : 0)),
  );
  log('windows-kill ' + code);
  write(ask);
  log((await seen('state=', 10000)) ? out.match(/state=\S*/)[0] : 'no answer within 10 s');
  if (out.includes('slept to the end')) log('slept to the end');
  write(quit);
} else {
  log('the command never started');
}
await Promise.race([exited, sleep(10000)]);
process.exit(0); // whatever is left is run.ps1's to find
