// The crash and hang watchdog (docs/ADR/0004-mobile-touch-ui.md, "Сбои и
// зависания на Android", layer 2): a service in its own process (":crash")
// that watches the app's process.
//
// The app (src/platform/Android.cpp) keeps two files in files/watchdog:
//   state — "fg <pid>", "bg <pid>" or "exit": in front, in the background,
//           ended normally;
//   beat  — rewritten about once a second by the app's loop.
// A disappearance in the foreground is only reported as a crash if Android
// or a native report confirms it belongs to that session.
// No beat for a while in front → it hangs: a notice with "Подождать" and
// "Закрыть и отправить отчёт".
//
// A notice is the fast way, not the only one: notifications may be off and
// the system may stop this service. The app checks the last run itself at
// the next start (layer 3).
package io.github.mikeverx.breezecad;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.IBinder;
import android.os.SystemClock;
import android.util.AtomicFile;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

public class Watchdog extends Service {
    static final String CHANNEL = "problems";
    static final int CRASH_NOTICE = 1, HANG_NOTICE = 2;
    static final long HANG_MS = 10_000;

    private static final long EXIT_INFO_WAIT_MS = 5_000;
    private static final long PROCESS_STARTED_AT = System.currentTimeMillis() -
            (SystemClock.elapsedRealtime() - android.os.Process.getStartElapsedRealtime());

    private volatile int latestStartId;
    private volatile boolean running;
    private Thread thread;

    /// Started (again) whenever the app comes to the front: the system stops
    /// background services after a while.
    static void start(Context c) {
        try {
            c.startService(new Intent(c, Watchdog.class));
        } catch (Exception ignored) {
            // Not allowed now (the app is not in front): the next start tries again.
        }
    }

    static File dir(Context c) { return new File(c.getFilesDir(), "watchdog"); }

    static String read(File f) {
        try (FileInputStream in = new FileInputStream(f)) {
            byte[] b = new byte[256];
            int n = in.read(b);
            return n > 0 ? new String(b, 0, n, StandardCharsets.UTF_8).trim() : "";
        } catch (Exception e) {
            return "";
        }
    }

    static void setForeground(Context c, boolean front) {
        // The app writes its state itself (it knows its pid and its exit);
        // here only the service is kept alive while the app is in front.
        if (front) start(c);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        latestStartId = startId;
        if (!running) {
            running = true;
            thread = new Thread(this::watch, "BreezeCAD watchdog");
            thread.start();
        }
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        running = false;
        if (thread != null) thread.interrupt();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) { return null; }

    private void watch() {
        File state = new File(dir(this), "state"), beat = new File(dir(this), "beat");
        File session = new File(dir(this), "session");
        boolean hangShown = false;
        while (running) {
            try {
                Thread.sleep(1000);
                int startId = latestStartId;
                String currentState = read(state);
                if (currentState.equals("exit")) {
                    cancel(HANG_NOTICE);
                    if (stopSelfResult(startId)) return;
                    continue;
                }
                Session observed = Session.parse(read(session));
                if (observed == null || !observed.matches(currentState)) continue;
                if (!processIsAlive(observed.pid)) {
                    cancel(HANG_NOTICE);
                    if (currentState.equals("fg " + observed.pid)) confirmCrash(state, session, observed);
                    // Never overwrite the app-owned state: a restart may have just updated it.
                    if (currentState.equals(read(state)) && observed.sameSession(read(session)) &&
                            stopSelfResult(startId)) return;
                    hangShown = false;
                    continue;
                }
                long lastBeat = beat.lastModified();
                boolean stale = currentState.equals("fg " + observed.pid) &&
                        lastBeat >= observed.startedAt && System.currentTimeMillis() - lastBeat > HANG_MS;
                if (stale && !hangShown) {
                    notifyProblem(true, observed, null, lastBeat);
                    hangShown = true;
                } else if (!stale && hangShown) {
                    cancel(HANG_NOTICE);
                    hangShown = false;
                }
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return;
            }
        }
    }

    private boolean processIsAlive(int pid) {
        if (new File("/proc/" + pid).exists()) return true;
        // Some Android builds restrict /proc even for the app's second process.
        ActivityManager am = getSystemService(ActivityManager.class);
        if (am == null) return false;
        try {
            java.util.List<ActivityManager.RunningAppProcessInfo> processes = am.getRunningAppProcesses();
            if (processes != null)
                for (ActivityManager.RunningAppProcessInfo process : processes)
                    if (process.pid == pid && getPackageName().equals(process.processName)) return true;
        } catch (RuntimeException ignored) {
            // Inconclusive, not positive evidence of a crash.
        }
        return false;
    }

