// Fails unless prebuilds/ holds every architecture's addon and helpers, each built for the right
// machine (the PE header's Machine field). Run before packing: npm stage publish of a .tgz runs no
// lifecycle scripts, so the release workflow runs this itself.
import { existsSync, readdirSync, readFileSync } from 'node:fs';

const X64 = 0x8664;
const X86 = 0x014c;
const ARM64 = 0xaa64;
/** @type {Record<string, [number, string[]]>} */
const want = {
  x64: [X64, ['windows_kill.node', 'wk-helper-x64.exe', 'wk-helper-x86.exe']],
  ia32: [X86, ['windows_kill.node', 'wk-helper-x86.exe']],
  arm64: [ARM64, ['windows_kill.node', 'wk-helper-arm64.exe']],
};

let ok = true;
// Everything in prebuilds/ ships: refuse what isn't listed here (a .pdb, say).
const prebuilds = new URL('../prebuilds/', import.meta.url);
for (const dir of existsSync(prebuilds) ? readdirSync(prebuilds) : []) {
  const files = dir.startsWith('win32-') ? want[dir.slice(6)]?.[1] : undefined;
  const extra =
    files === undefined ? [''] : readdirSync(new URL(`${dir}/`, prebuilds)).filter((f) => !files.includes(f));
  for (const file of extra) {
    console.error(`prebuilds/${dir}/${file} is not part of the package`);
    ok = false;
  }
}
for (const [arch, [machine, files]] of Object.entries(want)) {
  for (const file of files) {
    const url = new URL(`../prebuilds/win32-${arch}/${file}`, import.meta.url);
    if (!existsSync(url)) {
      console.error(`missing prebuilds/win32-${arch}/${file}`);
      ok = false;
      continue;
    }
    const pe = readFileSync(url);
    const header = pe.length >= 0x40 ? pe.readUInt32LE(0x3c) : -1;
    const valid =
      pe.length >= 0x40 &&
      pe.toString('latin1', 0, 2) === 'MZ' &&
      header + 6 <= pe.length &&
      pe.toString('latin1', header, header + 4) === 'PE\0\0';
    if (!valid) {
      console.error(`prebuilds/win32-${arch}/${file} is not a Windows executable`);
      ok = false;
      continue;
    }
    const found = pe.readUInt16LE(header + 4);
    const expected = file === 'wk-helper-x86.exe' ? X86 : machine;
    if (found !== expected) {
      console.error(
        `prebuilds/win32-${arch}/${file} is built for machine 0x${found.toString(16)}, ` +
          `not 0x${expected.toString(16)}`,
      );
      ok = false;
    }
  }
}
if (!ok) process.exit(1);
console.log('prebuilds: x64, ia32 and arm64 complete');
