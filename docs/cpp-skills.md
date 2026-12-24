# The shared C++ skills

Ionut keeps Claude Code skills for modern C++ in one repository, shared by all his projects:
https://github.com/ionutneicu/cpp_skills (MIT), checked out at `~/work/cpp_skills`. A skill is a
`SKILL.md` file that Claude loads when a task matches its description, so the conventions do not
have to be repeated in every project.

## The two skills

| Skill | Use it for |
| :--- | :--- |
| `cpp-zero-cost-composition` | Composing components by value with concepts, external traits (`family_of`) and CTAD; injecting GMock `StrictMock`s by reference without virtuals or heap; `std::variant` only at the factory/config boundary |
| `cpp-testing-architecture` | Unit / component / integration split; stateful Fakes vs `StrictMock`; a race-free virtual clock behind `sys::` (`reset()` in `SetUp`, predicate-only waits); `UNIT_TEST_BUILD` on a test-variant library; sanitizer options set before targets |

Every compilable example in them is built by `make check` in that repo, against real GoogleTest
under ASan/UBSan and TSan.

## Installing and updating

On Ionut's machine they are installed user-wide as plain copies in `~/.claude/skills/`
(`scripts/install.sh user --copy`). To change a skill, edit it in `~/work/cpp_skills`, run
`make check`, commit there, and re-run the install command to refresh the copies. Do not edit the
copies under `~/.claude/skills/`.

Other ways (plugin, project submodule, vendored copy) are described in that repo's README. Use
only one per machine, or Claude sees each skill twice.

## Using them in a session

- They load automatically when the task matches. To be sure, invoke them by name
  (`/cpp-zero-cost-composition`, `/cpp-testing-architecture`), or ask Claude to read
  `~/work/cpp_skills/skills/<name>/SKILL.md` if they do not show up in the skill list.
- Each ends with a checklist; go through it when reviewing a change.
- Both say not to force a pattern where it does not fit. Record in [decisions.md](decisions.md)
  when a pattern was deliberately not applied, and why.

## How they apply to cpplogger

| Pattern | Where | Status |
| :--- | :--- | :--- |
| Concept-constrained component + forwarding constructor + CTAD (value in production, lvalue in tests) | `basic_logger<Sink>` today; `logger<Backend>` in #5 | applied |
| Stateful Fake for storage-like boundaries | `FakeSink` in `tests/test_doubles.h`; Fake backends in #3/#4 | applied |
| `StrictMock` only for interactions (no state) | "filtered lines never reach the sink", line order; later the optional hooks (`flush`, `on_overflow`) | applied |
| `std::latch` to make threads collide on purpose | `tests/global_logger_test.cpp`; MPSC stress in #9 | applied |
| Sanitizer option before any target, one build dir per sanitizer set | `CMakeLists.txt`, `CMakePresets.json` | applied |
| External traits instead of members on the type (`family_of` style) | `backend_traits<T>` specialization in #5 | planned |
| `sys::` clock alias, virtual clock in tests, `UNIT_TEST_BUILD` test-variant library | consumer idle sleep, `flush_interval`, `flush(timeout)` in #3 | planned (not before: there were no timed waits) |
| Measurement code exempt from `sys::` | timestamps on the caller, the benchmark suite (#6) | planned |
| `family_of`, relational concepts, `std::variant` factory | not used: one role and no families | not applicable |

If cpplogger shows a gap or a mistake in a skill, fix it in `~/work/cpp_skills`, not only here.