    private void confirmCrash(File state, File marker, Session expected) throws InterruptedException {
        long until = SystemClock.elapsedRealtime() + EXIT_INFO_WAIT_MS;
        do {
            if (!running || !stillWatching(state, marker, expected)) return;
            File report = nativeCrashReport(new File(getFilesDir(), "reports"), expected);
            if (report != null) {
                if (stillWatching(state, marker, expected)) notifyProblem(false, expected, report, 0);
                return;
            }
            if (Build.VERSION.SDK_INT < 30) return;
            ExitEvidence exit = Android30.exitInfo(this, expected);
            if (exit != null) {
                if (exit.crash != null && stillWatching(state, marker, expected)) {
                    report = systemCrashReport(this, expected, exit);
                    if (report != null && stillWatching(state, marker, expected))
                        notifyProblem(false, expected, report, 0);
                }
                return;
            }
            Thread.sleep(250);   // Android may publish the exit record after /proc already went away.
        } while (SystemClock.elapsedRealtime() < until);
    }

    private static boolean stillWatching(File state, File marker, Session expected) {
        return expected.sameSession(read(marker)) && read(state).equals("fg " + expected.pid);
    }

    private static final class ExitEvidence {
        final long time;
        final String crash;

        ExitEvidence(long time, String crash) {
            this.time = time;
            this.crash = crash;
        }
    }

    /// Keep Android 11's framework types out of the service on older devices.
    private static final class Android30 {
        static ExitEvidence exitInfo(Context context, Session expected) {
            ActivityManager am = context.getSystemService(ActivityManager.class);
            if (am == null) return null;
            try {
                for (ApplicationExitInfo exit : am.getHistoricalProcessExitReasons(context.getPackageName(), expected.pid, 8)) {
                    if (!context.getPackageName().equals(exit.getProcessName()) ||
                            exit.getPid() != expected.pid || exit.getTimestamp() < expected.startedAt) continue;
                    String crash = null;
                    if (exit.getReason() == ApplicationExitInfo.REASON_CRASH) crash = "uncaught exception";
                    else if (exit.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE) crash = "native crash";
                    return new ExitEvidence(exit.getTimestamp(), crash);
                }
            } catch (RuntimeException ignored) {
                // Inconclusive, not positive evidence of a crash.
            }
            return null;
        }
    }

    static File nativeCrashReport(File reports, Session expected) {
        // File age alone cannot identify the dead process. New native files
        // carry both the PID in the name and a PID line written in the header.
        File[] files = reports.listFiles((dir, name) ->
                name.startsWith("crash-") && name.endsWith("-" + expected.pid + ".txt"));
        File best = null;
        if (files == null) return null;
        for (File file : files) {
            long written = file.lastModified();
            if (written < expected.startedAt || (best != null && written <= best.lastModified())) continue;
            String text = CrashActivity.read(file);
            boolean ours = false, crash = false;
            for (String line : text.split("\n")) {
                if (line.equals("PID: " + expected.pid)) ours = true;
                if (line.startsWith("Crash: ") && line.length() > "Crash: ".length()) crash = true;
            }
            if (ours && crash) best = file;
        }
        return best;
    }

    private static File systemCrashReport(Context context, Session session, ExitEvidence exit) {
        File reports = new File(context.getFilesDir(), "reports");
        reports.mkdirs();
        File report = new File(reports, "crash-" + exit.time + "-android-" + session.pid + ".txt");
        String text = "BreezeCAD crash report\nPID: " + session.pid + "\nCrash: " + exit.crash +
                " (Android)\nReason: confirmed by Android; no BreezeCAD native report\n";
        if (!writeAtomically(report, text)) return null;
        return report;
    }

    static final class Session {
        final int pid;
        final long startedAt;

        Session(int pid, long startedAt) {
            this.pid = pid;
            this.startedAt = startedAt;
        }

        static Session parse(String text) {
            String[] parts = text.split(" ");
            if (parts.length != 2) return null;
            try {
                int pid = Integer.parseInt(parts[0]);
                long startedAt = Long.parseLong(parts[1]);
                return pid > 0 && startedAt > 0 ? new Session(pid, startedAt) : null;
            } catch (NumberFormatException e) {
                return null;
            }
        }

