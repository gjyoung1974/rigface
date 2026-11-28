package io.github.rigface.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import io.github.rigface.Panel
import io.github.rigface.Platform
import java.util.Locale

/** RADIO: which radio to use, and where the spots come from. */
@Composable
fun RadioSheet(dismiss: () -> Unit) {
    Dialog(onDismissRequest = dismiss, properties = DialogProperties(usePlatformDefaultWidth = false)) {
        Surface(Modifier.padding(16.dp).widthIn(max = 560.dp), RoundedCornerShape(12.dp)) {
            RadioForm(dismiss)
        }
    }
}

@Composable
private fun RadioForm(dismiss: () -> Unit) {
    val was = remember { Panel.radioSettings() }
    var address by remember { mutableStateOf(was.radio.takeUnless { it.startsWith("qmx") } ?: "") }
    var pota by remember { mutableStateOf(was.spotsPota) }
    var cluster by remember { mutableStateOf(was.spotsCluster) }
    var call by remember { mutableStateOf(was.spotsCall) }
    var age by remember { mutableStateOf(was.spotsAge.coerceIn(5, 120)) }
    var spotError by remember { mutableStateOf<String?>(null) }
    var iqSwap by remember { mutableStateOf(was.qmxIqSwap) }
    var txAudio by remember { mutableStateOf(was.qmxTxAudio) }
    var micGain by remember { mutableStateOf(was.micGain.toFloat()) }

    /** A radio on the network: Android 17 wants the user's leave first, and connects once it has it. */
    fun onNetwork(go: () -> Unit) {
        Platform.onLocalNetwork(go)
        dismiss()
    }

    Column(
        Modifier.verticalScroll(rememberScrollState()).padding(horizontal = 20.dp, vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("Radio", Modifier.weight(1f), style = MaterialTheme.typography.titleLarge)
            TextButton(onClick = dismiss) { Text("Done") }
        }

        Section(
            "Radio",
            "An HPSDR Protocol 1 radio (Hermes, Hermes Lite 2, Angelia, Orion...) by its address. "
                + "Searching needs the radio on this network, and Rigface allowed to use the local network.",
        ) {
            OutlinedTextField(
                address, { address = it }, Modifier.fillMaxWidth(), singleLine = true,
                placeholder = { Text("192.168.1.50") },
                keyboardOptions = KeyboardOptions(autoCorrectEnabled = false, keyboardType = KeyboardType.Uri),
            )
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Button({ onNetwork { Panel.connect(address.trim()) } }, enabled = address.isNotBlank()) {
                    Text("Connect")
                }
                OutlinedButton({ onNetwork { Panel.search() } }) { Text("Search the network") }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton({
                    Panel.startDemo()
                    dismiss()
                }) { Text("Demo: a simulated band") }
                TextButton({
                    Panel.disconnect()
                    dismiss()
                }) { Text("Disconnect", color = MaterialTheme.colorScheme.error) }
            }
        }

        Section(
            "QMX on USB",
            "A QRP Labs QMX or QMX+ plugged into this device's USB port. Android asks once whether Rigface may "
                + "use it. The receiver plays through the speaker or headphones; the radio's own sound card "
                + "carries the I/Q in and your voice out.",
        ) {
            Button({
                Panel.setQmx(iqSwap, txAudio, micGain.toDouble(), true)
                dismiss()
            }, enabled = was.qmxPresent) { Text(if (was.qmxPresent) "Connect to the QMX" else "No QMX found") }
            Toggle("Send this device's microphone", txAudio) { txAudio = it }
            Toggle("Swap I and Q", iqSwap) { iqSwap = it }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Microphone gain")
                Slider(micGain, { micGain = it }, Modifier.weight(1f).padding(horizontal = 12.dp), valueRange = 0.5f..20f)
                Text(String.format(Locale.US, "%.1f", micGain))
            }
            OutlinedButton({
                Panel.setQmx(iqSwap, txAudio, micGain.toDouble(), false)
                dismiss()
            }) { Text("Save") }
        }

        Section("Spots on the scope", null) {
            Toggle("POTA activators", pota) { pota = it }
            OutlinedTextField(
                cluster, { cluster = it }, Modifier.fillMaxWidth(), singleLine = true,
                label = { Text("DX cluster: host:port") },
                keyboardOptions = KeyboardOptions(autoCorrectEnabled = false, keyboardType = KeyboardType.Uri),
            )
            OutlinedTextField(
                call, { call = it }, Modifier.fillMaxWidth(), singleLine = true,
                label = { Text("Your callsign (the cluster login)") },
                keyboardOptions = KeyboardOptions(
                    autoCorrectEnabled = false, capitalization = KeyboardCapitalization.Characters,
                ),
            )
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Show for $age minutes", Modifier.weight(1f))
                OutlinedButton({ age = (age - 5).coerceAtLeast(5) }) { Text("−") }
                Spacer(Modifier.width(8.dp))
                OutlinedButton({ age = (age + 5).coerceAtMost(120) }) { Text("+") }
            }
            spotError?.let { Text(it, color = MaterialTheme.colorScheme.error) }
            Button({
                spotError = Panel.setSpots(pota, cluster.trim(), call.trim(), age)
                if (spotError == null) dismiss()
            }) { Text("Save spots") }
        }
    }
}

@Composable
private fun Section(title: String, footer: String?, content: @Composable ColumnScope.() -> Unit) {
    Column(Modifier.padding(top = 10.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Text(title.uppercase(), style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.primary)
        content()
        if (footer != null) {
            Text(footer, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

@Composable
private fun Toggle(label: String, on: Boolean, set: (Boolean) -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(label, Modifier.weight(1f))
        Switch(on, set)
    }
}
