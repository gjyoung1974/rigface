package io.github.rigface

import android.content.Intent
import android.hardware.usb.UsbManager
import android.os.Bundle
import android.view.KeyEvent
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.material3.MaterialTheme
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import io.github.rigface.ui.PanelScreen
import io.github.rigface.ui.SheetColors

/**
 * The front panel, full screen. For screenshots and tests it takes two
 * extras: `--ez demo true` starts with the simulated band, `--ez radio true`
 * opens the RADIO sheet at once.
 */
class MainActivity : ComponentActivity() {
    // asking the user: Platform.kt says when
    private val askToRecord = registerForActivityResult(ActivityResultContracts.RequestPermission()) {}
    private val askForNetwork = registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
        Platform.localNetworkAnswered(granted)
    }

    fun ask(permission: String) {
        (if (permission == Platform.LOCAL_NETWORK) askForNetwork else askToRecord).launch(permission)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        Platform.init(this)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        WindowCompat.getInsetsController(window, window.decorView).apply {
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsetsCompat.Type.systemBars())
        }
        val demo = intent.getBooleanExtra("demo", false)
        Panel.start(this, demo)
        // the radio used last is on the local network, most likely: if that
        // is closed to us, ask now and try again once it is open
        if (!demo && !Platform.localNetworkAllowed()) {
            Platform.onLocalNetwork { Panel.retry() }
        }
        val radioSheet = intent.getBooleanExtra("radio", false)
        setContent {
            MaterialTheme(colorScheme = SheetColors) {
                PanelScreen(radioSheet)
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        if (intent.getBooleanExtra("demo", false)) {
            Panel.startDemo()
        }
        // a QMX was plugged in and Android brought it here: use it, unless a radio is playing
        if (intent.action == UsbManager.ACTION_USB_DEVICE_ATTACHED && !Panel.meters.live) {
            Panel.connect("qmx")
        }
    }

    override fun onStop() {
        super.onStop()
        Panel.enteredBackground()
    }

    override fun onDestroy() {
        if (isFinishing) {
            Panel.stop()
        }
        super.onDestroy()
    }

    // a hardware keyboard: digits and Enter type a frequency, the arrows
    // tune, F1..F8 send the CW memories (as on the desktop)
    override fun onKeyDown(code: Int, event: KeyEvent): Boolean {
        val name = when (code) {
            in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> (code - KeyEvent.KEYCODE_0).toString()
            in KeyEvent.KEYCODE_NUMPAD_0..KeyEvent.KEYCODE_NUMPAD_9 -> (code - KeyEvent.KEYCODE_NUMPAD_0).toString()
            KeyEvent.KEYCODE_PERIOD, KeyEvent.KEYCODE_NUMPAD_DOT -> "."
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> "Return"
            KeyEvent.KEYCODE_ESCAPE -> "Escape"
            KeyEvent.KEYCODE_DEL -> "BackSpace"
            KeyEvent.KEYCODE_DPAD_LEFT -> "Left"
            KeyEvent.KEYCODE_DPAD_RIGHT -> "Right"
            KeyEvent.KEYCODE_DPAD_UP -> "Up"
            KeyEvent.KEYCODE_DPAD_DOWN -> "Down"
            in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F8 -> "F${code - KeyEvent.KEYCODE_F1 + 1}"
            else -> null
        }
        return (name != null && Panel.press(name)) || super.onKeyDown(code, event)
    }
}
