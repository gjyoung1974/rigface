import SwiftUI

/// RADIO: which radio to use, and where the spots come from.
struct RadioSheet: View {
    @EnvironmentObject private var model: PanelModel
    @Environment(\.dismiss) private var dismiss
    @State private var address = ""
    @State private var pota = false
    @State private var cluster = ""
    @State private var call = ""
    @State private var age = 30
    @State private var spotError: String?
    @State private var qmxPresent = false
    @State private var iqSwap = false
    @State private var txAudio = true
    @State private var micGain = 4.0

    private var panel: RFPanel { model.panel }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField("192.168.1.50", text: $address)
                        .keyboardType(.numbersAndPunctuation)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                    Button("Connect") {
                        panel.connect(address.trimmingCharacters(in: .whitespaces))
                        dismiss()
                    }
                    .disabled(address.trimmingCharacters(in: .whitespaces).isEmpty)
                    Button("Search the network") {
                        panel.search()
                        dismiss()
                    }
                    Button("Demo: a simulated band") {
                        panel.startDemo()
                        dismiss()
                    }
                    Button("Disconnect", role: .destructive) {
                        panel.disconnect()
                        dismiss()
                    }
                } header: {
                    Text("Radio")
                } footer: {
                    Text("An HPSDR Protocol 1 radio (Hermes, Hermes Lite 2, Angelia, Orion...) by its address. "
                         + "Searching needs the radio on this network and Local Network access allowed for Rigface.")
                }
                Section {
                    Button(qmxPresent ? "Connect to the QMX" : "No QMX found") {
                        panel.setQmxIqSwap(iqSwap, txAudio: txAudio, micGain: micGain, connect: true)
                        dismiss()
                    }
                    .disabled(!qmxPresent)
                    Toggle("Send this iPad's microphone", isOn: $txAudio)
                    Toggle("Swap I and Q", isOn: $iqSwap)
                    HStack {
                        Text("Microphone gain")
                        Slider(value: $micGain, in: 0.5...20)
                        Text(String(format: "%.1f", micGain))
                            .monospacedDigit()
                            .frame(width: 44, alignment: .trailing)
                    }
                    Button("Save") {
                        panel.setQmxIqSwap(iqSwap, txAudio: txAudio, micGain: micGain, connect: false)
                        dismiss()
                    }
                } header: {
                    Text("QMX on USB")
                } footer: {
                    Text("A QRP Labs QMX or QMX+ plugged into this iPad. Switch its driver on first: "
                         + "Settings, Apps, Rigface, Drivers. The receiver plays through the speaker or headphones; "
                         + "the radio's own sound card carries the I/Q in and your voice out.")
                }
                Section {
                    Toggle("POTA activators", isOn: $pota)
                    TextField("DX cluster: host:port", text: $cluster)
                        .keyboardType(.URL)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                    TextField("Your callsign (the cluster login)", text: $call)
                        .textInputAutocapitalization(.characters)
                        .autocorrectionDisabled()
                    Stepper("Show for \(age) minutes", value: $age, in: 5...120, step: 5)
                    if let spotError {
                        Text(spotError).foregroundStyle(.red)
                    }
                    Button("Save spots") {
                        spotError = panel.setSpotsPota(pota, cluster: cluster.trimmingCharacters(in: .whitespaces),
                                                       call: call.trimmingCharacters(in: .whitespaces), age: age)
                        if spotError == nil {
                            dismiss()
                        }
                    }
                } header: {
                    Text("Spots on the scope")
                }
            }
            .navigationTitle("Radio")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }
                }
            }
        }
        .onAppear {
            address = panel.radioAddress
            pota = panel.spotsPota
            cluster = panel.spotsCluster
            call = panel.spotsCall
            age = max(5, min(120, panel.spotsAge))
            qmxPresent = panel.qmxPresent
            iqSwap = panel.qmxIqSwap
            txAudio = panel.qmxTxAudio
            micGain = panel.micGain
        }
    }
}
