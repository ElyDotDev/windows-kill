// Property tests: wait, forceAfter and the signal, for any value, against the rules the README states. A PID no
// process has: a call whose options pass gets "no such process", one whose options don't gets an argument error.
import assert from 'node:assert/strict';
import { test } from 'node:test';
import * as fc from 'fast-check';
import * as wk from 'windows-kill';
import { noSuchPid } from './helpers.js';

const maxWait = 0xfffffffe;
const time = fc.oneof(
  fc.constant(undefined),
  fc.integer({ min: -10, max: maxWait + 10 }),
  fc.integer({ min: 0, max: 100000 }),
  fc.double(),
  fc.constantFrom(Infinity, -Infinity, NaN, maxWait, maxWait + 1),
  fc.string({ maxLength: 4 }),
  fc.boolean(),
);

/** @param {unknown} v */
const validMs = (v) =>
  v === Infinity || (Number.isInteger(v) && /** @type {number} */ (v) >= 0 && /** @type {number} */ (v) <= maxWait);
/** @param {unknown} v */
const ms = (v) => (v === Infinity ? maxWait : /** @type {number} */ (v));

test('wait and forceAfter are accepted or refused as the README says', async () => {
  await fc.assert(
    fc.property(time, time, fc.constantFrom('SIGINT', 'SIGTERM', 'SIGKILL', 2, 9), (wait, forceAfter, signal) => {
      let valid = (wait === undefined || validMs(wait)) && (forceAfter === undefined || validMs(forceAfter));
      if (valid && forceAfter !== undefined) {
        valid = (wait === undefined || ms(wait) >= ms(forceAfter)) && signal !== 'SIGKILL' && signal !== 9;
      }
      /** @type {Record<string, unknown>} */
      const options = { reject: false };
      if (wait !== undefined) options.wait = wait;
      if (forceAfter !== undefined) options.forceAfter = forceAfter;
      let code = 'none';
      try {
        // @ts-expect-error: values of every type, on purpose
        const result = wk.killSync(noSuchPid, signal, options);
        assert.equal(result.ok, false);
      } catch (error) {
        code = /** @type {{ code: string }} */ (error).code;
      }
      assert.equal(
        code.startsWith('ERR_'),
        !valid,
        `wait ${String(wait)} forceAfter ${String(forceAfter)} signal ${signal}: ${code}`,
      );
    }),
  );
});
