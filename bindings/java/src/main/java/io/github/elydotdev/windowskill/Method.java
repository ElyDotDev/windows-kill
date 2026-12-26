package io.github.elydotdev.windowskill;

import java.util.EnumSet;
import java.util.Set;

/** Ways of delivering a signal. The default list is right for nearly everyone. */
public enum Method {
    /** A helper process attaches to the target's console and sends the event there. */
    HELPER(0x01),
    /** The target's own Ctrl handler routine, started in it as a thread. */
    KERNEL32(0x02),
    /** WM_CLOSE to the target's windows ({@link Signal#TERM}). */
    WINDOW(0x10),
    /** TerminateProcess ({@link Signal#KILL}). */
    TERMINATE(0x20),
    /**
     * The stop asked of the Service Control Manager. Only for results: {@code stopService}'s has it once the stop was
     * asked for, a {@link WindowsKillException#result()} too. In {@link KillOptions#methods} the library refuses it, with
     * {@link KillStatus#INVALID_ARGUMENT}; so {@code EnumSet.allOf(Method.class)} is refused there. Added in
     * 4.0.0-beta.22.
     */
    SERVICE(0x40);

    final int bit;

    Method(int bit) {
        this.bit = bit;
    }

    static int bits(Set<Method> methods) {
        int bits = 0;
        for (Method m : methods) {
            bits |= m.bit;
        }
        return bits;
    }

    /** The method the library reports, or null for none (a skipped process of a tree). */
    static Method of(int bit) {
        for (Method m : values()) {
            if (m.bit == bit) {
                return m;
            }
        }
        return null;
    }

    static Set<Method> none() {
        return EnumSet.noneOf(Method.class);
    }
}
