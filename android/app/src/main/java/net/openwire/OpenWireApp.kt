package net.openwire

import android.app.Application
import android.content.Context
import java.io.File
import java.io.PrintWriter
import java.io.StringWriter

/**
 * Last-chance crash record.
 *
 * An uncaught exception still kills the process, but the reason is kept so the
 * next launch can show it instead of the app just vanishing. This exists because
 * "it crashes and closes when I connect" is not a bug report, and a stack trace
 * on screen is.
 */
class OpenWireApp : Application() {

    override fun onCreate() {
        super.onCreate()
        installHandler()
        lastCrash = prefs(this).getString(KEY, "") ?: ""
    }

    private fun installHandler() {
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, error ->
            val trace = StringWriter()
            error.printStackTrace(PrintWriter(trace))
            val text = error.javaClass.simpleName + ": " + (error.message ?: "") + "\n" +
                trace.toString().lineSequence().take(6).joinToString("\n")
            lastCrash = text
            try {
                prefs(this).edit().putString(KEY, text).apply()
                File(filesDir, "last-crash.txt").writeText(text)
            } catch (_: Throwable) {
            }
            previous?.uncaughtException(thread, error)
        }
    }

    companion object {
        private const val KEY = "last_crash"

        @Volatile var lastCrash: String = ""
            private set

        private fun prefs(c: Context) =
            c.getSharedPreferences("openwire", Context.MODE_PRIVATE)

        fun clearCrash(c: Context) {
            lastCrash = ""
            try {
                prefs(c).edit().remove(KEY).apply()
                File(c.filesDir, "last-crash.txt").delete()
            } catch (_: Throwable) {
            }
        }
    }
}
