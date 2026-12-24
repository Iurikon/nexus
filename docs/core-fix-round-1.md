# Core fix round 1: planning, events, settings

Implemented and verified on 2026-12-24. This is the original ruling from review 1.
The rules themselves are in `docs/design/nexus.md`, sections 3, 4 and 8.

## Blocker

`normalize_path` accepts several Windows spellings of one path, so two writers
can run on the same files.

| Case | Ruling |
|---|---|
| Any `:` | refused |
| A part ending in a dot or space (only the part `.` is dropped) | refused |
| A part starting with a space | refused |
| Control characters (below 0x20, and 0x7F) | refused |
| Device names (`NUL`, `src/nul`, `con.txt`) | stay allowed |
| Junctions, symbolic links, 8.3 short names | documented limit; paths are compared as text |

`paths_overlap` stays as it is.

## Agent-implementer

1. **Blocker.** `plan.cpp`, `normalize_path`: refuse what the table refuses. The
   colon rule replaces the drive letter check at the end. In `engine.cpp`, a
   refused reported file already gives the "outside its paths" notice; keep it.
2. `plan.cpp`, `parse_plan` and `parse_report`: at most 20 error lines, then
   `and <n> more`, where n is the number left out. Control characters in error
   lines show as `?`.
3. `plan.cpp`, `last_json_fence`: a line that starts with the fence may have
   more after `json` and a space (`json title=x`), but no backtick. A fence
   inside a line opens a block only if `json` ends the line. One-line blocks
   stay with the first `{` to last `}` step.
4. `config.cpp`, `read_limit`: accept any JSON number, clamp it as a double,
   then cut off the fraction. Other types give the default.
5. `config.cpp`, `save_config`, in this order:
   - copy (not move) the old file to `config.json.bad` if it is unusable or
     `keep_old` is set, replacing an older `.bad`
   - write `config.json.<process id>.tmp` and flush it to disk
   - replace `config.json` with it
   - if any step fails, `config.json` is as before and no `.tmp` stays
6. `nexus/config.h`, changed declaration (three-argument calls still compile):

   ```cpp
   // keep_old: config.json.bad gets the old file even if it is usable.
   bool save_config(const HostEnv&, const Config&, std::string& error, bool keep_old = false);
   ```
7. `session.cpp`, `Session::save_config`: pass `keep_old = true` while
   `config_error` is the "file cannot be opened" text. If the copy fails, the
   save fails.

## Test-writer

"Now" is the designer's reading of today's code; only E2a and E2b were run.

| Check | File | Case and expected result | Now |
|---|---|---|---|
| P7a | `test_plan.cpp` | Not allowed: `src./app`, `src/a.txt.`, `src/a.txt ` (trailing space), `.. ` (trailing space), `...`, `. ` (trailing space), one space, ` src` (leading space), `src/ a`, `src::$INDEX_ALLOCATION`, `src/a.txt::$DATA`, `a:b`, `c:/x`, `./C:/x`; also `a` followed by 0x00, 0x09, 0x0A or 0x7F (build the 0x00 case with an explicit length) | red, except `c:/x` and `./C:/x` |
| P7b | `test_plan.cpp` | Unchanged: `.github/x`, `src/.env`, `a b/c`, `src/a.b.c`, `src/nul` | green |
| P1a | `test_plan.cpp` | Plan in a block opened by the fence and `json title=x`, with `{a}` in the words before and after: same plan | red |
| P5d | `test_plan.cpp` | `t1` with 20, 21 and 25 bad paths (`../p1` and on): 20 lines; 20 and `and 1 more`; 20 and `and 5 more`. Report with 21 messages `{"to":"t2"}`: 20 and `and 1 more` | red, except the case of 20 |
| P5e | `test_plan.cpp` | Path `a`, line feed, `b`: `task t1: invalid path "a?b"` | red |
| E2a | `test_events.cpp` | A valid event with one of `"agent":7`, `"error":"yes"`, `"usage":"x"`, `"message":[]`, `"plan":1`, `"seq":"1"`: nullopt | green |
| E2b | `test_events.cpp` | Text `a`, byte 0xFF, `b`, to line and back: `a`, U+FFFD, `b` | green |
| S3a | `test_config.cpp` | `max_parallel` as `8.0`, `2.9`, `1e10`, `99999999999999999999999`, `-1e10`, `"3"`: 8, 2, 8, 8, 1, 4 | red, except `"3"` |
| S1e | `test_config.cpp` | A broken file, and a good one, held open so it can be read but not replaced. Save fails, `config.json` is as before, no `.tmp` in the folder | green |
| S1f | `test_config.cpp` | Broken file, and `config.json.bad` is a folder: same result as S1e | green |
| S1d | `test_session.cpp` | In "S1c: settings that were locked at the start are not replaced by a run", the last line `CHECK_FALSE(... config.json.bad)` becomes: `config.json.bad` equals `good` after `Session::save_config`. Until that save there is still no `.bad` | red |

**Inspect** in review 2: the temporary file is flushed before the replace, and
the old file is copied, not moved.
