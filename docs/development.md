# Development

## Toolchain (Ionut's machine, 2026-12)

- GCC 15.2 (`g++`), CMake 4.2. No Clang installed; no system GoogleTest (it is fetched).
- GitHub over SSH as `ionutneicu`; HTTPS has no credentials.
- `gh` 2.46 is installed and logged in (scopes `repo`, `read:org`, `gist`; no `project` scope).
  Issues and comments created through it appear as authored by `ionutneicu`.

## Build and test

```bash
cmake --preset dev  && cmake --build --preset dev  && ctest --preset dev    # -Werror, Debug
cmake --preset asan && cmake --build --preset asan && ctest --preset asan   # ASan + UBSan
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan   # TSan
```

Build trees go to `build/<preset>/` (ignored by git). Options: `CPPLOG_BUILD_TESTS`,
`CPPLOG_BUILD_EXAMPLES`, `CPPLOG_WARNINGS_AS_ERRORS`, `SANITIZER`, `BUILD_SHARED_LIBS`.

Done means: all three presets pass, no warnings.

### Checking that a test can fail

A test that cannot fail proves nothing. For concurrency tests, break the code on purpose in a
scratch copy and check the test catches it. Example used on 2026-12-16: making the level a plain
`level` instead of `std::atomic<level>` makes TSan report a data race in
`GlobalLoggerTest.SetLevelAndSetBackendRaceWithWriters`.

## Conventions

- Branches: `cpp-20` (default) and `cpp-11`. Work on a branch per issue, PR into `cpp-20`.
- Small, focused commits; message body explains why. End with
  `Co-Authored-By: Claude <model> <noreply@anthropic.com>`.
- Git identity is repo-local config in the clone (`git config user.name/user.email`), not global.
- Ask Ionut before pushing, opening PRs, or changing anything on GitHub.
- Tests follow `cpp-testing-architecture` (see [cpp-skills.md](cpp-skills.md)): no sleeps and no
  `steady_clock::now()` in test files; Fakes for stateful boundaries; `StrictMock` for
  interactions.

## Benchmarks

Ionut's rule: an inaccurate benchmark is worse than none. Small spread within one run proves
nothing (in his latency work, three runs with 1-3 % spread each disagreed by 2-3x). Every
benchmark is checked for:

- timer floor, and agreement between per-call timing (tails) and loop timing (typical cost); never
  subtract the clock's cost;
- CPU clock state: `scaling_governor` (a reboot resets it to powersave), warm-up until the clock
  settles, drift during the run;
- busy CPUs, OS interruptions, privileged vs unprivileged setup;
- bimodal samples, run-to-run repeatability, known-value self-tests;
- loop artefacts in the compiled code (hoisted or removed work);
- whether the report's text and hints are justified by the data.

The benchmark plan is #6.
