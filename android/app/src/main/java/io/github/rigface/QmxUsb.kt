package io.github.rigface

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbEndpoint
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager
import android.hardware.usb.UsbRequest
import android.os.Build
import android.os.ParcelFileDescriptor
import android.system.Os
import android.system.OsConstants
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.nio.ByteBuffer
import kotlin.concurrent.thread

/**
 * The QMX's CAT port on USB. Android gives an app no serial ports, but it
 * does give it the USB device: the port is a CDC ACM interface, whose two
 * bulk endpoints are read and written here and put on a socket for the
 * native QMX code (qmx_usb_android.cpp), which then sees a serial port.
 *
 * The radio's sound card is left to Android, which has it as a USB audio
 * device.
 */
object QmxUsb {
    // as in the iPad's driver (ios/Driver/Info.plist): not yet checked against a radio,
    // so a device that calls itself a QMX is taken as one too
    private const val VENDOR = 0x0483
    private const val PRODUCT = 0xA34C
    private const val PERMISSION = "io.github.rigface.USB_PERMISSION"
    private const val SET_CONTROL_LINE_STATE = 0x22

    private lateinit var app: Context
    private lateinit var usb: UsbManager
    private var link: Link? = null

    fun init(context: Context) {
        app = context
        usb = context.getSystemService(UsbManager::class.java)
        val answered = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                // the user said yes: go on with the connection that asked
                if (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) {
                    Panel.connect("qmx")
                }
            }
        }
        if (Build.VERSION.SDK_INT >= 33) {
            context.registerReceiver(answered, IntentFilter(PERMISSION), Context.RECEIVER_NOT_EXPORTED)
        } else {
            context.registerReceiver(answered, IntentFilter(PERMISSION))
        }
    }

    fun isQmx(d: UsbDevice) =
        (d.vendorId == VENDOR && d.productId == PRODUCT) || d.productName?.contains("QMX", ignoreCase = true) == true

    private fun device(): UsbDevice? = try {
        usb.deviceList.values.firstOrNull(::isQmx)
    } catch (e: Exception) {
        null
    }

    fun present() = device() != null

    /** What the radio calls itself (its sound card has the same name); null if there is none. */
    fun productName(): String? = device()?.let { it.productName ?: "" }

    private fun ask(d: UsbDevice) {
        val flags = if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0
        usb.requestPermission(d, PendingIntent.getBroadcast(app, 0, Intent(PERMISSION).setPackage(app.packageName), flags))
    }

    /** See Platform.qmxOpen(). */
    @Synchronized
    fun open(): Int {
        val d = device() ?: return -1
        if (!usb.hasPermission(d)) {
            ask(d)
            return -2
        }
        link?.stop()                       // the last connection, if it has not gone yet
        link = null
        // A QMX can show up to three serial ports: CAT is the first. Each is a
        // data interface with the two bulk endpoints, after its control interface.
        val interfaces = (0 until d.interfaceCount).map(d::getInterface)
        val data = interfaces.filter { it.interfaceClass == UsbConstants.USB_CLASS_CDC_DATA && bulk(it, true) != null && bulk(it, false) != null }
            .minByOrNull { it.id } ?: return -3
        val control = interfaces.filter { it.interfaceClass == UsbConstants.USB_CLASS_COMM && it.id < data.id }
            .maxByOrNull { it.id }
        val conn = usb.openDevice(d) ?: return -3
        if (!conn.claimInterface(data, true)) {
            conn.close()
            return -3
        }
        if (control != null && conn.claimInterface(control, true)) {
            // The QMX can be set to key or PTT from DTR: never hold it (or RTS) asserted.
            conn.controlTransfer(0x21, SET_CONTROL_LINE_STATE, 0, control.id, null, 0, 500)
        }
        return try {
            val pair = ParcelFileDescriptor.createSocketPair()
            link = Link(conn, data, control, bulk(data, true)!!, bulk(data, false)!!, pair[0]).also { it.start() }
            pair[1].detachFd()             // the native code's end: its to close
        } catch (e: IOException) {
            conn.close()
            -3
        }
    }

    private fun bulk(f: UsbInterface, input: Boolean): UsbEndpoint? =
        (0 until f.endpointCount).map(f::getEndpoint).firstOrNull {
            it.type == UsbConstants.USB_ENDPOINT_XFER_BULK
                && (it.direction == UsbConstants.USB_DIR_IN) == input
        }

    /** One open port: the USB connection and our end of the socket, with a thread each way. */
    private class Link(
        val conn: UsbDeviceConnection,
        val data: UsbInterface,
        val control: UsbInterface?,
        val input: UsbEndpoint,
        val output: UsbEndpoint,
        val socket: ParcelFileDescriptor,
    ) {
        private var stopped = false
        private var running = 2
        @Volatile private var reading: UsbRequest? = null

        fun start() {
            thread(name = "qmx-usb-in") { fromRadio() }
            thread(name = "qmx-usb-out") { toRadio() }
        }

        /** The radio's bytes onto the socket, until the radio or the port goes. */
        private fun fromRadio() {
            val request = UsbRequest()
            try {
                if (request.initialize(conn, input)) {
                    reading = request
                    val out = FileOutputStream(socket.fileDescriptor)
                    val buf = ByteBuffer.allocate(maxOf(64, input.maxPacketSize))
                    // queued requests, not bulkTransfer with a timeout: that can drop
                    // what arrives just as the timeout does
                    while (!stopped) {
                        buf.clear()
                        if (!request.queue(buf)) break
                        if (conn.requestWait() !== request) break
                        if (buf.position() > 0) {
                            out.write(buf.array(), 0, buf.position())
                        }
                    }
                }
            } catch (e: Exception) {
                // unplugged, or the native code closed its end
            } finally {
                reading = null
                request.close()
                done()
            }
        }

        /** The QMX code's writes, to the radio, until it closes its end. */
        private fun toRadio() {
            try {
                val from = FileInputStream(socket.fileDescriptor)
                val buf = ByteArray(256)
                while (true) {
                    val n = from.read(buf)
                    if (n <= 0) break
                    var at = 0
                    while (at < n) {
                        val sent = conn.bulkTransfer(output, buf, at, n - at, 1000)
                        if (sent <= 0) throw IOException("USB write failed")
                        at += sent
                    }
                }
            } catch (e: Exception) {
            } finally {
                done()
            }
        }

        /** Wake both threads and let the device go: the QMX code reads end-of-file. */
        @Synchronized
        fun stop() {
            if (stopped) return
            stopped = true
            try {
                Os.shutdown(socket.fileDescriptor, OsConstants.SHUT_RDWR)
            } catch (e: Exception) {
            }
            try {
                reading?.cancel()
            } catch (e: Exception) {
            }
            control?.let(conn::releaseInterface)
            conn.releaseInterface(data)
            conn.close()
        }

        @Synchronized
        private fun done() {
            stop()
            if (--running == 0) {
                socket.close()
            }
        }
    }
}
