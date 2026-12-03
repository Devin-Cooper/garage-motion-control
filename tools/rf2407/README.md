# 2407 MHz USB bench receiver

Build from the project root using the pinned Inspire Gateway checkout and board core in the [root README](../../README.md#building-the-receiver). The sketch starts receiving as soon as it boots.

```sh
inspire_src="$PWD/../Inspire_Gateway/nRF52840/src"
arduino-cli compile --fqbn adafruit:nrf52:feather52840 \
  --build-property "compiler.cpp.extra_flags=-I$inspire_src" \
  --output-dir build/rf2407 tools/rf2407
```

Open the receiver's USB CDC port at 921600 baud with DTR asserted. By default it prints the existing `RF2407` window summary about every 100 ms and one `RAW_RX` example per window with an address hit.

## Per-frame capture

Send uppercase commands terminated by LF or CRLF. Read whole lines continuously and timestamp each on receipt using the host monotonic clock. Window summaries can appear between replies.

| Command | Reply and effect |
| --- | --- |
| `ID` | `RF_ID role=rf2407 version=2 freq_mhz=2407` |
| `CAPTURE ON` | `RF_STATUS capture=1 seq=0 dropped=0 t_us=… freq_mhz=2407` on a fresh start. Repeating it while active reports the current counters. |
| `STATUS` | `RF_STATUS capture=… seq=… dropped=… t_us=… freq_mhz=2407` |
| `CAPTURE OFF` | Stops collecting frames, emits the final RSSI window, drains queued frames, then replies with `RF_STATUS capture=0` and the final counters. Default diagnostics resume. |

During capture every completed address-matched buffer is eligible for an `RF_FRAME` line with these fields.

| Field | Meaning |
| --- | --- |
| `seq` | Frame number starting at 1 for each capture. Increments for every completed radio buffer the firmware processes, including queue overflows. |
| `t_us` | Device microseconds since boot, sampled when the loop observes the completed buffer. Wraps every 2³² µs (about 72 minutes). |
| `dropped` | Cumulative frames discarded because the 32-frame queue was full, as of this frame. |
| `reference_prefix` | 1 when the reference decoder recognizes the fixed prefix. |
| `fingerprint` | Extracted eight-byte action in hexadecimal, empty on a prefix mismatch. |
| `payload` | All 255 captured bytes in hexadecimal, including on a prefix mismatch. Version 1 captured 188 bytes, which cut off the remote's last packet byte. |

The `RF2407` windows continue to report RSSI sample count, peak dBm, address hits and reference hits. Capture adds cumulative `seq` and `dropped`. A window can cover more than 100 ms under USB backpressure. `peak_dbm=NA` means there were no completed RSSI samples in that window. Save quiet and RSSI-only windows along with frame lines. A reference-prefix match checks alignment. The radio configuration uses no CRC.

Wait for the final `RF_STATUS capture=0` before closing the port. The number of saved frame lines should equal final `seq - dropped`. Inspect sequence gaps and the final dropped count to identify missing frames, including drops at the end. The counters cover completed radio buffers. Frames missed before address lock or during receiver rearming are unobservable. A disconnect or reset interrupts the capture and can discard queued output. Start a new trial after reconnecting.
