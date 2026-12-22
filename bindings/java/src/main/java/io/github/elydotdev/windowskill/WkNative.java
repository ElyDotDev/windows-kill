package io.github.elydotdev.windowskill;

import com.sun.jna.Library;
import com.sun.jna.Memory;
import com.sun.jna.Native;
import com.sun.jna.Platform;
import com.sun.jna.Pointer;
import com.sun.jna.Structure;
import com.sun.jna.WString;
import com.sun.jna.ptr.IntByReference;
import com.sun.jna.ptr.PointerByReference;
import com.sun.jna.win32.StdCallLibrary;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;

/** windows_kill.dll through JNA (JNA's Native is com.sun.jna.Native): the C API's functions and structs, and finding and loading the DLL. */
final class WkNative {
    private WkNative() {}

    static final int STATUS_OK = 0;
    static final int STATUS_REQUESTED = 7;
    static final int METHOD_DEFAULT = 0x80000000;
    static final int FLAG_DEBUG_TRACE = 0x01;
    static final int FLAG_ALLOW_TERMINATE = 0x08;
    static final int FLAG_ALLOW_CONSOLE_WIDE = 0x10;
    static final int FLAG_ALLOW_END_SESSION = 0x20;
    static final int FLAG_ALLOW_THREAD_QUIT = 0x100;
    static final int FLAG_BREAK_IF_CTRL_C_IGNORED = 0x40;
    static final int FLAG_CTRL_C_EXIT_CODE = 0x80;
    static final int NOTE_OTHERS_MAY_HAVE_RECEIVED = 0x01;
    static final int NOTE_PROCESS_NOT_ENDED = 0x02;
    static final int NOTE_CTRL_C_IGNORED = 0x04;
    static final int NOTE_SENT_BREAK = 0x08;
    static final int NOTE_GUI_PROGRAM = 0x10;
    static final int TREE_DESCENDANTS_ONLY = 0x01;
    static final int TREE_END_BATCH_PROMPT = 0x02;
    static final int NO_WAIT = 0xFFFFFFFF;
    static final long MAX_WAIT_MS = 3_600_000L;
    static final long CLOSE_END_MS_MAX = 3_600_000L;

    /** The system property naming a folder with windows_kill.dll and its helpers, used instead of the cache. */
    static final String DIR_PROPERTY = "windowskill.dir";

    public interface Wk extends Library {
        int wk_send_wait(int pid, int sig, Options opts, WaitOptions wait, Pointer cancel, ProcessResult result);

        int wk_send_tree(
                int pid,
                int sig,
                Options opts,
                WaitOptions wait,
                Pointer cancel,
                PointerByReference entries,
                TreeResult result);

        int wk_stop_service(WString name, Options opts, WaitOptions wait, Pointer cancel, ProcessResult result);

        int wk_process_exists(int pid, Result result);

        void wk_free_results(Pointer entries);

        Pointer wk_cancel_create();

        void wk_cancel_set(Pointer cancel);

        void wk_cancel_free(Pointer cancel);

        String wk_version_string();

        String wk_status_string(int status);

        String wk_reason_string(int reason);

        int wk_set_helper_dir(WString directory);
    }

    @Structure.FieldOrder({"structSize", "methods", "flags", "closeEndMs"})
    public static final class Options extends Structure {
        public int structSize;
        public int methods;
        public int flags;
        public int closeEndMs;

        public Options() {
            structSize = size();
        }
    }

    @Structure.FieldOrder({"structSize", "waitMs", "forceAfterMs", "treeFlags"})
    public static final class WaitOptions extends Structure {
        public int structSize;
        public int waitMs;
        public int forceAfterMs;
        public int treeFlags;

        public WaitOptions() {
            structSize = size();
        }
    }

    @Structure.FieldOrder({
        "structSize",
        "pid",
        "status",
        "methodUsed",
        "win32Error",
        "reason",
        "notes",
        "exited",
        "forced",
        "skipped"
    })
    public static final class ProcessResult extends Structure {
        public int structSize;
        public int pid;
        public int status;
        public int methodUsed;
        public int win32Error;
        public int reason;
        public int notes;
        public int exited;
        public int forced;
        public int skipped;

        public ProcessResult() {
            structSize = size();
        }

        public ProcessResult(Pointer p) {
            super(p);
            read();
        }
    }

