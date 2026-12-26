package io.github.elydotdev.windowskill;

/**
 * What {@link ProcessKiller#find} and {@link ProcessKiller#killMatching} look for: processes by what they run or do
 * instead of by PID. Immutable: each method returns a changed copy. Every field that is set must match, and at least
 * one must be set. Case is ignored, with no wildcards. Never found: this process, the processes that started it, PID 0
 * and PID 4. Added in 4.0.0-beta.23.
 *
 * <pre>{@code
 * ProcessMatch.create().name("node.exe").all(true)
 * }</pre>
 */
public final class ProcessMatch {
    final String name;
    final String path;
    final String directory;
    final String commandLine;
    final int port;
    final boolean all;
    final boolean allowUnknownAncestors;

    private ProcessMatch(
            String name,
            String path,
            String directory,
            String commandLine,
            int port,
            boolean all,
            boolean allowUnknownAncestors) {
        this.name = name;
        this.path = path;
        this.directory = directory;
        this.commandLine = commandLine;
        this.port = port;
        this.all = all;
        this.allowUnknownAncestors = allowUnknownAncestors;
    }

    /** Nothing set yet. */
    public static ProcessMatch create() {
        return new ProcessMatch(null, null, null, null, 0, false, false);
    }

    /** The program's file name, exactly: {@code "node.exe"}. */
    public ProcessMatch name(String name) {
        return new ProcessMatch(name, path, directory, commandLine, port, all, allowUnknownAncestors);
    }

    /** The program's full path, exactly. */
    public ProcessMatch path(String path) {
        return new ProcessMatch(name, path, directory, commandLine, port, all, allowUnknownAncestors);
    }

    /** A folder the program is in, at any depth: C:\App finds C:\App\bin\b.exe, not C:\App2\c.exe. */
    public ProcessMatch directory(String directory) {
        return new ProcessMatch(name, path, directory, commandLine, port, all, allowUnknownAncestors);
    }

    /**
     * Text the command line contains. This process and the ones that started it are skipped, not refused: the text is
     * in their command lines too.
     */
    public ProcessMatch commandLine(String text) {
        return new ProcessMatch(name, path, directory, text, port, all, allowUnknownAncestors);
    }

    /** Listens on this TCP port (1 to 65535), IPv4 or IPv6; clients connected to it don't count. 0: any. */
    public ProcessMatch port(int port) {
        return new ProcessMatch(name, path, directory, commandLine, port, all, allowUnknownAncestors);
    }

    /**
     * {@link ProcessKiller#killMatching} signals every process that matches; without it, several are refused ({@link
     * KillStatus#SEVERAL_MATCHES}), as the command line's --all.
     */
    public ProcessMatch all(boolean all) {
        return new ProcessMatch(name, path, directory, commandLine, port, all, allowUnknownAncestors);
    }

    /** Search even when who started this process can't be told (Git Bash; see {@link KillStatus#ANCESTORS_UNKNOWN}). */
    public ProcessMatch allowUnknownAncestors(boolean allow) {
        return new ProcessMatch(name, path, directory, commandLine, port, all, allow);
    }
}
