// The root of a tree that holds the windows-kill command (cli.test.js): node cli-tree-root.js <dist/cli.js>
// It runs the command with --tree -SIGBREAK on its own PID, so the command is inside the tree it signals. It prints
// "got SIGBREAK" when the signal comes, then "command <pid> <exit code> <output>" once the command has exited.
import { spawn } from 'node:child_process';

process.on('SIGBREAK', () => {
  process.stdout.write('got SIGBREAK\n');
});
// This process is one the test started: the mutation run's guard (mutation/guard.js) lets the command signal it.
const env = { ...process.env, WK_STARTED_PIDS: `${process.env.WK_STARTED_PIDS ?? ''} ${process.pid}` };
const command = spawn(process.execPath, [process.argv[2] ?? '', '--json', '--tree', '-SIGBREAK', String(process.pid)], {
  env,
  stdio: ['ignore', 'pipe', 'inherit'],
});
let output = '';
command.stdout.setEncoding('utf8');
command.stdout.on('data', (chunk) => {
  output += chunk;
});
command.on('close', (code) => {
  process.stdout.write(`command ${command.pid} ${code} ${output.trim()}\n`);
});
