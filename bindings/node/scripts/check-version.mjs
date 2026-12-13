// Fails unless package.json's and src/version.ts's version is the library's, from include/windows_kill.h.
import { readFileSync } from 'node:fs';

const header = readFileSync(new URL('../../../include/windows_kill.h', import.meta.url), 'utf8');
const part = (name) => {
  const m = new RegExp(`^#define WK_VERSION_${name} +(\\S+)`, 'm').exec(header);
  if (!m) throw new Error(`WK_VERSION_${name} not found in include/windows_kill.h`);
  return m[1].replace(/^"(.*)"$/, '$1');
};
const prerelease = part('PRERELEASE');
const expected = `${part('MAJOR')}.${part('MINOR')}.${part('PATCH')}${prerelease ? `-${prerelease}` : ''}`;
const actual = /** @type {{ version: string }} */ (
  JSON.parse(readFileSync(new URL('../package.json', import.meta.url), 'utf8'))
).version;
const source = /version = '([^']*)'/.exec(readFileSync(new URL('../src/version.ts', import.meta.url), 'utf8'))?.[1];
let ok = true;
for (const [file, found] of [
  ['package.json', actual],
  ['src/version.ts', source],
]) {
  if (found !== expected) {
    console.error(`bindings/node/${file} has version ${found}; include/windows_kill.h says ${expected}.`);
    ok = false;
  }
}
if (!ok) process.exit(1);
console.log(`version ${actual} matches include/windows_kill.h`);
