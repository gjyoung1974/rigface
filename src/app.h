// Rigface: GTK4 front panel for HPSDR radios and the QRP Labs QMX.
//
// The operating logic is PanelCore (core.h); this is its window: the widgets,
// the settings dialogs, and drawing what the core says.
#pragma once

#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtk/gtk.h>

#include "core.h"
#include "widgets.h"

namespace rigface {

/// A front panel key; `value` is the lower line of the two-line FUNC keys.
struct Key {
    GtkWidget *button = nullptr;
    GtkWidget *value = nullptr;
};

/// The window. Everything here belongs to the GTK main thread.
class Panel : public PanelCore {
public:
    Panel(GtkApplication *app, const Args &args);
    ~Panel() override;

    /// A click (snap) or drag on the scope.
    void on_scope_tune(double f, bool snap) { PanelCore::on_scope_tune(f, snap, scope->hz_per_px()); }
    bool on_key(guint keyval, GdkModifierType state);

    // ---- settings windows
    void show_qmx_settings();
    void show_cw_memories();
    void show_qmx_menu();
    void show_audio_settings();
    void show_spots_settings();
    void show_transverters();
    GtkWidget *settings_win = nullptr;     // a settings window while it is open

    GtkApplication *app;
    GtkWidget *win = nullptr;
    GtkWidget *status_label = nullptr, *version_label = nullptr, *addr_entry = nullptr;
    GtkWidget *demo_switch = nullptr;      // RADIO menu: "Demo features"
    std::vector<GtkWidget *> demo_items;   // its Demo entries, shown while that is on
    GtkWidget *b_trx = nullptr, *b_mode = nullptr, *b_fil = nullptr, *b_agc = nullptr,
              *b_gain = nullptr, *b_ovf = nullptr, *b_split = nullptr, *b_nb = nullptr,
              *b_nr = nullptr, *b_anf = nullptr, *b_apf = nullptr, *b_rit = nullptr,
              *b_xvtr = nullptr, *b_xit = nullptr, *b_sql = nullptr, *b_sub = nullptr,
              *b_comp = nullptr;
    GtkWidget *swr_bar = nullptr;          // the QMX's SWR protection has locked transmit
    GtkWidget *cw_row = nullptr;           // the QMX's CW memories
    std::vector<Key> cw_keys;              // F1..F8
    GtkWidget *clock = nullptr, *vfo_label = nullptr, *sub_label = nullptr;
    std::unique_ptr<FreqDisplay> freq;
    std::unique_ptr<Meter> meter;
    std::unique_ptr<Scope> scope;
    std::unique_ptr<TxScope> txscope;      // the transmitted spectrum (HPSDR)
    std::vector<std::pair<std::string, Key>> band_keys;        // in the HF bands' order
    std::vector<std::pair<std::string, Key>> xvtr_keys;
    std::vector<std::pair<Mode, Key>> mode_keys;
    std::map<std::string, GtkWidget *> sliders;
    std::map<std::string, std::vector<GtkWidget *>> knob_rows;   // caption, slider, value
    Key k_fil, k_agc, k_nb, k_nr, k_anf, k_apf, k_step, k_span, k_ab, k_aeqb, k_split, k_tune,
        k_tx, k_peak, k_avg, k_floor, k_zoom, k_wf, k_rec, k_spot, k_wpm, k_cwstop,
        k_sql, k_sub, k_rit, k_xit, k_ritclr, k_comp, k_txbw, k_vrec, k_vplay, k_vrpt;
    GtkWidget *tx_cap = nullptr;           // the caption over COMP and TX BW
    /// The REC key: start a recording of the received audio, or finish it.
    void toggle_record();
    /// Where recordings go: rec_dir in the settings, else Rigface in the
    /// desktop's Music folder.
    std::string recordings_dir();

    Key &band_key(const std::string &name);
    Key &mode_key(Mode m);

protected:
    // ---- what the core asks to be drawn
    void show() override;                  // every readout, badge and key, from `display`
    void show_caps() override;             // keys and knobs the radio has
    void show_spots() override;            // spot_list -> the scope's flags
    void show_cw_keys() override;          // labels and lights of the CW memory keys
    void show_status() override;
    void transverters_changed() override;  // their band keys and band plan
    void on_spectrum(const std::vector<float> &power) override;
    void on_tx_spectrum(const std::vector<float> &power, int rate) override;
    void snap_floor() override;

private:
    Key key(const std::string &label, std::function<void()> cb, const char *cap = nullptr,
            std::initializer_list<const char *> classes = {});
    void build();
    GtkWidget *build_conn_menu();
    void sync_scope();                     // the scope's live / message, from the core's
    void show_rec();                       // the REC key: off, or how long it has run
    void show_voice();                     // the voice message's keys
    bool tick();
    void on_close();

    bool syncing_gain_ = false;            // a knob is being set to what the core has (RF, TONE, PITCH)
    std::string shown_addr_;               // the address last put in the RADIO menu
    GtkWidget *band_row_ = nullptr;
    guint tick_id_ = 0;
};

/// Parse the command line and run the application; the process exit status.
int run_app(int argc, char **argv);

}  // namespace rigface