    @Structure.FieldOrder({"structSize", "status", "methodUsed", "win32Error", "reason", "notes"})
    public static final class Result extends Structure {
        public int structSize;
        public int status;
        public int methodUsed;
        public int win32Error;
        public int reason;
        public int notes;

        public Result() {
            structSize = size();
        }
    }

    @Structure.FieldOrder({"structSize", "status", "win32Error", "count", "unopened", "entrySize"})
    public static final class TreeResult extends Structure {
        public int structSize;
        public int status;
        public int win32Error;
        public int count;
        public int unopened;
        public int entrySize;

        public TreeResult() {
            structSize = size();
            entrySize = new ProcessResult().size();
        }
    }

    // The files each architecture carries, as the Python wheels and the NuGet package do.
    private static final Map<String, String[]> FILES = new LinkedHashMap<>();

    static {
        FILES.put("x64", new String[] {"windows_kill.dll", "wk-helper-x64.exe", "wk-helper-x86.exe"});
        FILES.put("x86", new String[] {"windows_kill.dll", "wk-helper-x86.exe"});
        FILES.put("arm64", new String[] {"windows_kill.dll", "wk-helper-arm64.exe"});
    }

    private static Wk lib;

    /**
     * The carried files, unpacked to the cache folder; refused in an elevated process: the cache is in the user's
     * own profile, where their unelevated programs could swap the DLL for one that would then run elevated.
     */
    static Path cacheFolder() {
        if (Elevation.elevated()) {
            throw new IllegalStateException("windows-kill: this process runs elevated, so it won't load "
                    + "windows_kill.dll from the user's cache folder; set -D" + DIR_PROPERTY
                    + " to a folder only administrators can write, holding the DLL and its helpers");
        }
        return unpack();
    }

    /** The loaded library: from the folder in -Dwindowskill.dir, else the copy this JAR carries, unpacked. */
    static synchronized Wk lib() {
        if (lib != null) {
            return lib;
        }
        if (!Platform.isWindows()) {
            throw new UnsupportedOperationException("windows-kill: this package works on Windows only");
        }
        String dir = System.getProperty(DIR_PROPERTY);
        Path folder;
        if (dir != null && !dir.isEmpty()) {
            folder = Paths.get(dir);
        } else {
            folder = cacheFolder();
        }
        Wk loaded =
                Native.load(folder.resolve("windows_kill.dll").toAbsolutePath().toString(), Wk.class);
        String version = loaded.wk_version_string();
        if (!ProcessKiller.VERSION.equals(version)) {
            throw new IllegalStateException("windows-kill: " + folder + "\\windows_kill.dll is version " + version
                    + "; this package needs " + ProcessKiller.VERSION);
        }
        lib = loaded;
        return lib;
    }

    static String architecture() {
        String arch = System.getProperty("os.arch", "").toLowerCase(java.util.Locale.ROOT);
        switch (arch) {
            case "amd64":
            case "x86_64":
                return "x64";
            case "x86":
            case "i386":
            case "i486":
            case "i586":
            case "i686":
                return "x86";
            case "aarch64":
            case "arm64":
                return "arm64";
            default:
                throw new UnsupportedOperationException("windows-kill: no build for the " + arch + " architecture");
        }
    }

