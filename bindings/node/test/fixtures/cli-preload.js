// Preloaded (--import) into the windows-kill command by cli.test.js: a SIGINT listener and a timer, as a module that
// NODE_OPTIONS loads could add. Ctrl+C must still end the command at once while it waits, and it must exit when done.
setInterval(() => {
  /* keeps Node.js running, unless the command exits */
}, 1000);
process.on('SIGINT', () => {
  /* takes Ctrl+C, and does nothing with it */
});
