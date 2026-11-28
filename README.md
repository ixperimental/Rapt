# Rapt

Rapt is a Windows x64 desktop app for analyzing directed network reliability. It calculates the probability that at least one working path connects the source to the terminal, given independent node and link failures. A graph can have up to 999 nodes and 25 directed links.

## Download and run

1. [Download the Windows x64 ZIP](https://github.com/ixperimental/Rapt/releases/download/v1.0.1/Rapt-v1.0.1-windows-x64.zip). Sign in to GitHub with an account that has access to the repository.
2. Extract the ZIP and double-click `Rapt.exe`. The example graph, `ex.i`, is beside it.

## Example

Use the graph that appears when Rapt starts. It has two nodes and one link: `1 → 2`.

1. In the **Probabilities** table, double-click each **Probability** cell, enter the value below, and press **Enter**.

   | Type | ID | Probability |
   |---|---:|---:|
   | Node | 1 | 0.99 |
   | Node | 2 | 0.98 |
   | Link | 1 | 0.95 |

2. **Analyze** — Click this button. The **Calculated reliability** above the report should be about **0.92169 (92.169%)**.
3. Set link 1's probability to `0` and click **Analyze** again. It should be **0**, because the graph has no other path from node 1 to node 2.

All three components must work for this path to work. Rapt assumes their failures are independent: one component failing does not change the chance that another fails. That lets us multiply the three working probabilities in this example.

![Rapt showing the two-node example, its probability table, and a calculated reliability of approximately 0.92169](docs/rapt-example.png)

## Buttons you'll use

- **Open Graph** — Load a `.i` graph. Try the bundled `ex.i` for a larger example.
- **Apply Graph Changes** — After editing the **Graph** pane, click to validate the graph and update the probability table. Existing IDs keep their probabilities, even if a link's endpoints change. Removed IDs start at `1` if added again.
- **Open Probabilities** — Load probabilities from a CSV. Rapt asks before replacing unsaved probability edits.
- **Save Graph and Probabilities** — Save the current graph and probability table as a pair.
- **Analyze** — Calculate reliability for the applied graph and the current probability values.
- **Save Report** — Export the complete link polynomial, calculated reliability, and expanded node-and-link formula to a `.txt` file. Use **Cancel** to stop an export while it is writing.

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

These are the same values used in the example above. Import accepts an optional header, blank lines, a UTF-8 byte-order mark, and spaces or tabs around fields. Labels are case-insensitive, and fields may be wrapped in double quotes. Use commas between fields and a decimal point in probabilities.

- **Open Probabilities** replaces the table with the values from a CSV. Supply at least one node or link row. Omitted values default to `1`. Rapt asks before replacing unsaved probability edits.
- **Save Graph and Probabilities** writes the graph as `name.i` and its probabilities as `nameProb.csv` in the same folder. Opening the graph automatically loads its matching CSV when present. If there is no matching CSV, every node and link starts at `1`. If a paired save was interrupted, Rapt checks and recovers it when you next open or save that graph.

## Read the results

The **incidence matrix** uses node IDs as rows and link IDs as columns. A link contributes `−1` at its origin and `+1` at its destination.

The **symbolic link polynomial** assumes all nodes work. In this expression, `pN` is the working probability of link `N`. **Calculated reliability** uses both the node and link probabilities from the table, including the source and terminal. Its formula uses `N1`, `N2`, and so on for nodes, and `L1`, `L2`, and so on for links.

Setting a component to `0` makes it unavailable. Setting it to `1` makes it certain to work. The numeric result can remain `1` after changing some probabilities if another source-to-terminal path is still guaranteed to work.

## Build from source

- Install **Visual Studio Build Tools** or **Visual Studio** with the **Desktop development with C++** workload. It provides the MSVC compiler and Windows SDK.
- Use **CMake** with support for the Visual Studio generator below. CMake configures the build and calls the installed compiler. It does not include a compiler.
- **Visual Studio Code** is an optional editor. You can build directly in PowerShell without it.

From the Rapt folder, run these PowerShell commands.

```powershell
cmake -S . -B out/verified -G "Visual Studio 17 2022" -A x64
cmake --build out/verified --config Release
.\out\verified\Release\Rapt.exe
```

Visual Studio 2022 requires MSVC 14.44 or later and uses C++23 preview mode with that toolset. For Visual Studio 2026 with MSVC 14.52 or later, use `-G "Visual Studio 18 2026"` in a fresh build directory. Rapt links the MSVC runtime statically.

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
| `rapt_input_save` | Windows paired save and reopen, a locked CSV, and recovery at different points in a save. |

The fixtures are in `tests/inputs` and `tests/reference`. The tests can run with the Rapt folder on its own.

## Performance and benchmarks

The symbolic solver first excludes links that cannot affect source-to-terminal reachability. It checks subsets of the remaining links and applies a subset Möbius transform to get the coefficients. Each retained link doubles the coefficient array. Five retained links use 128 bytes, while all 25 use 128 MiB. Changing only probabilities reuses the symbolic result for the applied graph.

The app previews up to 250 symbolic terms. When the calculated formula exceeds 250 terms, the preview shows a compact formula. **Save Report** writes every term of both formulas and warns before an unusually large export. For example, 25 parallel links can produce a report of about 4.3 GiB.

```powershell
.\out\verified\Release\rapt_tests.exe --benchmark max-partial
```

Available cases are `sparse`, `branching`, `cyclic`, `max-chain`, `max-branching`, `max-parallel`, `max-partial`, and `max-irrelevant`. The benchmark reports symbolic solver time, coefficient storage, preview or report size, peak process working set, and a checksum of the stored coefficients. Solver time excludes report formatting. Pruned cases hash the compact array, so their checksums differ from older builds that hashed the full array.

## Source layout

- `include/rapt/core.hpp` contains the public graph, probability, solver, and report interfaces.
- `src/core.cpp` handles graph and probability formats and both reliability calculations.
- `src/input_files.cpp` handles paired saves and recovery on Windows.
- `src/windows.cpp` contains the editor, Windows file dialogs, and background analysis and export.
- `tests/core_tests.cpp` contains the core test and benchmark harness.
- `tests/input_save_tests.cpp` tests Windows paired saves and recovery.

## License

Rapt is licensed under the [MIT License](LICENSE).

Copyright (c) 2026 [Ivan Petkov (@ixperimental)](https://github.com/ixperimental).
