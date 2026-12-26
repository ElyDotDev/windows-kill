package io.github.elydotdev.windowskill;

/**
 * What {@link ProcessKiller#kill(long, Signal, KillOptions)} would do with the same arguments, as the library's
 * wk_explain tells; nothing was sent. No promise: the process can change before a send. Added in 4.0.0-beta.22.
 */
public final class KillExplanation {
    private final KillResult result;
    private final WindowsKillException error;
    private final int machine;
    private final int subsystem;
    private final Boolean ignoresCtrlC;
    private final Boolean othersOnConsole;
    private final MethodCheck kernel32;
    private final MethodCheck helper;
    private final MethodCheck window;
    private final MethodCheck terminate;

    KillExplanation(WkNative.Explanation e, KillResult result, WindowsKillException error) {
        this.result = result;
        this.error = error;
        machine = e.machine;
        subsystem = e.subsystem;
        ignoresCtrlC = e.ignoresCtrlC < 0 ? null : e.ignoresCtrlC != 0;
        othersOnConsole = e.othersOnConsole < 0 ? null : e.othersOnConsole != 0;
        kernel32 = new MethodCheck(e.kernel32);
        helper = new MethodCheck(e.helper);
        window = new MethodCheck(e.window);
        terminate = new MethodCheck(e.terminate);
    }

    /**
     * What the send would give, when it would succeed: the method that would go first, and {@link
     * KillResult#requested()}, {@link KillResult#ctrlCIgnored()}, {@link KillResult#sentBreak()} and {@link
     * KillResult#guiProgram()} as it would set them. That means only that nothing seen would stop it: look at that
     * method's check, which is {@link KillCheck#UNSURE} when only the attempt can tell. Null when the send would fail.
     */
    public KillResult result() {
        return result;
    }

    /** What the send is known to throw; null if nothing seen would stop it. */
    public WindowsKillException error() {
        return error;
    }

    /** What the process runs: IMAGE_FILE_MACHINE_AMD64 (0x8664), _I386 (0x14C), _ARM64 (0xAA64), ...; 0: unknown. */
    public int machine() {
        return machine;
    }

    /** 2: a GUI program; 3: a console program; 0: unknown. */
    public int subsystem() {
        return subsystem;
    }

    /** Whether the process ignores Ctrl+C, whatever the signal; null: unknown. */
    public Boolean ignoresCtrlC() {
        return ignoresCtrlC;
    }

    /** Null: not checked (always so in this version). */
    public Boolean othersOnConsole() {
        return othersOnConsole;
    }

    /** The kernel32 method's check. The methods go in this order: kernel32, helper, window, terminate. */
    public MethodCheck kernel32() {
        return kernel32;
    }

    /** The helper method's check. */
    public MethodCheck helper() {
        return helper;
    }

    /** The window method's check. */
    public MethodCheck window() {
        return window;
    }

    /** The terminate method's check. */
    public MethodCheck terminate() {
        return terminate;
    }

    @Override
    public String toString() {
        return "KillExplanation{result=" + result + ", error=" + error + ", machine=" + machine + ", subsystem="
                + subsystem + ", ignoresCtrlC=" + ignoresCtrlC + ", othersOnConsole=" + othersOnConsole + ", kernel32="
                + kernel32 + ", helper=" + helper + ", window=" + window + ", terminate=" + terminate + "}";
    }
}
