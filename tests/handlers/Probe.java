import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;

/** Java probe: a shutdown hook. */
public class Probe {
    static final String LOG = System.getenv("PROBE_LOG");

    static void log(String text) {
        try {
            Files.writeString(Path.of(LOG), text + "\n", StandardOpenOption.CREATE, StandardOpenOption.APPEND);
        } catch (IOException e) {
            throw new java.io.UncheckedIOException(e);
        }
    }

    public static void main(String[] args) throws Exception {
        Runtime.getRuntime().addShutdownHook(new Thread(() -> log("shutdown hook")));
        Files.createFile(Path.of(LOG + ".ready"));
        Thread.sleep(15000);
        log("slept to the end");
    }
}
