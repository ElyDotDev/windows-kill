package io.github.elydotdev.windowskill;

import com.sun.jna.Callback;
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
import java.util.function.IntFunction;

/** windows_kill.dll through JNA (JNA's Native is com.sun.jna.Native): the C API's functions and structs, and finding and loading the DLL. */
final class WkNative {
    private WkNative() {}

    static final int STATUS_OK = 0;
    static final int STATUS_SYSTEM = 6;
    static final int FOR_SEND = 0; // wk_check_options' call, added in 4.0.0-beta.24
    static final int STATUS_REQUESTED = 7;
    static final int STATUS_BUFFER_TOO_SMALL = 8;
    static final int MATCH_ALLOW_UNKNOWN_ANCESTORS = 0x01;
    static final int MATCH_ALL = 0x02;
    static final int MATCH_ALLOW_CRITICAL = 0x04;
    static final int METHOD_DEFAULT = 0x80000000;
    static final int FLAG_DEBUG_TRACE = 0x01;
    static final int FLAG_ALLOW_TERMINATE = 0x08;
    static final int FLAG_ALLOW_CONSOLE_WIDE = 0x10;
    static final int FLAG_ALLOW_END_SESSION = 0x20;
    static final int FLAG_ALLOW_THREAD_QUIT = 0x100;
    static final int FLAG_ALLOW_CRITICAL = 0x200;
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
    static final long MAX_WAIT_MS = 0xFFFFFFFEL; // WK_MAX_WAIT
    static final long CLOSE_END_MS_MAX = 3_600_000L;

    /** The system property naming a folder with windows_kill.dll and its helpers, used instead of the cache. */
    static final String DIR_PROPERTY = "windowskill.dir";

    public interface Wk extends Library {
        int wk_send_wait(int pid, int sig, Options opts, WaitOptions wait, Pointer cancel, ProcessResult result);

        int wk_send_wait_handle(
                Pointer process, int sig, Options opts, WaitOptions wait, Pointer cancel, ProcessResult result);

        int wk_open_matching(
                Match match, Pointer[] handles, int capacity, IntByReference count, IntByReference unopened);

        void wk_close_handles(Pointer[] handles, int count);

        int wk_send_matching(
                Match match,
                int sig,
                Options opts,
                WaitOptions wait,
                Pointer cancel,
                PointerByReference entries,
                TreeResult result);

        int wk_send_tree(
                int pid,
                int sig,
                Options opts,
                WaitOptions wait,
                Pointer cancel,
                PointerByReference entries,
                TreeResult result);

        int wk_send_tree_handle(
                Pointer process,
                int sig,
                Options opts,
                WaitOptions wait,
                Pointer cancel,
                PointerByReference entries,
                TreeResult result);

        int wk_stop_service(WString name, Options opts, WaitOptions wait, Pointer cancel, ProcessResult result);

        int wk_process_exists(int pid, Result result);

        int wk_explain(int pid, int sig, Options opts, Explanation explanation);

        void wk_free_results(Pointer entries);

        Pointer wk_cancel_create();

        void wk_cancel_set(Pointer cancel);

        void wk_cancel_free(Pointer cancel);

        String wk_version_string();

        String wk_status_string(int status);

        String wk_reason_string(int reason);

        void wk_set_trace(TraceFn fn, Pointer context);

        int wk_set_helper_timeout(int ms);

        /** Added in 4.0.0-beta.24. {@code check} is a wk_option_check; only null is passed, for the status alone. */
        int wk_check_options(int sig, Options opts, WaitOptions wait, int call, Pointer check);
    }

    /** wk_trace_fn: __cdecl, as Library's functions are. */
    public interface TraceFn extends Callback {
        void invoke(Pointer event, Pointer context);
    }

    @Structure.FieldOrder({"structSize", "pid", "signal", "method", "outcome", "win32Error", "notes", "text"})
    public static final class TraceEvent extends Structure {
        public int structSize;
        public int pid;
        public int signal;
        public int method;
        public int outcome;
        public int win32Error;
        public int notes;
        public Pointer text;

        public TraceEvent() {}

        public TraceEvent(Pointer p) {
            super(p);
            read();
        }
    }

