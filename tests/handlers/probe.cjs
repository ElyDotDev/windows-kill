// Node.js and Electron probe. Usage: node probe.cjs default|handlers, or
// electron probe.cjs default|handlers|refuse|tray (refuse: its window won't close; tray: no visible window)
const fs = require('node:fs');

const mode = process.argv.at(-1);
const log = (text) => fs.appendFileSync(process.env.PROBE_LOG, text + '\n');
// The 15 s count from here, not from the start: Electron can take most of them to start while other probes start too.
const ready = () => {
  fs.writeFileSync(process.env.PROBE_LOG + '.ready', '');
  setTimeout(() => {
    log('slept to the end');
    process.exit(3);
  }, 15000);
};

process.on('exit', () => log('exit event'));
if (mode === 'handlers') {
  for (const name of ['SIGINT', 'SIGBREAK', 'SIGHUP', 'SIGTERM']) {
    process.on(name, () => {
      log(name + ' handler');
      process.exit(0);
    });
  }
}
if (process.versions.electron) {
  const { app, BrowserWindow } = require('electron');
  // A profile of its own: several probes run at once.
  app.setPath('userData', process.env.PROBE_LOG + '.profile');
  for (const name of ['before-quit', 'window-all-closed']) {
    app.on(name, () => {
      log(name);
      if (name === 'window-all-closed') app.quit();
    });
  }
  app.whenReady().then(() => {
    const window = new BrowserWindow({ show: mode !== 'tray', width: 300, height: 200 });
    window.on('close', (event) => {
      log('window close');
      if (mode === 'refuse') event.preventDefault();
    });
    window.on('session-end', () => log('session-end'));
    window.loadURL('about:blank').then(ready);
  });
} else {
  ready();
}
