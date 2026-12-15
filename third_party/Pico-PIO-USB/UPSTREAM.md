# Pico-PIO-USB local development copy

Upstream: https://github.com/sekigon-gonnoc/Pico-PIO-USB
Base: 0.7.2, commit `3c1eec341a5232640e4c00628b889b641af34b28`.
Copied from the previously used `.deps/Pico-PIO-USB-0.7.2/src` plus its CMakeLists and MIT LICENSE.
This tracked copy is used only by `experiments/receiver_identity/firmware`.
Recovery firmware and the existing `.deps` copies are unchanged.

Local changes: post-transaction endpoint counters and nonblocking cross-core snapshots,
frame timing counters, and post-ACK receive-result diagnostics. These distinguish
unarmed endpoints, missing replies, CRC/short packet failures, duplicates and NAKs.
NAK means no input available and is not itself an error. Cumulative counters are
per endpoint-pool slot; compare differences without unplugging/re-enumerating.

## Receiver optimizations

- `HID_PIO_FAST_ACK=ON` (default): after the unchanged CRC gate, write the five
  pre-encoded ACK bytes directly to the joined eight-entry TX FIFO. Avoid generic
  handshake/transfer function calls and DMA setup in the full-speed turnaround
  path. NRZI coding, PIO instructions, EOP completion and low-speed/PRE handling
  remain unchanged. The preceding token DMA has completed before its reply.
- `HID_PIO_CRC_RESIDUE=ON` (default): update one CRC16 accumulator per byte; at EOP
  accept residue `0xb001` for payload plus complemented little-endian wire CRC.
  This removes the two prior CRC states, rolling wire-CRC assembly and per-byte
  comparison. It is equivalent for all packet lengths, including zero payload.
  `tools/test_pio_receive.py` compiles the actual C receive function and the real
  CRC table against mocked FIFO I/O, exercising 79,040 valid/corrupt cases per mode.
  This verifies data/ACK decisions, not electrical timing or CRC collision freedom.

Both options can be switched OFF at CMake configure time for comparisons. Set
both explicitly when reusing an existing build cache. Per-second `PIO_FRAME`
logs identify the selected modes. IRQ counters are collected after the critical
ACK path. The original PIO instruction arrays and USB waveform generation have
not been rewritten: measured retries responded to the C-side ACK turnaround fix.
The supplied `.pio.h` headers have upstream RAM placement annotations for TX;
do not blindly replace them with plain pioasm output when changing PIO source.
