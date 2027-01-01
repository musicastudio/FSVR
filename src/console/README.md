# src/console: the console player

| File | What |
|---|---|
| `main.cpp` | `fsvr_console`: the Windows test console: WinMM MIDI in and out, waveOut, offline render, `-selftest` (`build.bat`); `-factory` plays the factory banks without the EPROM (`io/factory.h`); `-flt16` and `-poly N` set the FS1R's 16 filtered voices and the polyphony, and `-fxbypass` bypasses the effects (`docs/Differences.md`) |
| `alsa.cpp` | `fsvr_console` on Linux, headless: the sequencer client "FSVR" with one port in and out, wired to every sound card's MIDI ports as they appear, or `-m /dev/...` for raw MIDI on a UART; ALSA audio out at the device's own rate; the engine's share of real time and the underruns printed on exit. Built where libasound's headers are |
