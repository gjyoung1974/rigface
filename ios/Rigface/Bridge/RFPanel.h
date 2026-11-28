// The operating logic (PanelCore, src/core.h) as Swift sees it.
//
// Everything here belongs to the main thread. `onChange` says the readouts
// and keys changed; the meter properties change with every -tick.
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/// A band key.
@interface RFBand : NSObject
@property (nonatomic, readonly) NSString *name;
@property (nonatomic, readonly) BOOL usable;       // the radio covers it
@property (nonatomic, readonly) BOOL transverter;
@end

@interface RFPanel : NSObject

/// demo: start with the simulated band rather than the radio used last.
- (instancetype)initWithDemo:(BOOL)demo NS_DESIGNATED_INITIALIZER;
- (instancetype)init NS_UNAVAILABLE;

- (void)start;
/// About 30 times a second. YES when the slow readings (status, OVF) were refreshed too.
- (BOOL)tick;
- (void)shutdown;
/// Write the settings file now (the app is going to the background).
- (void)saveSettings;

/// The readouts, badges or keys changed.
@property (nonatomic, copy, nullable) void (^onChange)(void);
/// The scope has something new to draw.
@property (nonatomic, copy, nullable) void (^onScope)(void);

// ---- what the panel shows (after onChange)
@property (nonatomic, readonly) NSString *modeName;
@property (nonatomic, readonly) NSArray<NSString *> *modes;        // those the radio has
@property (nonatomic, readonly) NSArray<RFBand *> *bands;
@property (nonatomic, readonly) NSString *band;                    // the lit band key, or ""
@property (nonatomic, readonly) int64_t readout;                   // the big frequency, Hz
@property (nonatomic, readonly, nullable) NSString *entry;         // a frequency being typed
@property (nonatomic, readonly) BOOL vfoB;
@property (nonatomic, readonly) BOOL split;
@property (nonatomic, readonly) NSString *otherVfo;                // "B  14.200.000  USB"
@property (nonatomic, readonly) BOOL tx;                           // transmitting, whoever keyed it
@property (nonatomic, readonly) BOOL txHere;                       // ... keyed from this panel
@property (nonatomic, readonly) NSInteger txKey;                   // 0 none, 1 TRANSMIT, 2 TUNE
@property (nonatomic, readonly) NSString *filterText;              // "FIL2*  2.4k"
@property (nonatomic, readonly) NSString *agc;
@property (nonatomic, readonly) NSInteger nb;
@property (nonatomic, readonly) NSInteger nr;
@property (nonatomic, readonly) BOOL anf;
@property (nonatomic, readonly) BOOL anfLive;
@property (nonatomic, readonly) BOOL anfUsable;
@property (nonatomic, readonly) NSString *apfText;                 // "OFF", "40 Hz"
@property (nonatomic, readonly) BOOL apfLive;
@property (nonatomic, readonly) BOOL cw;                           // CW mode: APF, PITCH and SPOT apply
@property (nonatomic, readonly) NSInteger pitch;
@property (nonatomic, readonly) NSString *spotText;
@property (nonatomic, readonly) NSString *stepText;
@property (nonatomic, readonly) NSString *spanText;
@property (nonatomic, readonly) BOOL canSpan;
@property (nonatomic, readonly) BOOL peak;
@property (nonatomic, readonly) NSString *avgName;
@property (nonatomic, readonly) BOOL floorAuto;
@property (nonatomic, readonly) NSString *gainText;                // "RF +20 dB", "ATT 6 dB"
@property (nonatomic, readonly, nullable) NSString *transverterText;
@property (nonatomic, readonly) BOOL hasRfGain;
@property (nonatomic, readonly) BOOL hasDrive;
@property (nonatomic, readonly) NSInteger af;
@property (nonatomic, readonly) NSInteger rfGain;
@property (nonatomic, readonly) NSInteger power;
@property (nonatomic, readonly) BOOL cwMemories;                   // the CW memory keys apply
@property (nonatomic, readonly) NSInteger cwMemoryOn;              // the one being sent, or -1
@property (nonatomic, readonly) NSInteger wpm;
- (NSString *)cwMemoryLabel:(NSInteger)n;

// ---- what -tick measured
@property (nonatomic, readonly) BOOL live;
@property (nonatomic, readonly) double dbm;
@property (nonatomic, readonly) NSString *sText;                   // "S7", "S9+20"
@property (nonatomic, readonly) double sFraction;                  // along the meter, 0..1
@property (nonatomic, readonly) double po;                         // 0..1 while transmitting
@property (nonatomic, readonly) NSString *poText;
@property (nonatomic, readonly) BOOL driving;                      // DRV / ALC apply (HPSDR, transmitting)
@property (nonatomic, readonly) double drv;
@property (nonatomic, readonly) double drvPeak;
@property (nonatomic, readonly) double alcDb;
@property (nonatomic, readonly) BOOL swrLocked;
@property (nonatomic, readonly, nullable) NSString *ritText;
@property (nonatomic, readonly) BOOL overflow;
@property (nonatomic, readonly) NSString *statusLine;

// ---- operating controls
- (void)setFrequency:(double)hz;
- (void)tuneSteps:(NSInteger)steps;
- (void)tuneBy:(int64_t)hz;
- (void)selectBand:(NSString *)name;
- (void)selectMode:(NSString *)name;
- (void)cycleFilter;
- (void)cycleAgc;
- (void)cycleNb;
- (void)cycleNr;
- (void)toggleAnf;
- (void)cycleApf;
- (void)cycleStep;
- (void)cycleSpan;
- (void)togglePeak;
- (void)cycleAvg;
- (void)toggleFloor;
- (void)cyclePitch;
- (void)zeroBeat;
- (void)swapVfo;
- (void)copyVfo;
- (void)toggleSplit;
/// "af", "rf_gain" or "power".
- (void)setKnob:(NSString *)name value:(NSInteger)value;
- (void)setTransmit:(BOOL)on tune:(BOOL)tune;
/// A key by name: a digit, ".", "BackSpace", "Return", "Escape", "F1".."F8".
- (BOOL)press:(NSString *)key;
- (void)sendCwMemory:(NSInteger)n;
- (void)stopCw;
- (void)cycleWpm;
- (void)resetSwr;

// ---- connection
@property (nonatomic, readonly) NSString *radioAddress;            // the one used last
- (void)connect:(NSString *)address;
- (void)search;
- (void)startDemo;
- (void)disconnect;

// ---- a QMX on USB
/// Its USB driver has found one (the driver is on, the radio plugged in).
@property (nonatomic, readonly) BOOL qmxPresent;
@property (nonatomic, readonly) BOOL qmxIqSwap;
@property (nonatomic, readonly) BOOL qmxTxAudio;                   // send this iPad's microphone to it
@property (nonatomic, readonly) double micGain;
/// Keep these, and connect to the QMX if asked (else a QMX in use takes them up).
- (void)setQmxIqSwap:(BOOL)swap txAudio:(BOOL)txAudio micGain:(double)gain connect:(BOOL)connect;

// ---- spots
@property (nonatomic, readonly) BOOL spotsPota;
@property (nonatomic, readonly) NSString *spotsCluster;
@property (nonatomic, readonly) NSString *spotsCall;
@property (nonatomic, readonly) NSInteger spotsAge;
/// Nil if taken, else what is wrong with it.
- (nullable NSString *)setSpotsPota:(BOOL)pota cluster:(NSString *)cluster call:(NSString *)call age:(NSInteger)minutes;

@end

NS_ASSUME_NONNULL_END