    /**
     * Writes the carried library and helpers to %LOCALAPPDATA%\windows-kill\java-version-arch-hash, each checked
     * byte for byte and replaced if it differs. The hash keeps builds with other files apart, so a DLL another
     * program has loaded is never replaced.
     */
    static Path unpack() {
        String arch = architecture();
        Map<String, byte[]> files = new LinkedHashMap<>();
        MessageDigest sum;
        try {
            sum = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
        for (String name : FILES.get(arch)) {
            byte[] data = resource("native/" + arch + "/" + name);
            if (data == null) {
                throw new IllegalStateException("windows-kill: this build carries no " + name + " for " + arch
                        + "; set -D" + DIR_PROPERTY + " to a folder holding windows_kill.dll and its helpers");
            }
            files.put(name, data);
            sum.update(name.getBytes(java.nio.charset.StandardCharsets.UTF_8));
            sum.update(data);
        }
        // Never the temp folder: other users may write there, and swap the DLL before it is loaded.
        String base = System.getenv("LOCALAPPDATA");
        if (base == null || base.isEmpty()) {
            throw new IllegalStateException("windows-kill: LOCALAPPDATA is not set, so there is no private folder to "
                    + "write windows_kill.dll to; set -D" + DIR_PROPERTY + " instead");
        }
        StringBuilder hex = new StringBuilder();
        for (byte b : sum.digest()) {
            hex.append(String.format("%02x", b));
        }
        Path dir = Paths.get(
                base, "windows-kill", "java-" + ProcessKiller.VERSION + "-" + arch + "-" + hex.substring(0, 12));
        try {
            Files.createDirectories(dir);
            for (Map.Entry<String, byte[]> f : files.entrySet()) {
                Path path = dir.resolve(f.getKey());
                if (Files.exists(path) && Arrays.equals(Files.readAllBytes(path), f.getValue())) {
                    continue;
                }
                // Written beside it, then moved over it: a reader never sees half a file.
                // A name of its own: two class loaders in one JVM share the PID, and could truncate each other's file.
                Path partial = Files.createTempFile(dir, f.getKey() + ".", ".partial");
                Files.write(partial, f.getValue());
                try {
                    Files.move(partial, path, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
                } catch (IOException e) {
                    Files.deleteIfExists(partial);
                    // Another process may have written it first and loaded it: Windows won't replace a DLL in use.
                    if (!Files.exists(path) || !Arrays.equals(Files.readAllBytes(path), f.getValue())) {
                        throw e;
                    }
                }
            }
        } catch (IOException e) {
            throw new IllegalStateException("windows-kill: can't write " + dir + ": " + e, e);
        }
        return dir;
    }

    private static byte[] resource(String name) {
        try (InputStream in = WkNative.class.getResourceAsStream(name)) {
            if (in == null) {
                return null;
            }
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[65536];
            for (int n; (n = in.read(buffer)) > 0; ) {
                out.write(buffer, 0, n);
            }
            return out.toByteArray();
        } catch (IOException e) {
            throw new IllegalStateException("windows-kill: can't read " + name + ": " + e, e);
        }
    }

    /** Whether this process runs elevated (or that can't be told: then as if it did, the safe side). */
    static final class Elevation {
        private Elevation() {}

        // StdCallLibrary: Windows APIs are __stdcall, which differs from C calls on 32-bit Java.
        public interface Advapi32 extends StdCallLibrary {
            boolean OpenProcessToken(Pointer process, int access, PointerByReference token);

            boolean GetTokenInformation(
                    Pointer token, int infoClass, Pointer info, int length, IntByReference returned);
        }

        public interface Kernel32 extends StdCallLibrary {
            Pointer GetCurrentProcess();

            boolean CloseHandle(Pointer handle);
        }

        static boolean elevated() {
            final int tokenQuery = 0x0008;
            final int tokenElevation = 20;
            Kernel32 kernel32 = Native.load("kernel32", Kernel32.class);
            Advapi32 advapi32 = Native.load("advapi32", Advapi32.class);
            PointerByReference token = new PointerByReference();
            if (!advapi32.OpenProcessToken(kernel32.GetCurrentProcess(), tokenQuery, token)) {
                return true;
            }
            try {
                Memory elevation = new Memory(4);
                if (!advapi32.GetTokenInformation(
                        token.getValue(), tokenElevation, elevation, 4, new IntByReference())) {
                    return true;
                }
                return elevation.getInt(0) != 0;
            } finally {
                kernel32.CloseHandle(token.getValue());
            }
        }
    }

    /** GetProcessId, for a Java 8 Process. */
    public interface ProcessIds extends StdCallLibrary {
        int GetProcessId(Pointer process);
    }

    /** The PID of a Java 8 Process (java.lang.ProcessImpl), from the handle it keeps. Windows only. */
    static long processId(Process process) {
        if (!Platform.isWindows()) {
            throw new UnsupportedOperationException("windows-kill works on Windows only");
        }
        try {
            java.lang.reflect.Field handle = process.getClass().getDeclaredField("handle");
            handle.setAccessible(true);
            int pid = Native.load("kernel32", ProcessIds.class).GetProcessId(new Pointer(handle.getLong(process)));
            if (pid == 0) {
                throw new IllegalArgumentException("windows-kill: this Process has no PID");
            }
            return pid & 0xFFFFFFFFL;
        } catch (ReflectiveOperationException e) {
            throw new IllegalArgumentException("windows-kill: this Process has no PID", e);
        }
    }
}
