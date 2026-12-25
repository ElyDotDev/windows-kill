// Preloaded (--import) into the windows-kill command by cli.test.js: a SIGINT listener, as a module that NODE_OPTIONS
// loads could add. Ctrl+C must still end the command at once while it waits.
process.on('SIGINT', () => {
  /* takes Ctrl+C, and does nothing with it */
});
