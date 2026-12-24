// Runs a JavaScript recipe of docs/recipes.md, as written there, against a child that it starts itself.
// Usage: node recipe.mjs <recipes.md> <start of the recipe's heading> [command [args...]]
// Without a command, the recipe starts its own child.
import { spawn } from 'node:child_process';
import { appendFileSync, existsSync, openSync, readFileSync, writeFileSync } from 'node:fs';
import { setTimeout as sleep } from 'node:timers/promises';

const [doc, heading, ...command] = process.argv.slice(2);
const log = (text) => appendFileSync(process.env.PROBE_LOG, text + '\n');

try {
  const section = readFileSync(doc, 'utf8')
    .split('\n## ')
    .find((s) => s.startsWith(heading));
  let code = section.match(/```js\n(.*?)```/s)[1];
  const wait = '// ... wait until the server is ready ...';
  if (command.length === 0 && !code.includes(wait)) throw new Error('the recipe no longer has the line: ' + wait);
  code = code.replace(wait, 'await globalThis.ready();');

  // An MCP server talks over its pipes, and answers "initialize" when it's ready. The others write a file.
  globalThis.ready = async (answer) => {
    const file = async () => {
      while (!existsSync(process.env.PROBE_LOG + '.ready')) await sleep(100);
    };
    await Promise.race([file(), ...(answer ? [answer] : [])]);
    await sleep(500);
  };
  if (command.length > 0) {
    const pipes = heading.startsWith('Stop an MCP server');
    const cwd = process.env.PROBE_CWD || undefined;
    // Its stderr goes to a file next to the log: the only trace of a server that never answers.
    const stdio = pipes ? ['pipe', 'pipe', openSync(process.env.PROBE_LOG + '.stderr', 'a')] : 'inherit';
    const child = spawn(command[0], command.slice(1), { cwd, stdio });
    child.once('exit', (exit) => log('root exited ' + exit));
    if (pipes) {
      const params = { protocolVersion: '2025-06-18', capabilities: {}, clientInfo: { name: 'probe', version: '0' } };
      child.stdin.write(JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'initialize', params }) + '\n');
      const answer = new Promise((resolve, reject) => {
        let text = '';
        child.stdout.setEncoding('utf8').on('data', (chunk) => {
          text += chunk;
          if (text.includes('"serverInfo"')) resolve();
        });
        child.once('exit', () => reject(new Error('exited before an MCP answer: ' + text)));
      }).then(() => log('MCP server answered'));
      await globalThis.ready(answer);
    } else {
      await globalThis.ready();
    }
    globalThis.child = child;
  }
  // Next to this file, so that the recipe's `import ... from 'windows-kill'` finds the package.
  const file = new URL(`recipe-${process.pid}.tmp.mjs`, import.meta.url);
  writeFileSync(file, code);
  await import(file);
  log('recipe done');
} catch (error) {
  log('recipe failed: ' + error);
}
process.exit(0); // whatever the recipe left running is run.ps1's to find
