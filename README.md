# Rapt

Rapt is a Windows x64 desktop app for calculating exact source-to-terminal reliability on directed graphs with up to 999 nodes and 25 links.

## Build and run

Install the **Desktop development with C++** workload and use a CMake version that supports your Visual Studio generator. From the `Rapt` directory, run

```powershell
cmake -S . -B out/verified -G "Visual Studio 17 2022" -A x64
cmake --build out/verified --config Release
ctest --test-dir out/verified -C Release --output-on-failure
```

Launch `out/verified/Release/Rapt.exe`. Choose **Open Graph**, open `tests/reference/ex.i`, and choose **Analyze**.

Visual Studio 2022 with MSVC 14.44 uses C++23 preview mode. With Visual Studio 2026 and MSVC 14.52 or later, use `-G "Visual Studio 18 2026"` in a fresh build directory. Rapt links the MSVC runtime statically.

## Input and output

The first line of a `.i` graph file contains the node and link counts in two three-column fields. Each following link record has three three-column fields for link ID, origin, and destination. Link IDs must cover 1 through the declared link count. Node 1 is the source and the last node is the terminal. The importer accepts up to 999 nodes and 25 links.

Edit the graph in the **Graph** pane and select **Apply Graph Changes** when it is ready. The probability table keeps the applied graph’s values while you edit or undo the draft. Applying a change keeps probabilities for surviving IDs, including links whose endpoints changed. Removed IDs start at 1 if added again. Double-click a probability cell, enter a value from 0 to 1, and press Enter.

**Open Probabilities** imports a CSV with the header `type,id,probability`. Use rows such as `node,1,0.99` and `link,2,0.95`. Omitted values default to 1. **Save Graph and Probabilities** writes `name.i` and `nameProb.csv`. Opening `name.i` loads the matching CSV when present.

Importing a CSV replaces the probability table. Rapt asks before replacing unsaved probability edits. A rejected or cancelled import leaves the current table in place.

The report shows the incidence matrix and the link polynomial, which assumes all nodes work. **Calculated reliability** includes the probabilities of both nodes and links, including the source and terminal, and assumes independent component failures. **Save Report** requires a `.txt` filename and exports the complete link polynomial in the background. You can cancel an export while it is writing.

## Tests

CTest uses fixtures bundled under `tests/reference` and `tests/inputs`.

- `rapt_core` covers graph and CSV parsing, file round trips, reliability calculations, report output, and cancellation. It compares numeric results against independent enumeration of node and link states on small graphs and checks input at the 999-node and 25-link limits.
- `rapt_reference` checks the generated incidence matrix and symbolic coefficients against saved reference fixtures. It also checks that a disconnected graph produces zero reliability.
- `rapt_inputs` verifies that each fixture opens. Valid examples under `tests/inputs/valid` check graph dimensions and known polynomial coefficients. Malformed examples under `tests/inputs/invalid` check the expected error and line number.

## Performance

The solver discards links that cannot affect source-to-terminal reachability, then derives the integer coefficients by checking link subsets and applying a subset Möbius transform. Coefficient storage doubles for each retained link. It uses 128 MiB when all 25 links are retained and 128 bytes when only five are retained. Changing probabilities reuses the symbolic result for the applied graph. The numeric reliability appears above the report preview. The preview displays up to 250 symbolic terms, and the full export can be very large.

Run the Release benchmarks from the `Rapt` directory. Each invocation reports solver time, report or preview size, coefficient storage, peak process working set, and a checksum of the stored coefficients. Pruned cases now hash the compact array, so their checksums differ from releases that hashed the full array. Cases starting with `max-` format only the desktop preview. Solver time excludes report formatting.

```powershell
out/verified/Release/rapt_tests.exe --benchmark sparse
out/verified/Release/rapt_tests.exe --benchmark branching
out/verified/Release/rapt_tests.exe --benchmark cyclic
out/verified/Release/rapt_tests.exe --benchmark max-chain
out/verified/Release/rapt_tests.exe --benchmark max-branching
out/verified/Release/rapt_tests.exe --benchmark max-parallel
out/verified/Release/rapt_tests.exe --benchmark max-partial
out/verified/Release/rapt_tests.exe --benchmark max-irrelevant
```
