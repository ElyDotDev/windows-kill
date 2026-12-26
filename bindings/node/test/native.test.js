// Finding and loading the addon (src/native.ts), on every OS: a copy of dist/ next to an addon that is only a stand-in.
import assert from 'node:assert/strict';
import fs, { cpSync, mkdirSync, realpathSync, rmSync, writeFileSync } from 'node:fs';
import Module, { syncBuiltinESMExports } from 'node:module';
import { join, sep } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { addonFile } from '../dist/native.js';
import { version } from '../dist/version.js';
import { scratch } from './helpers.js';

const { _extensions: extensions } =
  /** @type {{ _extensions: Record<'.node', (module: { exports: unknown }, file: string) => void> }} */ (
    /** @type {unknown} */ (Module)
  );

/**
 * loadNative of an installed copy whose addon, if any, says it is `addonVersion`; and the files it loaded.
 * @param {import('node:test').TestContext} t
 * @param {string} [addonVersion]
 * @param {string} [folder] where in the scratch folder it is installed
 */
async function installed(t, addonVersion, folder = '') {
  const root = realpathSync(scratch()); // import() resolves links, and macOS's temporary folder is behind one
  const dir = join(root, folder);
  const loadAddon = extensions['.node'];
  t.after(() => {
    extensions['.node'] = loadAddon;
    rmSync(root, { recursive: true });
  });
  cpSync(fileURLToPath(new URL('../dist', import.meta.url)), join(dir, 'dist'), { recursive: true });
  writeFileSync(join(dir, 'package.json'), '{ "type": "module" }');
  const file = join(dir, 'prebuilds', `win32-${process.arch}`, 'windows_kill.node');
  if (addonVersion !== undefined) {
    mkdirSync(join(file, '..'), { recursive: true });
    writeFileSync(file, '');
  }
  /** @type {string[]} */
  const loaded = [];
  extensions['.node'] = (module, from) => {
    loaded.push(from);
    module.exports = { version: () => addonVersion };
  };
  const { loadNative } = /** @type {typeof import('../dist/native.js')} */ (
    await import(pathToFileURL(join(dir, 'dist', 'native.js')).href)
  );
  return { loadNative, loaded, file };
}

test('an install without the addon for this architecture says which one and where', async (t) => {
  const { loadNative, loaded, file } = await installed(t);
  assert.throws(loadNative, {
    code: 'ERR_WINDOWS_KILL_NO_ADDON',
    message:
      `windows-kill has no prebuilt addon for win32-${process.arch} (looked for ${file}). ` +
      'The package supports x64, ia32 and arm64.',
  });
  assert.deepEqual(loaded, []);
});

test("an addon of another version is refused, each time it's asked for", async (t) => {
  const { loadNative } = await installed(t, '3.9.9');
  for (let i = 0; i < 2; i++) {
    assert.throws(loadNative, {
      code: 'ERR_WINDOWS_KILL_ADDON_VERSION',
      message: `windows-kill: the addon is version 3.9.9 but the package is ${version}; reinstall it.`,
    });
  }
});

test('the addon is loaded and checked once', async (t) => {
  const { loadNative, loaded, file } = await installed(t, version);
  const native = loadNative();
  native.version = () => 'not read again';
  assert.equal(loadNative(), native);
  assert.deepEqual(loaded, [file]);
});

/**
 * node:fs's existsSync as Electron has it: until process.noAsar is set, it also finds what is inside app.asar. Here
 * that is a folder, since Node.js can't read an archive; `inside` is the addon in it.
 * @param {import('node:test').TestContext} t
 * @param {string} inside
 */
function asInElectron(t, inside) {
  const { existsSync } = fs;
  const electron = /** @type {{ noAsar?: boolean }} */ (/** @type {unknown} */ (process));
  t.after(() => {
    fs.existsSync = existsSync;
    syncBuiltinESMExports();
    delete electron.noAsar;
  });
  fs.existsSync = (path) => (path === inside ? electron.noAsar !== true : existsSync(path));
  syncBuiltinESMExports();
}

const inAsar = join('my.asar', 'app.asar', 'node_modules', 'windows-kill');

test('an addon inside an .asar is refused, not loaded from the copy Electron would make', async (t) => {
  const { loadNative, loaded, file } = await installed(t, version, inAsar);
  asInElectron(t, file);
  const unpacked = file.replace(`app.asar${sep}`, `app.asar.unpacked${sep}`);
  assert.throws(loadNative, (/** @type {Error & { code?: string }} */ error) => {
    assert.equal(error.code, 'ERR_WINDOWS_KILL_ADDON_IN_ASAR');
    assert.ok(error.message.includes(`(looked for ${unpacked})`), error.message);
    assert.match(error.message, /"asarUnpack": \["\*\*\/node_modules\/windows-kill\/prebuilds\/\*\*"\]/);
    return true;
  });
  assert.deepEqual(loaded, []);
  assert.equal(/** @type {{ noAsar?: boolean }} */ (/** @type {unknown} */ (process)).noAsar, undefined);
});

test('an addon unpacked from an .asar is loaded from the unpacked folder', async (t) => {
  const { loadNative, loaded, file } = await installed(t, version, inAsar);
  asInElectron(t, file);
  const unpacked = file.replace(`app.asar${sep}`, `app.asar.unpacked${sep}`);
  mkdirSync(join(unpacked, '..'), { recursive: true });
  writeFileSync(unpacked, '');
  assert.equal(loadNative().version(), version);
  assert.deepEqual(loaded, [unpacked]);
});

test('which file is loaded: the one on the disk, else the unpacked one, else none', (t) => {
  const root = scratch();
  t.after(() => {
    rmSync(root, { recursive: true });
  });
  const file = join(root, 'my.asar', 'app.asar', 'windows_kill.node');
  const unpacked = join(root, 'my.asar', 'app.asar.unpacked', 'windows_kill.node');
  const electron = /** @type {{ noAsar?: boolean }} */ (/** @type {unknown} */ (process));
  assert.throws(() => addonFile(file), { code: 'ERR_WINDOWS_KILL_NO_ADDON' });
  asInElectron(t, file);
  assert.throws(() => addonFile(file), { code: 'ERR_WINDOWS_KILL_ADDON_IN_ASAR' });
  mkdirSync(join(unpacked, '..'), { recursive: true });
  writeFileSync(unpacked, '');
  assert.equal(addonFile(file), unpacked);
  electron.noAsar = true; // the app has turned Electron's .asar support off
  assert.equal(addonFile(file), unpacked);
  assert.equal(electron.noAsar, true, "the app's own setting is kept");
});

test('a folder that is only named .asar is a folder', async (t) => {
  const { loadNative, loaded, file } = await installed(t, version, inAsar);
  assert.equal(loadNative().version(), version);
  assert.deepEqual(loaded, [file]);
});