    @Structure.FieldOrder({
        "structSize",
        "flags",
        "port",
        "name",
        "path",
        "directory",
        "commandLine",
        "envName",
        "envValue"
    })
    public static final class Match extends Structure {
        public int structSize;
        public int flags;
        public int port;
        public WString name;
        public WString path;
        public WString directory;
        public WString commandLine;
        public WString envName; // added in 4.0.0-beta.24, as part of the 4.0 layout
        public WString envValue;

        public Match() {
            structSize = size();
        }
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

    @Structure.FieldOrder({"check", "reason", "win32Error"})
    public static class MethodCheck extends Structure {
        public int check;
        public int reason;
        public int win32Error;
    }

    @Structure.FieldOrder({
        "structSize",
        "status",
        "method",
        "win32Error",
        "reason",
        "notes",
        "machine",
        "subsystem",
        "ignoresCtrlC",
        "othersOnConsole",
        "kernel32",
        "helper",
        "window",
        "terminate"
    })
    public static final class Explanation extends Structure {
        public int structSize;
        public int status;
        public int method;
        public int win32Error;
        public int reason;
        public int notes;
        public int machine;
        public int subsystem;
        public int ignoresCtrlC = -1;
        public int othersOnConsole = -1;
        public MethodCheck kernel32 = new MethodCheck();
        public MethodCheck helper = new MethodCheck();
        public MethodCheck window = new MethodCheck();
        public MethodCheck terminate = new MethodCheck();

        public Explanation() {
            structSize = size();
        }
    }

