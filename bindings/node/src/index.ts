// windows-kill: process.kill that works on Windows. The v4 API is in kill.ts; the 0.3 interface,
// deprecated, in legacy.ts.
import type * as types from './kill.js';
import {
  exists,
  explain,
  find,
  kill,
  killMatching,
  killMatchingSync,
  killSync,
  killTree,
  killTreeSync,
  MatchedProcess,
  setHelperTimeout,
  setTrace,
  stopService,
  stopServiceSync,
  WindowsKillError,
} from './kill.js';
import { windowsKill, type LegacyKill, type LegacyOptions } from './legacy.js';
import { version } from './version.js';

export * from './kill.js';
export { version };

/** What require('windows-kill') returns: the 0.3 factory, carrying the v4 API. */
interface WindowsKillModule {
  /**
   * @deprecated The 0.3 interface: use kill() or killSync() instead. Removed in 5.0.0.
   */
  (options?: LegacyOptions): LegacyKill;
  exists: typeof exists;
  explain: typeof explain;
  find: typeof find;
  kill: typeof kill;
  killMatching: typeof killMatching;
  killMatchingSync: typeof killMatchingSync;
  killSync: typeof killSync;
  killTree: typeof killTree;
  killTreeSync: typeof killTreeSync;
  MatchedProcess: typeof MatchedProcess;
  setHelperTimeout: typeof setHelperTimeout;
  setTrace: typeof setTrace;
  stopService: typeof stopService;
  stopServiceSync: typeof stopServiceSync;
  WindowsKillError: typeof WindowsKillError;
  version: string;
}

const cjs: WindowsKillModule = Object.assign(windowsKill, {
  exists,
  explain,
  find,
  kill,
  killMatching,
  killMatchingSync,
  killSync,
  killTree,
  killTreeSync,
  MatchedProcess,
  setHelperTimeout,
  setTrace,
  stopService,
  stopServiceSync,
  WindowsKillError,
  version,
});
// oxlint-disable-next-line typescript/no-namespace -- the types, for `import wk = require('windows-kill')`
declare namespace cjs {
  export type WindowsSignal = types.WindowsSignal;
  export type KillSignal = types.KillSignal;
  export type KillMethod = types.KillMethod;
  export type KillTarget = types.KillTarget;
  export type KillStatus = types.KillStatus;
  export type KillTreeListStatus = types.KillTreeListStatus;
  export type KillReason = types.KillReason;
  export type KillOptions = types.KillOptions;
  export type KillTreeOptions = types.KillTreeOptions;
  export type KillSyncOptions = types.KillSyncOptions;
  export type KillTreeSyncOptions = types.KillTreeSyncOptions;
  export type ExplainOptions = types.ExplainOptions;
  export type KillCheck = types.KillCheck;
  export type KillMethodCheck = types.KillMethodCheck;
  export type KillExplanation = types.KillExplanation;
  export type KillResult = types.KillResult;
  export type KillDelivered = types.KillDelivered;
  export type KillNotDelivered = types.KillNotDelivered;
  export type KillTreeEntry = types.KillTreeEntry;
  export type KillTreeResult = types.KillTreeResult;
  export type WindowsKillErrorCode = types.WindowsKillErrorCode;
  export type StopServiceOptions = types.StopServiceOptions;
  export type StopServiceResult = types.StopServiceResult;
  export type TraceEvent = types.TraceEvent;
  export type TraceOutcome = types.TraceOutcome;
  export type WindowsKillError = types.WindowsKillError;
  export type ProcessMatch = types.ProcessMatch;
  export type MatchedProcess = types.MatchedProcess;
}

// require() returns 'module.exports' (Node 22.12+); 5.0.0 drops both, and require() gets the named exports.
export { cjs as default, cjs as 'module.exports' };