        boolean matches(String state) {
            return state.equals("fg " + pid) || state.equals("bg " + pid);
        }

        boolean sameSession(String marker) {
            Session other = parse(marker);
            return other != null && pid == other.pid && startedAt == other.startedAt;
        }
    }

    static boolean currentHang(Context context, Session session, long expectedBeat) {
        File directory = dir(context);
        long beat = new File(directory, "beat").lastModified();
        return beat > 0 && beat == expectedBeat && beat >= session.startedAt && System.currentTimeMillis() - beat > HANG_MS &&
                stillWatching(new File(directory, "state"), new File(directory, "session"), session);
    }

    static boolean closeIfStillHung(Context context, Session session, long beat) {
        if (!currentHang(context, session, beat)) return false;
        android.os.Process.killProcess(session.pid);
        return true;
    }

    static void beginSession(Context context) {
        File directory = dir(context);
        directory.mkdirs();
        int pid = android.os.Process.myPid();
        // The native activity keeps writing state and beat; it never replaces
        // this separate launch identity when the app goes to the background.
        writeAtomically(new File(directory, "session"), pid + " " + PROCESS_STARTED_AT);
        writeAtomically(new File(directory, "state"), "fg " + pid);
        writeAtomically(new File(directory, "beat"), "start");
    }

    private static boolean writeAtomically(File file, String text) {
        AtomicFile atomic = new AtomicFile(file);
        FileOutputStream out = null;
        try {
            out = atomic.startWrite();
            out.write(text.getBytes(StandardCharsets.UTF_8));
            atomic.finishWrite(out);
            return true;
        } catch (IOException ignored) {
            if (out != null) atomic.failWrite(out);
            return false;
        }
    }

    private void channel() {
        if (Build.VERSION.SDK_INT < 26) return;
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (nm.getNotificationChannel(CHANNEL) == null)
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, getString(R.string.channel_problems),
                    NotificationManager.IMPORTANCE_HIGH));
    }

    private void cancel(int id) {
        getSystemService(NotificationManager.class).cancel(id);
    }

    private void notifyProblem(boolean hang, Session session, File report, long lastBeat) {
        channel();
        Intent open = new Intent(this, CrashActivity.class)
                .putExtra(CrashActivity.EXTRA_LAST_BEAT, lastBeat)
                .putExtra(CrashActivity.EXTRA_HANG, hang)
                .putExtra(CrashActivity.EXTRA_PID, session.pid)
                .putExtra(CrashActivity.EXTRA_STARTED_AT, session.startedAt)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
        if (hang) open.setAction("io.github.mikeverx.breezecad.HANG." + session.startedAt + "." + lastBeat);
        if (report != null) open.putExtra(CrashActivity.EXTRA_REPORT, report.getName());
        int immutable = Build.VERSION.SDK_INT >= 23 ? PendingIntent.FLAG_IMMUTABLE : 0;
        PendingIntent show = PendingIntent.getActivity(this, hang ? 2 : 1, open, PendingIntent.FLAG_UPDATE_CURRENT | immutable);
        Notification.Builder b = Build.VERSION.SDK_INT >= 26 ? new Notification.Builder(this, CHANNEL) : new Notification.Builder(this);
        b.setSmallIcon(R.drawable.ic_notice)
         .setContentTitle(getString(hang ? R.string.hang_title : R.string.crash_title))
         .setContentText(getString(hang ? R.string.hang_text : R.string.crash_text))
         .setAutoCancel(true)
         .setContentIntent(show);
        if (hang) {
            Intent wait = new Intent(this, CrashActivity.class).setAction(CrashActivity.ACTION_WAIT)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            b.addAction(new Notification.Action.Builder(null, getString(R.string.hang_wait),
                    PendingIntent.getActivity(this, 3, wait, PendingIntent.FLAG_UPDATE_CURRENT | immutable)).build());
            b.addAction(new Notification.Action.Builder(null, getString(R.string.hang_close), show).build());
        }
        try {
            getSystemService(NotificationManager.class).notify(hang ? HANG_NOTICE : CRASH_NOTICE, b.build());
        } catch (SecurityException ignored) {
            // No permission for notices (Android 13+): the next start shows the report.
        }
    }
}