    @Structure.FieldOrder({"structSize", "status", "win32Error", "count", "unopened", "entrySize", "ok"})
    public static final class TreeResult extends Structure {
        public int structSize;
        public int status;
        public int win32Error;
        public int count;
        public int unopened;
        public int entrySize;
        public int ok; // 4.0.0-beta.24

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
     * The carried files, unpacked to the cache folder, unless elevated: the cache is in the user's own profile, where
     * their other programs could swap the DLL for one that would then run with this process's rights.
     */
    static Path cacheFolder() {
        if (Elevation.elevated()) {
            throw new IllegalStateException("windows-kill: this process runs elevated or with uiAccess, so it won't "
                    + "load windows_kill.dll from the user's cache folder; set -D" + DIR_PROPERTY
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
            folder = libraryFolder(dir);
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

    /** The folder in -Dwindowskill.dir. */
    static Path libraryFolder(String dir) {
        if (!isAbsoluteFolder(dir)) {
            throw new IllegalStateException("windows-kill: -D" + DIR_PROPERTY
                    + " is not an absolute path (or starts with \\\\?\\ or \\\\.\\): " + dir);
        }
        return Paths.get(dir);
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
        return unpack(System.getenv("LOCALAPPDATA"));
    }

    static Path unpack(String base) {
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
        if (base == null || base.isEmpty()) {
            throw new IllegalStateException("windows-kill: LOCALAPPDATA is not set, so there is no private folder to "
                    + "write windows_kill.dll to; set -D" + DIR_PROPERTY + " instead");
        }
        if (!isAbsoluteFolder(base)) {
            throw new IllegalStateException("windows-kill: LOCALAPPDATA is not an absolute path (or starts with "
                    + "\\\\?\\ or \\\\.\\), so there is no private folder to write windows_kill.dll to; set -D"
                    + DIR_PROPERTY + " instead: " + base);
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

    /**
     * Whether path is C:\... or \\server\share..., with either slash, and not a \\?\ or \\.\ path. The library's own
     * rule for a helper folder (wk_check_helper_dir), copied as the folder is checked before the library is loaded;
     * tests/vectors/helper-dirs.json holds the two to the same cases.
     */
    static boolean isAbsoluteFolder(String path) {
        int size = path.length();
        boolean drive = size >= 3
                && (path.charAt(0) | 0x20) >= 'a'
                && (path.charAt(0) | 0x20) <= 'z'
                && path.charAt(1) == ':'
                && separator(path.charAt(2));
        boolean unc = size >= 5 && separator(path.charAt(0)) && separator(path.charAt(1)) && !separator(path.charAt(2));
        if (unc) {
            int i = 2;
            while (i < size && !separator(path.charAt(i))) {
                i++;
            }
            boolean device = i == 3 && (path.charAt(2) == '?' || path.charAt(2) == '.');
            unc = !device && i + 1 < size && !separator(path.charAt(i + 1));
        }
        return (drive || unc) && size < 32767;
    }

    private static boolean separator(char c) {
        return c == '\\' || c == '/';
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

    /**
     * Whether this process runs elevated or with uiAccess (or that can't be told: then as if it did, the safe side).
     */
    static final class Elevation {
        private Elevation() {}

        static final int TOKEN_QUERY = 0x0008;

        // StdCallLibrary: Windows APIs are __stdcall, which differs from C calls on 32-bit Java.
        public interface Advapi32 extends StdCallLibrary {
            boolean OpenProcessToken(Pointer process, int access, PointerByReference token);

            boolean GetTokenInformation(
                    Pointer token, int infoClass, Pointer info, int length, IntByReference returned);
        }

        public interface Kernel32 extends StdCallLibrary {
            Pointer GetCurrentProcess();

            boolean CloseHandle(Pointer handle);

            boolean DuplicateHandle(
                    Pointer fromProcess,
                    Pointer handle,
                    Pointer toProcess,
                    PointerByReference copy,
                    int access,
                    boolean inherit,
                    int options);
        }

        static boolean elevated() {
            Kernel32 kernel32 = Native.load("kernel32", Kernel32.class);
            Advapi32 advapi32 = Native.load("advapi32", Advapi32.class);
            PointerByReference token = new PointerByReference();
            if (!advapi32.OpenProcessToken(kernel32.GetCurrentProcess(), TOKEN_QUERY, token)) {
                return true;
            }
            try {
                return countsAsElevated(infoClass -> tokenFlag(advapi32, token.getValue(), infoClass));
            } finally {
                kernel32.CloseHandle(token.getValue());
            }
        }

        /** A DWORD of the token's, such as TokenElevation. Null if it can't be read. */
        static Integer tokenFlag(Advapi32 advapi32, Pointer token, int infoClass) {
            Memory value = new Memory(4);
            boolean read = advapi32.GetTokenInformation(token, infoClass, value, 4, new IntByReference());
            return read ? value.getInt(0) : null;
        }

        /**
         * Whether a token has more rights than the user's ordinary programs: it is elevated, or has the uiAccess flag,
         * which lets a program control elevated windows. A flag that can't be read (null) counts as set.
         */
        static boolean countsAsElevated(IntFunction<Integer> tokenFlag) {
            final int tokenElevation = 20;
            final int tokenUIAccess = 26;
            for (int infoClass : new int[] {tokenElevation, tokenUIAccess}) {
                Integer value = tokenFlag.apply(infoClass);
                if (value == null || value != 0) {
                    return true;
                }
            }
            return false;
        }
    }

    private static final int DUPLICATE_SAME_ACCESS = 2;

    /** A copy of {@code pid}'s handle, with the same rights, closed with wk_close_handles. Windows only. */
    static Pointer duplicateHandle(Pointer handle, long pid) {
        Elevation.Kernel32 kernel32 = Native.load("kernel32", Elevation.Kernel32.class);
        Pointer current = kernel32.GetCurrentProcess();
        PointerByReference copy = new PointerByReference();
        if (!kernel32.DuplicateHandle(current, handle, current, copy, 0, false, DUPLICATE_SAME_ACCESS)) {
            throw new WindowsKillException(STATUS_SYSTEM, pid, 0, Native.getLastError(), null);
        }
        return copy.getValue();
    }

    /** GetProcessId, for a Java 8 Process. */
    public interface ProcessIds extends StdCallLibrary {
        int GetProcessId(Pointer process);
    }

    /** The PID of a Java 8 Process, from the handle it keeps. Windows only. */
    static long processId(Process process) {
        int pid = Native.load("kernel32", ProcessIds.class).GetProcessId(processHandle(process));
        if (pid == 0) {
            throw new IllegalArgumentException("windows-kill: this Process has no PID");
        }
        return pid & 0xFFFFFFFFL;
    }

    /** The handle a Java 8 Process (java.lang.ProcessImpl) keeps until it is collected. Windows only. */
    static Pointer processHandle(Process process) {
        if (!Platform.isWindows()) {
            throw new UnsupportedOperationException("windows-kill works on Windows only");
        }
        try {
            java.lang.reflect.Field handle = process.getClass().getDeclaredField("handle");
            handle.setAccessible(true);
            return new Pointer(handle.getLong(process));
        } catch (ReflectiveOperationException e) {
            throw new IllegalArgumentException("windows-kill: this Process has no PID", e);
        }
    }
}
