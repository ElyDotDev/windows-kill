package io.github.elydotdev.windowskill;

/**
 * What {@link ProcessKiller#find} and {@link ProcessKiller#killMatching} look for: processes by what they run or do
 * instead of by PID. Immutable: each method returns a changed copy. Every field that is set must match, and at least
 * one must be set. Case is ignored, with no wildcards. Never found: this process, the processes that started it, PID 0
 * and PID 4, and critical system processes without {@link #allowCritical}. Added in 4.0.0-beta.24.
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
    final String envName;
    final String envValue;
    final int port;
    final boolean all;
    final boolean allowUnknownAncestors;
    final boolean allowCritical;

    private ProcessMatch(
            String name,
            String path,
            String directory,
            String commandLine,
            String envName,
            String envValue,
            int port,
            boolean all,
            boolean allowUnknownAncestors,
            boolean allowCritical) {
        this.name = name;
        this.path = path;
        this.directory = directory;
        this.commandLine = commandLine;
        this.envName = envName;
        this.envValue = envValue;
        this.port = port;
        this.all = all;
        this.allowUnknownAncestors = allowUnknownAncestors;
        this.allowCritical = allowCritical;
    }

    /** Nothing set yet. */
    public static ProcessMatch create() {
        return new ProcessMatch(null, null, null, null, null, null, 0, false, false, false);
    }

    /** The program's file name, exactly: {@code "node.exe"}. */
    public ProcessMatch name(String name) {
        return new ProcessMatch(
                name, path, directory, commandLine, envName, envValue, port, all, allowUnknownAncestors, allowCritical);
    }

    /** The program's full path, exactly. */
    public ProcessMatch path(String path) {
        return new ProcessMatch(
                name, path, directory, commandLine, envName, envValue, port, all, allowUnknownAncestors, allowCritical);
    }

    /** A folder the program is in, at any depth: C:\App finds C:\App\bin\b.exe, not C:\App2\c.exe. */
    public ProcessMatch directory(String directory) {
        return new ProcessMatch(
                name, path, directory, commandLine, envName, envValue, port, all, allowUnknownAncestors, allowCritical);
    }

    /**
     * Text the command line contains. This process and the ones that started it are skipped, not refused: the text is
     * in their command lines too.
     */
    public ProcessMatch commandLine(String text) {
        return new ProcessMatch(
                name, path, directory, text, envName, envValue, port, all, allowUnknownAncestors, allowCritical);
    }

    /**
     * A variable in its environment, its name compared as Windows does (case ignored; no {@code =} in it). Children
     * inherit it, so a program started with {@code MY_JOB=123} is found with what it started. This process and the
     * ones that started it are skipped, as for {@link #commandLine}. A process whose environment can't be read
     * (another user's, an elevated one) doesn't match. Needs a 64-bit JVM on 64-bit Windows: from a 32-bit one it is
     * {@link KillStatus#SYSTEM}. Added in 4.0.0-beta.24.
     */
    public ProcessMatch envName(String name) {
        return new ProcessMatch(
                this.name,
                path,
                directory,
                commandLine,
                name,
                envValue,
                port,
                all,
                allowUnknownAncestors,
                allowCritical);
    }

    /** With {@link #envName}: only where the variable has exactly this value (case counts). */
    public ProcessMatch envValue(String value) {
        return new ProcessMatch(
                name, path, directory, commandLine, envName, value, port, all, allowUnknownAncestors, allowCritical);
    }

    /** Listens on this TCP port (1 to 65535), IPv4 or IPv6; clients connected to it don't count. 0: any. */
    public ProcessMatch port(int port) {
        return new ProcessMatch(
                name, path, directory, commandLine, envName, envValue, port, all, allowUnknownAncestors, allowCritical);
    }

    /**
     * {@link ProcessKiller#killMatching} signals every process that matches; without it, several are refused ({@link
     * KillStatus#SEVERAL_MATCHES}), as the command line's --all.
     */
    public ProcessMatch all(boolean all) {
        return new ProcessMatch(
                name, path, directory, commandLine, envName, envValue, port, all, allowUnknownAncestors, allowCritical);
    }

    /** Search even when who started this process can't be told (Git Bash; see {@link KillStatus#ANCESTORS_UNKNOWN}). */
    public ProcessMatch allowUnknownAncestors(boolean allow) {
        return new ProcessMatch(name, path, directory, commandLine, envName, envValue, port, all, allow, allowCritical);
    }

    /**
     * Find critical system processes too (see {@link KillStatus#PROTECTED_MATCH}). A send to one still needs {@link
     * KillOptions#allowCritical()}, which is enough for {@link ProcessKiller#killMatching}. Added in 4.0.0-beta.27.
     */
    public ProcessMatch allowCritical(boolean allow) {
        return new ProcessMatch(
                name, path, directory, commandLine, envName, envValue, port, all, allowUnknownAncestors, allow);
    }
}
