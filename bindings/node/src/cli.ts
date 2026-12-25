#!/usr/bin/env node
// The package's windows-kill command (package.json "bin"): windows-kill.exe's command line, built into the addon
// (addon/cli.cpp), so its flags, output and exit codes are the same.
import { loadNative, type Native } from './native.js';

function main(): number {
  if (process.platform !== 'win32') {
    process.stderr.write('windows-kill: this command works on Windows only. Here, use kill.\n');
    return 1;
  }
  let native: Native;
  try {
    native = loadNative();
  } catch (error) {
    process.stderr.write(`${error instanceof Error ? error.message : String(error)}\n`);
    return 7; // a system error, as the command line says
  }
  // With a listener, from a module NODE_OPTIONS preloads, Node.js would take Ctrl+C and Ctrl+Break for itself, and they
  // would do nothing while the command waits. Without one, they end the process at once, as they end windows-kill.exe.
  for (const signal of ['SIGINT', 'SIGBREAK', 'SIGHUP'] as const) process.removeAllListeners(signal);
  // Exits at once: a timer or server that a preloaded module started would keep Node.js running. Nothing is left to
  // write: the addon has flushed the command's output.
  process.exit(native.cli(process.argv.slice(2)));
}

process.exitCode = main();
