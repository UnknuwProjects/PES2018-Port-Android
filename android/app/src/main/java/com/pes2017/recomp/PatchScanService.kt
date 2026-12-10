package com.pes2017.recomp

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.drawable.Icon
import android.os.Binder
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.text.format.Formatter
import androidx.core.content.ContextCompat
import com.pes2017.recomp.patch.PatchPlan
import com.pes2017.recomp.patch.PatchScanControl
import com.pes2017.recomp.patch.PatchScanException
import com.pes2017.recomp.patch.PatchScanFailure
import com.pes2017.recomp.patch.PatchScanProgress
import com.pes2017.recomp.patch.install.InstallSelection
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors

/**
 * Owns the patch scan so leaving the launcher does not leave it at the mercy
 * of the activity. The same [PatchScanProgress] value is published to the
 * screen and written to the notification, so their percentages cannot drift
 * apart. A finished scan stays in [lastSnapshot] for the notification tap;
 * the plan itself never leaves this process. The service stays in the
 * foreground holding that result until the screen consumes it (or a
 * timeout): a device log showed the scan finishing, the summary showing,
 * and Android then killing the cached process for low memory, which threw
 * the finished plan away and sent the player back to the source picker.
 */
class PatchScanService : Service() {

    internal data class Snapshot(
        val spec: PatchSourceSpec?,
        val progress: PatchScanProgress?,
        val plan: PatchPlan?,
        val parts: Int,
        val failure: PatchScanException?,
        val error: String?,
        val running: Boolean,
        val fast: Boolean = false,
    )

