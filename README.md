# Rapt

Rapt is a Windows x64 desktop app for analyzing directed network reliability. It calculates the probability that at least one working path connects the source to the terminal, given independent node and link failures. A graph can have up to 999 nodes and 25 directed links.

## Build and run

Install Visual Studio with the **Desktop development with C++** workload and use CMake with support for your Visual Studio generator. From the Rapt folder, run these PowerShell commands.

```powershell
cmake -S . -B out/verified -G "Visual Studio 17 2022" -A x64
cmake --build out/verified --config Release
.\out\verified\Release\Rapt.exe
```

Visual Studio 2022 requires MSVC 14.44 or later and uses C++23 preview mode with that toolset. For Visual Studio 2026 with MSVC 14.52 or later, use `-G "Visual Studio 18 2026"` in a fresh build directory. Rapt links the MSVC runtime statically.

## Try a graph

1. Choose **Open Graph** and open `tests/reference/ex.i` for a larger example, or use the two-node graph already in the editor when the app starts.
2. To change the topology, edit the **Graph** pane and choose **Apply Graph Changes**. Rapt updates the probability table after the graph passes validation. IDs that remain in the graph keep their probabilities, even if a link's endpoints change. Removed IDs start at `1` if added again.
3. Double-click a **Probability** cell, enter a number from `0` to `1`, and press Enter. Choose **Analyze** to calculate the result.
4. Read the numeric reliability above the report. **Save Report** exports the complete link polynomial to a `.txt` file. You can cancel while the report is being written.

## Graph and probability files

The graph file uses fixed-width fields of three characters. The first line gives the node and link counts. The following lines give link ID, origin node, and destination node. Link IDs must cover `1` through the declared link count. Node `1` is the source, and the highest node ID is the terminal.

```text
  2  1
  1  1  2
```

This graph has two nodes and one link from node 1 to node 2. A compatible probability CSV is shown below.

```csv
type,id,probability
node,1,0.99
node,2,0.98
link,1,0.95
```

With those probabilities, the only path works when all three components work, so `R = 0.99 × 0.98 × 0.95 = 0.92169`.

- **Open Probabilities** replaces the table with the values from a CSV. Omitted values default to `1`. Rapt asks before replacing unsaved probability edits.
- **Save Graph and Probabilities** writes the graph as `name.i` and its probabilities as `nameProb.csv` in the same folder. Opening the graph automatically loads its matching CSV when present.

## Read the results

The **incidence matrix** uses node IDs as rows and link IDs as columns. A link contributes `−1` at its origin and `+1` at its destination.

The **symbolic link polynomial** assumes all nodes work. In this expression, `pN` is the working probability of link `N`. **Calculated reliability** uses both the node and link probabilities from the table, including the source and terminal. Its formula uses `N1`, `N2`, and so on for nodes, and `L1`, `L2`, and so on for links.

Setting a component to `0` makes it unavailable. Setting it to `1` makes it certain to work. The numeric result can remain `1` after changing some probabilities if another source-to-terminal path is still guaranteed to work.

## Tests

From the Rapt folder, run the tests after building the Release configuration.

```powershell
ctest --test-dir out/verified -C Release --output-on-failure
```

| Suite | Coverage |
|---|---|
| `rapt_core` | Parsing, round trips, numeric and symbolic reliability, report output, and cancellation. Small numeric cases are checked against an independent enumeration of node and link states. |
| `rapt_inputs` | Valid graph dimensions and known coefficients, plus expected diagnostics and line numbers for invalid files. |
| `rapt_reference` | Incidence matrices and symbolic coefficients against the bundled reference reports. |

The fixtures are in `tests/inputs` and `tests/reference`. The tests can run with the Rapt folder on its own.

## Performance and benchmarks

The symbolic solver first excludes links that cannot affect source-to-terminal reachability. It checks subsets of the remaining links and applies a subset Möbius transform to get the coefficients. Each retained link doubles the coefficient array. Five retained links use 128 bytes, while all 25 use 128 MiB. Changing only probabilities reuses the symbolic result for the applied graph.

The app previews up to 250 symbolic terms. The full export can be large when many terms are nonzero.

```powershell
.\out\verified\Release\rapt_tests.exe --benchmark max-partial
```

Available cases are `sparse`, `branching`, `cyclic`, `max-chain`, `max-branching`, `max-parallel`, `max-partial`, and `max-irrelevant`. The benchmark reports symbolic solver time, coefficient storage, preview or report size, peak process working set, and a checksum of the stored coefficients. Solver time excludes report formatting. Pruned cases hash the compact array, so their checksums differ from older builds that hashed the full array.

## Source layout

- `include/rapt/core.hpp` contains the public graph, probability, solver, and report interfaces.
- `src/core.cpp` handles graph and probability files and both reliability calculations.
- `src/windows.cpp` contains the editor, Windows file dialogs, and background analysis and export.
- `tests/core_tests.cpp` contains the test and benchmark harness.
