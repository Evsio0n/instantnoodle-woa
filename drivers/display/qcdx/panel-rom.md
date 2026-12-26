# IN2010 panel description in GPU0._ROM

The development firmware makes the Samsung ANA6705 panel description available to the Qualcomm Windows display driver through a board-specific three-argument ACPI method. The caller supplies a byte offset, requested length and panel selector. This single-panel implementation serves the built-in panel for all selectors. The tested profile describes a 1080 × 2400 command-mode DSI display, four lanes, DSC 1.1 and slices of 540 × 48 pixels.

## Generate and integrate

Supply an authorized, board-matched panel description as UTF-8 XML or XML fragment. The development input used an OEM configuration and Windows-specific fields. The repository supplies the generator. Python 3.10 or newer is sufficient for generation.

```sh
python3 make_panel_rom.py /path/to/panel.xml In2010PanelRom.aslinc
```

The generator preserves the input bytes, appends one terminal NUL if needed, and prints the payload SHA-256. The recorded development payload, including its terminal NUL, was:

```text
4f0e93a8690fe96e5971575501d436a554b31378e04d17c001dd064de82f0b19
```

Pass that value with `--expect-sha256` to check an exact reconstruction. A description built independently from measured parameters can have a different hash. The generator accepts multi-element XML fragments and checks their encoding and termination. Panel schema, DSI commands and panel revision still require validation before device use.

Include `In2010PanelRom.aslinc` **inside the existing** `\_SB.GPU0` device in the firmware ACPI build. The namespace must have room for one `PXML` object and one `_ROM` method. Each successful read returns at most 4096 bytes and stops at the payload boundary. A zero-length request returns an empty buffer; a nonempty request beyond the payload returns one NUL byte, matching the development reader's EOF convention. Keep externally generated payloads and tables out of source distributions unless their license allows redistribution.

## Verification and scope

Run `python3 -B tests/test_panel_rom.py` from this directory with ACPICA `iasl` and `acpiexec` on PATH. The synthetic input crosses a page boundary. The tests compare hashes before and after normalization, reject malformed input and hash mismatches, and evaluate reads at the beginning, end, past the end and across the 4 KiB limit. The three-argument method follows the Qualcomm board contract; ACPICA may warn about its difference from the generic ACPI predefined method signature.

The generator provides one input to the display miniport. The development firmware also supplied GPU power and clocks, memory and interrupt resources, SMMU providers and board-specific power and engine tables. The display engine had to retain the correct UBWC configuration across initialization and reinitialization for clean scanout. Publishing the panel description alone does not reproduce these other parts of the graphics stack.
