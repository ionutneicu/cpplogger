# Handover (2026-12-24)

## State

- **`cpp-20`** (default branch): the C++20 cleanup is done and pushed. `basic_logger<Sink>`,
  `std::source_location`, atomic level, GoogleTest suite (16 tests), CMake presets, the check that
  stops pre-C++20 toolchains. All three presets pass with warnings as errors.
- **`cpp-11`**: the original C++11 code plus a README pointer to `cpp-20`. Still has the old bugs
  (#11).
- CI (#10) builds and tests `cpp-20` on GCC, Clang and MSVC: `.github/workflows/ci.yml`. `cpp-11` has
  none until it has tests (#11 or #8).
- The low-latency design is not implemented. It is reviewed in GitHub issues #1 to #13 first.

## Issue map

| # | Topic |
| :--- | :--- |
| 1 | Tracking issue: goal, checklist, table of decisions needed |
| 2 | Producer hot path: record contents, format-string API, decayed values |
| 9 | Ring buffer between producers and consumer |
| 3 | Consumer thread: batch buffer, monotonic arena, batching and flush |
| 4 | When the consumer cannot keep up |
| 5 | Backend concept and traits, quick callback API |
| 6 | Benchmark suite |
| 7 | Docs and examples |
| 8 | Port to `cpp-11` |
| 10 | CI |
| 11 | Old bugs on `cpp-11` |
| 12 | Logging from inside a backend deadlocks |
| 13 | Install rules and `find_package` |
| 14 | `cpp-17` version |
| 18 | Argument copying: tests and [argument-lifetime.md](argument-lifetime.md) |

Several issues have a review comment with the refined model and its problems; read the comments,
not only the description.

## Next steps

1. The "Decisions needed" table in #1 is answered, see [decisions.md](decisions.md).
2. On `cpp-20`, one branch and PR per issue, in the order of #1's checklist: #5, #2, #9, #3,
   #4, then #6 and #7. Tests per the issue, all three presets green.
3. Then #8 (port to `cpp-11`), or #11 first if the port is far off.

## Pending outside the code

- A Claude Project for this work was requested. `/send-to-project` refused because the session was
  not connected to Remote Control. Turn Remote Control on and run it again, from a session opened in
  `~/work/cpplogger` so the right repository is attached.
- No GitHub Project board: Ionut does not want one.

## Where things are

- Clone: `~/work/cpplogger`.
- Shared C++ skills: `~/work/cpp_skills` ([cpp-skills.md](cpp-skills.md)).
- Decisions so far: [decisions.md](decisions.md). Toolchain and conventions:
  [development.md](development.md).
