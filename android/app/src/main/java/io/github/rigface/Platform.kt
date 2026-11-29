package io.github.rigface

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.media.AudioDeviceCallback
import android.media.AudioDeviceInfo
import android.media.AudioManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import java.lang.ref.WeakReference
import java.net.HttpURLConnection
import java.net.URL

/**
 * What only the Android framework can tell or do for the native code: which
 * sound device is which, permissions, the QMX's USB port, HTTPS. The
 * `@JvmStatic` functions are called from C++ (android/app/src/main/cpp), on
 * any thread.
 */
object Platform {
    private lateinit var app: Context
    private lateinit var audio: AudioManager
    private val main = Handler(Looper.getMainLooper())
    private var activity = WeakReference<MainActivity>(null)

    /** Android 17 on: reaching a radio on the local network needs the user's leave. */
    const val LOCAL_NETWORK = "android.permission.ACCESS_LOCAL_NETWORK"

    fun init(activity: MainActivity) {
        this.activity = WeakReference(activity)
        if (::app.isInitialized) {
            return
        }
        app = activity.applicationContext
        audio = app.getSystemService(AudioManager::class.java)
        audio.registerAudioDeviceCallback(object : AudioDeviceCallback() {
            override fun onAudioDevicesAdded(added: Array<out AudioDeviceInfo>) = audioRoutesChanged()
            override fun onAudioDevicesRemoved(removed: Array<out AudioDeviceInfo>) = audioRoutesChanged()
        }, main)
        QmxUsb.init(app)
    }

    /** Headphones in or out, the radio plugged in or gone: streams look again at where they go. */
    @JvmStatic
    private external fun audioRoutesChanged()

    // ---- permissions

    private fun granted(permission: String) =
        app.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED

    private fun ask(permission: String) {
        main.post { activity.get()?.ask(permission) }
    }

    /** Whether the app may record (a radio's sound card counts); if not, the user is asked. */
    @JvmStatic
    fun mayRecord(): Boolean {
        if (granted(Manifest.permission.RECORD_AUDIO)) {
            return true
        }
        ask(Manifest.permission.RECORD_AUDIO)
        return false
    }

    fun localNetworkAllowed() = Build.VERSION.SDK_INT < 37 || granted(LOCAL_NETWORK)

    /**
     * Do something that reaches a radio on the local network: now if the app
     * may, else once the user has said it may (they are asked).
     */
    fun onLocalNetwork(action: () -> Unit) {
        if (localNetworkAllowed()) {
            action()
        } else {
            waiting = action
            ask(LOCAL_NETWORK)
        }
    }

    private var waiting: (() -> Unit)? = null

    /** The user answered onLocalNetwork()'s question (from the activity). */
    fun localNetworkAnswered(granted: Boolean) {
        val action = waiting
        waiting = null
        if (granted) action?.invoke()
    }

    // ---- sound devices

    private fun isUsb(d: AudioDeviceInfo) =
        d.type == AudioDeviceInfo.TYPE_USB_DEVICE || d.type == AudioDeviceInfo.TYPE_USB_HEADSET

    /** The sound card of the radio on USB, among these devices. */
    private fun radioCard(devices: Array<AudioDeviceInfo>): AudioDeviceInfo? {
        val name = QmxUsb.productName() ?: return null     // no QMX plugged in
        val usb = devices.filter(::isUsb)
        return usb.firstOrNull { name.isNotEmpty() && it.productName.toString().contains(name, ignoreCase = true) }
            ?: usb.firstOrNull()
    }

    /** The first device of the earliest of these types that there is. */
    private fun pick(devices: List<AudioDeviceInfo>, vararg types: Int): AudioDeviceInfo? =
        types.asList().firstNotNullOfOrNull { type -> devices.firstOrNull { it.type == type } }

