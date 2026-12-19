// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Handler
import android.os.IBinder
import android.os.Looper

/**
 * Keeps a build of a game's code going when the player leaves the app (a build takes minutes):
 * a foreground service with a notification showing its progress, which Android doesn't stop the
 * way it stops an app in the background. It is the one that polls the build (the core's
 * buildPoll reports "finished" once); the main screen's dialog shows what it last read (state).
 */
class BuildService : Service() {
    companion object {
        private const val CHANNEL = "builds"
        private const val ONGOING = 1
        private const val DONE = 2
        private const val EXTRA_RELEASE = "release"
        private const val EXTRA_TITLE = "title"
        private const val ACTION_CANCEL = "cancel"

        /** The build's last state, as NativeLibrary.buildPoll gives it (null before the first poll). */
        @Volatile var state: Array<String>? = null
        @Volatile var running = false

        /** Starts following a build the core has just started. */
        fun start(context: Context, release: String, title: String) {
            state = null
            running = true
            context.startForegroundService(Intent(context, BuildService::class.java)
                .putExtra(EXTRA_RELEASE, release).putExtra(EXTRA_TITLE, title))
        }
    }

    private val ui = Handler(Looper.getMainLooper())
    private var release = ""
    private var title = ""

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_CANCEL) {
            NativeLibrary.buildCancel()
            return START_NOT_STICKY
        }
        release = intent?.getStringExtra(EXTRA_RELEASE) ?: release
        title = intent?.getStringExtra(EXTRA_TITLE) ?: title
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(NotificationChannel(CHANNEL, getString(R.string.builds_channel), NotificationManager.IMPORTANCE_LOW))
        startForeground(ONGOING, progress(getString(R.string.build_starting), 0, 0), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        ui.removeCallbacks(poll)
        ui.post(poll)
        return START_NOT_STICKY
    }

    private fun open(): PendingIntent = PendingIntent.getActivity(this, 0,
        Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP), PendingIntent.FLAG_IMMUTABLE)

    private fun progress(text: String, done: Long, total: Long): Notification {
        val cancel = PendingIntent.getService(this, 1, Intent(this, BuildService::class.java).setAction(ACTION_CANCEL),
            PendingIntent.FLAG_IMMUTABLE)
        return Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle(getString(R.string.building_title, title))
            .setContentText(text)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(open())
            .setProgress(if (total > 0) 1000 else 0, if (total > 0) (done * 1000 / total).toInt() else 0, total <= 0)
            .addAction(Notification.Action.Builder(null, getString(R.string.cancel), cancel).build())
            .build()
    }

    private val poll = object : Runnable {
        override fun run() {
            // [running, step, steps, done, total, text, finished (once), ok, message, log]
            val s = NativeLibrary.buildPoll(release)
            state = s
            val nm = getSystemService(NotificationManager::class.java)
            if (s[6] == "1" || s[0] == "0") {
                running = false
                val all = s.size > 10   // (Build all: the queue's summary)
                if (s[6] == "1") nm.notify(DONE, Notification.Builder(this@BuildService, CHANNEL)
                    .setSmallIcon(if (s[7] == "1") android.R.drawable.stat_sys_download_done else android.R.drawable.stat_notify_error)
                    .setContentTitle(if (all) getString(R.string.build_all_done) else
                        getString(if (s[7] == "1") R.string.build_done_short else R.string.build_failed_short, title))
                    .setContentText(if (all) s[8] else if (s[7] == "1") getString(R.string.build_done, title) else s[8])
                    .setContentIntent(open())
                    .setAutoCancel(true)
                    .build())
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf()
                return
            }
            val done = s[3].toLong(); val total = s[4].toLong()
            // (Build all: which game, of how many)
            if (s.size > 10) title = getString(R.string.build_all_game, s[10], s[11], s[12])
            nm.notify(ONGOING, progress(if (total > 0) "${s[5]} ($done / $total)" else s[5], done, total))
            ui.postDelayed(this, 500)
        }
    }

    override fun onTimeout(startId: Int, fgsType: Int) {
        // (Android's limit for this kind of service: the build goes on as long as the app is around)
        stopForeground(STOP_FOREGROUND_DETACH)
    }

    override fun onDestroy() {
        ui.removeCallbacks(poll)
        super.onDestroy()
    }
}
