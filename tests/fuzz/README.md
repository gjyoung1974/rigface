# Fuzzing

Rigface reads six kinds of input that somebody else writes. Each has a
harness here that feeds it mutated input under the address and
undefined-behaviour sanitizers, and checks what the parser promises about
its result.

| Harness | Input | Who can send it |
| --- | --- | --- |
| `fuzz_rigctl` | commands on the rigctld TCP port (`src/rigctl.cpp`) | any program on this machine; anyone on the network if the port is opened to it |
| `fuzz_flrig` | HTTP requests and XML-RPC calls on the flrig TCP port (`src/flrig.cpp`) | the same |
| `fuzz_hamlib` | replies of the rigctld that the Hamlib backend is a client of, and its `\dump_state` (`src/hamlib_ctl.cpp`) | whatever listens at the address the user gave as the radio's |
| `fuzz_spots` | DX cluster lines, telnet negotiation, the POTA feed's HTTP response (`src/spots.cpp`) | the cluster, or anyone between it and you (telnet is not encrypted); the POTA server |
| `fuzz_json` | JSON: the POTA feed and the settings file (`src/json.cpp`) | the same, and whatever writes the settings file |
| `fuzz_qmx_cat` | CAT replies and the configuration menu (`src/qmx_cat.cpp`) | whatever answers on the serial port |

    make sanitize        # the unit tests, built with the sanitizers
    make fuzz            # every harness: the corpus, then FUZZ_RUNS (200000) random mutations
    make fuzz CXX=clang++ FUZZ_ENGINE=libfuzzer FUZZ_TIME=300

The first form of `make fuzz` works with any compiler: `standalone.cpp` stands
in for libFuzzer, without coverage feedback. The second is libFuzzer proper
and finds more; it needs a clang that ships libFuzzer (Linux distributions'
and Homebrew's do, Apple's does not). CI runs both.

A failure stops the run and leaves the input in `build/fuzz/crash-*`. Run it
again with `build/fuzz/fuzz_<name> build/fuzz/crash-<...>`, fix the bug, add a
check for it to the unit test of that file, and copy the input into
`corpus/<name>/` so that every later run starts from it.

Not covered: the HPSDR packet loop and the QMX serial session (they are
inside the radio threads, in `src/protocol.cpp` and `src/qmx.cpp`), the GTK
front panel, and the iPad and Android glue.
