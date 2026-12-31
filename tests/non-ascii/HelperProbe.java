import io.github.elydotdev.windowskill.KillOptions;
import io.github.elydotdev.windowskill.KillResult;
import io.github.elydotdev.windowskill.Method;
import io.github.elydotdev.windowskill.ProcessKiller;
import io.github.elydotdev.windowskill.Signal;
import java.time.Duration;
import java.util.EnumSet;

/**
 * Sends Ctrl+C to the PID given, by the helper alone, and waits up to 5 s for it to exit. Usage: java HelperProbe pid
 * Exits with 0 only if the helper delivered it and the process exited.
 */
public final class HelperProbe {
    public static void main(String[] args) {
        KillResult r = ProcessKiller.kill(Long.parseLong(args[0]), Signal.INT,
                KillOptions.defaults().methods(EnumSet.of(Method.HELPER)).waitFor(Duration.ofSeconds(5)));
        System.out.println("method=" + r.method() + " exited=" + r.exited());
        System.exit(r.method() == Method.HELPER && Boolean.TRUE.equals(r.exited()) ? 0 : 1);
    }
}