    /**
     * The device to open: 0 for listening, 1 for the microphone, 2 and 3 for
     * the output and input of the radio's sound card. Returns its id, 0 for
     * Android's own choice, or -1 if the radio's sound card is not there.
     *
     * With a radio's sound card plugged in, Android would play the receiver
     * into it and take the microphone from it: then listening and the
     * microphone are sent elsewhere by name.
     */
    @JvmStatic
    fun audioDevice(kind: Int): Int {
        val outs = audio.getDevices(AudioManager.GET_DEVICES_OUTPUTS)
        val ins = audio.getDevices(AudioManager.GET_DEVICES_INPUTS)
        return when (kind) {
            0 -> {
                val radio = radioCard(outs) ?: return 0
                pick(
                    outs.filter { it !== radio },
                    AudioDeviceInfo.TYPE_BLUETOOTH_A2DP, AudioDeviceInfo.TYPE_WIRED_HEADPHONES,
                    AudioDeviceInfo.TYPE_WIRED_HEADSET, AudioDeviceInfo.TYPE_USB_HEADSET,
                    AudioDeviceInfo.TYPE_BUILTIN_SPEAKER,
                )?.id ?: 0
            }
            1 -> {
                val radio = radioCard(ins) ?: return 0
                pick(
                    ins.filter { it !== radio },
                    AudioDeviceInfo.TYPE_WIRED_HEADSET, AudioDeviceInfo.TYPE_USB_HEADSET,
                    AudioDeviceInfo.TYPE_BUILTIN_MIC,
                )?.id ?: 0
            }
            2 -> radioCard(outs)?.id ?: -1
            else -> radioCard(ins)?.id ?: -1
        }
    }

    private var volumeBefore = -1

    /**
     * Android applies its media volume to what is played into the radio's
     * sound card, so transmit audio would be as quiet as the slider. full:
     * turn it right up, remembering where it was; else put it back.
     *
     * The volume is that of wherever Android sends music, which is the
     * radio's sound card unless headphones are in the way: then it is left
     * alone, rather than deafen whoever wears them.
     */
    @JvmStatic
    @Synchronized
    fun radioVolume(full: Boolean) {
        try {
            val stream = AudioManager.STREAM_MUSIC
            if (!full) {
                if (volumeBefore >= 0) audio.setStreamVolume(stream, volumeBefore, 0)
                volumeBefore = -1
                return
            }
            val outs = audio.getDevices(AudioManager.GET_DEVICES_OUTPUTS)
            // (asking Android where music goes is no use: it says the speaker for a
            // few seconds after anything has played there, the radio otherwise)
            radioCard(outs) ?: return
            val music = outs.none {
                it.type == AudioDeviceInfo.TYPE_BLUETOOTH_A2DP || it.type == AudioDeviceInfo.TYPE_WIRED_HEADPHONES
                    || it.type == AudioDeviceInfo.TYPE_WIRED_HEADSET
            }
            val max = audio.getStreamMaxVolume(stream)
            val now = audio.getStreamVolume(stream)
            if (music && now < max) {
                if (volumeBefore < 0) volumeBefore = now
                audio.setStreamVolume(stream, max, 0)
            }
            android.util.Log.i("rigface", "media volume for transmit: was $now of $max, no headphones: $music, now ${audio.getStreamVolume(stream)}")
        } catch (e: Exception) {
            // Do Not Disturb can forbid it: the over goes out at the slider's level
        }
    }

    // ---- the QMX's USB port (QmxUsb.kt)

    @JvmStatic
    fun qmxPresent(): Boolean = QmxUsb.present()

    /** A descriptor for the CAT port's bytes; -1: no QMX, -2: the user is being asked, -3: it failed. */
    @JvmStatic
    fun qmxOpen(): Int = QmxUsb.open()

    // ---- HTTPS, for the POTA spots

    /** GET `url`: the HTTP status, with the body in out[0]; or 0, with what went wrong there. */
    @JvmStatic
    fun httpsGet(url: String, out: Array<String?>): Int {
        var conn: HttpURLConnection? = null
        return try {
            conn = URL(url).openConnection() as HttpURLConnection
            conn.connectTimeout = 20_000
            conn.readTimeout = 20_000
            conn.useCaches = false
            conn.setRequestProperty("User-Agent", "rigface")
            conn.setRequestProperty("Accept", "application/json")
            val code = conn.responseCode
            if (code == 200) {
                out[0] = conn.inputStream.use { it.readBytes().toString(Charsets.UTF_8) }
            }
            code
        } catch (e: Exception) {
            out[0] = e.localizedMessage ?: e.javaClass.simpleName
            0
        } finally {
            conn?.disconnect()
        }
    }
}