    private val binder = LocalBinder()
    private val listeners = CopyOnWriteArrayList<(Snapshot) -> Unit>()
    private val main = Handler(Looper.getMainLooper())
    private val executor = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "patch-scan").apply { isDaemon = true }
    }

    @Volatile
    private var snapshot: Snapshot? = null

    @Volatile
    private var running = false

    @Volatile
    private var control: PatchScanControl? = null

    private var wakeLock: PowerManager.WakeLock? = null
    private var lastNotificationPercent = -1
    private var lastNotificationText = ""

    private val holdTimeout = Runnable {
        if (!running && holdingResult) {
            holdingResult = false
            runCatching { stopForeground(STOP_FOREGROUND_DETACH) }
            cancelNotification()
            runCatching { stopSelf() }
        }
    }

    // The finished notification is only a brief "done" signal. It removes
    // itself even while this service stays in the foreground holding the
    // plan, so a completed scan never leaves a stale progress entry behind.
    private val dismissFinished = Runnable {
        if (!running) cancelNotification()
    }

    internal inner class LocalBinder : Binder() {
        fun addListener(listener: (Snapshot) -> Unit) {
            listeners.add(listener)
            listener(snapshot ?: Snapshot(null, null, null, 1, null, null, running))
        }

        fun removeListener(listener: (Snapshot) -> Unit) {
            listeners.remove(listener)
        }
    }

    override fun onBind(intent: Intent?): IBinder = binder

    override fun onCreate() {
        super.onCreate()
        PatchesRepository.init(this)
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        manager.createNotificationChannel(
            NotificationChannel(
                CHANNEL,
                getString(R.string.patch_install_channel),
                NotificationManager.IMPORTANCE_LOW,
            ),
        )
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_CANCEL) {
            if (running) {
                control?.cancel()
                notify(getString(R.string.patch_scan_stopping), lastNotificationPercent, true)
            } else if (holdingResult) {
                consume()
            }
            return START_NOT_STICKY
        }
        if (intent?.action == ACTION_CONSUME) {
            if (!running) consume()
            return START_NOT_STICKY
        }
        if (running) {
            startForegroundCompat(
                buildNotification(
                    lastNotificationText.ifEmpty { getString(R.string.patch_import_scanning) },
                    lastNotificationPercent.coerceAtLeast(0),
                    true,
                ),
            )
            return START_NOT_STICKY
        }
        val fast = intent?.getBooleanExtra(EXTRA_FAST, false) == true
        val spec = intent?.let(PatchSourceSpec::from)
        if (spec == null) {
            startForegroundCompat(
                buildNotification(getString(R.string.patch_install_source_missing), 0, false),
            )
            finish(Snapshot(null, null, null, 1, null,
                getString(R.string.patch_install_source_missing), false))
            return START_NOT_STICKY
        }
        main.removeCallbacks(holdTimeout)
        main.removeCallbacks(dismissFinished)
        holdingResult = false
        running = true
        runningNow = true
        val scanControl = PatchScanControl()
        control = scanControl
        lastNotificationPercent = -1
        lastNotificationText = ""
        val start = Snapshot(spec, null, null, 1, null, null, true, fast)
        publish(start)
        startForegroundCompat(buildNotification(getString(R.string.patch_import_scanning), 0, true))
        acquireWakeLock()
        executor.execute { work(spec, scanControl, fast) }
        return START_NOT_STICKY
    }

    private fun work(spec: PatchSourceSpec, scanControl: PatchScanControl, fast: Boolean) {
        var source: com.pes2017.recomp.patch.PatchSource? = null
        try {
            source = spec.open(this)
            val parts = source.partCount
            val plan = PatchesRepository.scan(
                source,
                spec.password,
                PatchesRepository.backupBytes(InstallSelection(true, true, true), this),
                onProgress = { progress ->
                    val value = Snapshot(spec, progress, null, parts, null, null, true, fast)
                    publish(value)
                    updateNotification(progress)
                },
                control = scanControl,
                nameContents = !fast,
            )
            finish(Snapshot(spec, null, plan, parts, null, null, false, fast))
        } catch (e: PatchScanException) {
            finish(Snapshot(spec, null, null, 1, e, null, false, fast))
        } catch (t: Throwable) {
            finish(Snapshot(spec, null, null, 1, null, t.message ?: t.toString(), false, fast))
        } finally {
            runCatching { source?.close() }
        }
    }

    private fun finish(value: Snapshot) {
        running = false
        runningNow = false
        control = null
        publish(value)
        releaseWakeLock()
        val text = when {
            value.plan != null -> getString(R.string.patch_scan_done)
            value.failure?.failure == PatchScanFailure.CANCELLED ->
                getString(R.string.patch_scan_cancelled)
            else -> getString(R.string.patch_scan_failed)
        }
        if (value.plan != null || value.failure != null || value.error != null) {
            // Hold the result in the foreground: as a cached process this
            // plan was lost to a low-memory kill after a finished scan.
            holdingResult = true
            startForegroundCompat(buildNotification(text, 100, busy = false, holding = true))
            main.removeCallbacks(holdTimeout)
            main.postDelayed(holdTimeout, HOLD_TIMEOUT_MS)
            main.removeCallbacks(dismissFinished)
            main.postDelayed(dismissFinished, FINISHED_NOTIFICATION_MS)
        } else {
            runCatching { stopForeground(STOP_FOREGROUND_DETACH) }
            cancelNotification()
            runCatching { stopSelf() }
        }
    }

    private fun consume() {
        main.removeCallbacks(holdTimeout)
        main.removeCallbacks(dismissFinished)
        holdingResult = false
        snapshot = null
        lastSnapshot = null
        runCatching { stopForeground(STOP_FOREGROUND_DETACH) }
        cancelNotification()
        runCatching { stopSelf() }
    }

    override fun onDestroy() {
        control?.cancel()
        main.removeCallbacks(holdTimeout)
        main.removeCallbacks(dismissFinished)
        holdingResult = false
        running = false
        runningNow = false
        runCatching { executor.shutdownNow() }
        releaseWakeLock()
        super.onDestroy()
    }

    private fun publish(value: Snapshot) {
        snapshot = value
        lastSnapshot = value
        main.post {
            listeners.forEach { listener -> runCatching { listener(value) } }
        }
    }

    private fun updateNotification(progress: PatchScanProgress) {
        if (!running) return
        val text = getString(
            R.string.patch_import_scanning_file,
            progress.entryName,
            progress.entryPercent,
            progress.entriesDone,
            Formatter.formatShortFileSize(this, progress.bytesRead),
        )
        if (progress.entryPercent == lastNotificationPercent && text == lastNotificationText) return
        lastNotificationPercent = progress.entryPercent
        lastNotificationText = text
        notify(text, progress.entryPercent, true)
    }

    private fun notify(text: String, percent: Int, busy: Boolean) {
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        runCatching { manager.notify(NOTIFICATION_ID, buildNotification(text, percent, busy)) }
    }

    private fun cancelNotification() {
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        runCatching { manager.cancel(NOTIFICATION_ID) }
    }

    private fun buildNotification(
        text: String,
        percent: Int,
        busy: Boolean,
        holding: Boolean = false,
    ): Notification {
        val open = PendingIntent.getActivity(
            this,
            2,
            Intent(this, PatchImportActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP)
                .putExtra(PatchImportActivity.EXTRA_FROM_SCAN_NOTIFICATION, true),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val builder = Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle(getString(R.string.patch_install_notification_title))
            .setContentText(text)
            .setStyle(Notification.BigTextStyle().bigText(text))
            .setContentIntent(open)
            .setOnlyAlertOnce(true)
            .setOngoing(busy)
            .setAutoCancel(!busy)
            .setShowWhen(false)
        if (!busy) builder.setTimeoutAfter(FINISHED_NOTIFICATION_MS)
        if (busy || holding) {
            val cancel = PendingIntent.getService(
                this,
                3,
                Intent(this, PatchScanService::class.java).setAction(ACTION_CANCEL),
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
            )
            builder
                .addAction(
                    Notification.Action.Builder(
                        Icon.createWithResource(
                            this,
                            android.R.drawable.ic_menu_close_clear_cancel,
                        ),
                        getString(R.string.cancel),
                        cancel,
                    ).build(),
                )
                .setProgress(100, percent.coerceIn(0, 100), false)
        }
        return builder.build()
    }

    private fun startForegroundCompat(notification: Notification) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            startForeground(
                NOTIFICATION_ID,
                notification,
                ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC,
            )
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
    }

    private fun acquireWakeLock() {
        if (wakeLock != null) return
        val power = getSystemService(Context.POWER_SERVICE) as PowerManager
        wakeLock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, WAKE_LOCK).apply {
            setReferenceCounted(false)
            acquire(24L * 60 * 60 * 1000)
        }
    }

    private fun releaseWakeLock() {
        runCatching { wakeLock?.takeIf { it.isHeld }?.release() }
        wakeLock = null
    }

    companion object {
        private const val CHANNEL = "pes17-patch-install"
        // Separate from the install service so each service can remove its
        // own finished notification without touching the other's progress.
        internal const val NOTIFICATION_ID = 0x5041
        private const val FINISHED_NOTIFICATION_MS = 10_000L
        private const val WAKE_LOCK = "pes17:patch-scan"
        const val ACTION_START = "patch_scan.start"
        const val ACTION_CANCEL = "patch_scan.cancel"
        const val ACTION_CONSUME = "patch_scan.consume"
        private const val EXTRA_FAST = "patch_scan.fast"
        private const val HOLD_TIMEOUT_MS = 30L * 60 * 1000

        @Volatile
        var holdingResult: Boolean = false
            private set

        @Volatile
        var runningNow: Boolean = false
            private set

        @Volatile
        internal var lastSnapshot: Snapshot? = null
            private set

        internal fun start(context: Context, spec: PatchSourceSpec, fast: Boolean = false) {
            val intent = spec.put(
                Intent(context, PatchScanService::class.java).setAction(ACTION_START),
            ).putExtra(EXTRA_FAST, fast)
            ContextCompat.startForegroundService(context, intent)
        }

        fun cancel(context: Context) {
            runCatching {
                context.startService(
                    Intent(context, PatchScanService::class.java).setAction(ACTION_CANCEL),
                )
            }
        }

        fun clearResult(context: Context) {
            if (runningNow) return
            lastSnapshot = null
            if (holdingResult) {
                runCatching {
                    context.startService(
                        Intent(context, PatchScanService::class.java)
                            .setAction(ACTION_CONSUME),
                    )
                }
            }
        }
    }
}
