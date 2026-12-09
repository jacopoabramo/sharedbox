# CLAUDE.md

`sharedbox` gives Python processes a record that lives in shared memory.
`SharedBox` is a base class: a subclass's annotated fields are stored in one
named segment that every process can open. The segment is a plain named
mapping laid out by `include/sharedbox/box.hpp` and `core.hpp` (C++20, header-only),
which the nanobind extension runs on; `sharedbox_c.h` is a minimal C
interface to the same header. Boost is not used. The Python side decides
the layout and the native module converts values.

## Repository layout

```text
sharedbox/
|-- include/sharedbox/
|   |-- core.hpp               what every segment kind uses: result and error, liveness, names, mappings, the open step, waiter slots, the type codec, the metadata area and its CBOR check
|   |-- box.hpp                the box layout and its protocols: create, publish, open, lock, read, write, record write, metadata, capsule handle
|   |-- stream.hpp             the stream layout: create, open, the capsule handle, the sender, readers, the gate, dead ends, metadata
|   |-- bounded.hpp            the one stored form of a set element or dict key, and the set and dict helpers: set_add, set_contains, set_erase, dict_put, dict_find, dict_erase
|   |-- sharedbox.hpp          includes every kind; the header consumers include
|   |-- codegen.h              what every generated header includes, C99: sbx_bool (sharedbox::boolean in C++), sbx_float16, sbx_bfloat16, sbx_datetime64, SBX_NAT, SBX_TIMED_MARK, SBX_TIME_NAIVE, SBX_TIME_FOLD, sbx_utf8_valid, and sharedbox::update_record and sharedbox::text_bytes
|   |-- python.hpp             optional, needs Python.h: sharedbox::python::take_box and take_stream, which take a box or stream from a Python object
|   |-- sharedbox_c.h          minimal C interface: sbx_open, sbx_import, sbx_read, sbx_write, sbx_schema_hash, sbx_release, sbx_field_desc, typed sbx_read_* and sbx_write_*, sbx_set_add, sbx_set_contains, sbx_set_erase, sbx_dict_put, sbx_dict_find, sbx_dict_erase, sbx_metadata_head, sbx_read_metadata, sbx_add_metadata
|   `-- sharedbox_c.cpp        its implementation, compiled by the consumer (CMake target sharedbox::c)
|-- cmake/
|   |-- sharedbox-config.cmake       find_package(sharedbox) from an installed wheel, and
|   |                                sharedbox_generate_header; the build writes
|   |                                sharedbox-config-version.cmake next to it in the wheel
|   `-- sharedbox-require-cxx.cmake  stops configure when sharedbox::c is linked without CXX
|-- src/sharedbox/
|   |-- __init__.py            re-exports the public API, get_include()
|   |-- _box.py                SharedBox: class keywords, fields, fields(), create/attach, __post_init__, update, snapshot, locked and its view class, unlink, __sharedbox_box__
|   |-- _layout.py             Capacity, field(), attr() and Field, field offsets and kind codes, schema hash
|   |-- _types.py              annotation parsing into TypeSpec, the description table
|   |-- _arrays.py             Shape, MaxShape, DType, SupportsDLPack, register_array_type
|   |-- _timed.py              Timed: a value with its timestamp in ns, Timed.now and the mark a write replaces
|   |-- _attr.py               Attr, Setting and AttrValue: the handle of an attribute field, publish, read, requests and serve
|   |-- _request.py            request fields: RequestFuture, RequestServer, the request errors, serving threads and tasks
|   |-- _events.py             BoxEvents, FieldWatch, the watcher thread, which also completes request futures and kicks request servers
|   |-- _follow.py             BoxEvents.follow and unfollow: forwarding the events of boxes that references reach
|   |-- _stream.py             SharedStream, SharedSendStream, SharedReceiveStream, ReceiveEvents, the statistics classes, the worker threads
|   |-- _metadata.py           metadata documents: the type variable M, CBOR encoding, read-only decoding, the cache of decoded versions
|   |-- _refs.py               reference fields: BoxRef, the class registry, BrokenReferenceError, UnknownBoxClassError
|   |-- _schema.py             get_schema_hash: the schema hash of a box class, box, stream or item type
|   |-- _status.py             segment_status and SegmentStatus: whether a name holds a segment and its creator runs
|   |-- _exit.py               the exit handler: stops the watcher, request server and stream threads, closes boxes, streams and ends,
|   |                          replaces the native objects of watchers and box classes
|   |-- _native.pyi            hand-written stub for the extension
|   |-- py.typed
|   |-- codegen/               python -m sharedbox.codegen: a C and C++ header of a box or item type's layout
|   |   |-- __main__.py        the command line: imports MODULE:ATTR arguments, writes the header and its depfile naming every module the header depends on
|   |   |-- _describe.py       describe: box classes and item types as frozen dataclasses, from the layout
|   |   |-- _c.py              emit: the header's frame, structs, constants, validate, C++ check, read, write and update
|   |   |-- _c_scalars.py      the emitters of the fixed-size kinds, records, tuples and arrays
|   |   |-- _c_encoded.py      the emitters of str, bytes, date, time, datetime, timedelta and UUID, and the C++ views of str and bytes
|   |   |-- _c_choices.py      the emitters of enums, literals, flags, optionals and unions, and the C++ accessors of their members
|   |   `-- _c_collections.py  the emitters of lists, sets, dicts and Timed values, their _invalid checks, views and set and dict wrappers
|   |-- bluebox/               bluesky documents between processes (extra: bluebox); imports nothing from bluesky at run time
|   |   |-- _channel.py        DocumentSender, DocumentReceiver, the errors, ChannelState (the N:state box), remove_channel
|   |   |-- _codec.py          CBOR of control documents, typed arrays, the private tag, 16 KiB parts
|   |   `-- _layout.py         EventLayout: the record type of a descriptor's events, pack and unpack
|   |-- benchmarks/            the benchbox command (extra: benchmarks)
|   |   |-- cli.py             entry point; exits with an install hint without Typer
|   |   |-- _app.py            Typer commands: ops, roundtrip, contention, stream, size, plot, all
|   |   |-- ops.py             pyperf timings of single operations, against the stdlib
|   |   |-- roundtrip.py       cross-process round trip percentiles
|   |   |-- contention.py      throughput and percentiles with several writer and reader processes
|   |   |-- stream.py          stream throughput against mp.Queue and a locked ring, and the sync/async matrix
|   |   |-- plot.py            plotly figures (JSON) of the ops, roundtrip and stream results
|   |   |-- size.py            wheel and extension size (standard library only)
|   |   `-- size_diff.py       wheel size table against main, for CI (standard library only)
|   `-- _native/
|       |-- module.cpp         nanobind module: Segment, the Field descriptor, the BoxMethod type
|       |                      (native update and snapshot), ValueCache (values kept for reuse) and the
|       |                      error classes
|       |-- codec.{hpp,cpp}    converts field values to and from their stored bytes; encode_all
|       |                      checks every value of an update before any is written,
|       |                      with_record reads the whole record at once
|       |-- types.{hpp,cpp}    Types: conversions of kinds above 5, arrays
|       |-- scalars.{hpp,cpp}  kinds 6 to 23, the datetime C API on full-API builds
|       |-- segment.{hpp,cpp}  Segment: a sharedbox::handle plus error messages and the lifetime lock; RecordWriter and the same-thread check
|       |-- gc_slots.hpp       tp_traverse and tp_clear of the bound classes, written once
|       `-- stream.{hpp,cpp}   Stream, Sender and Reader: the Python binding of a stream and its errors
|-- tests/                     pytest; many tests spawn processes
|   |-- crossproc.py           helpers that run a box in another process
|   |-- attr_boxes.py          boxes with attribute fields that several test modules use
|   |-- forged_types.py        builds segments with forged description tables
|   |-- test_benchbox_contention.py  benchbox contention, a short run
|   |-- test_benchbox_plot.py  benchbox plot; skipped without plotly and pyperf
|   |-- test_capsule.py        __sharedbox_box__ and __sharedbox_stream__, and the consumer in tests/cpp/consumer/
|   |-- test_codegen_*.py      the header generator: describe, the compiled header, the C++ round trip,
|   |                          the command line and sharedbox_generate_header (tests/cpp/codegen*/)
|   |-- codegen_types.py       the box classes and item types those tests generate headers for
|   |-- test_doc_examples.py   runs each docs/examples/*.py script
|   |-- test_doc_tutorials.py  runs docs/tutorials/mailbox.py and checks the output its pages show
|   |-- test_follow.py         BoxEvents.follow, unfollow and nested
|   |-- test_locked.py         SharedBox.locked and the native RecordWriter: counts, rollback, refusals, threads
|   |-- test_native_waiters.py waiter slots, dead owners, interrupt
|   |-- test_box_sync_async.py a sync and an async watch on one box in two threads
|   |-- test_metadata.py       metadata of a box: documents, versions, events, typed access, reserved names
|   |-- test_segment_status.py segment_status: missing, running and an exited creator
|   |-- test_stream.py         SharedStream, sender and reader, blocking and non-blocking calls
|   |-- test_stream_metadata.py  metadata of a stream: the version of each item, in one process and across processes
|   |-- test_stream_async.py   asyncio calls on a stream, cancellation
|   |-- test_stream_events.py  ReceiveEvents delivery
|   |-- test_stream_fetch.py   fetching an item by its position, in one process and across processes
|   |-- test_stream_processes.py  streams across processes, dead senders and readers
|   |-- test_stream_fork.py    stream ends inherited through fork
|   |-- test_timed.py          Timed fields and stream items: stamps, given times, where a Timed may go
|   |-- test_attr.py           attribute requests across processes: answers, superseding, a killed server, close, async handlers
|   |-- test_attr_fields.py    Attr in the layout: publish, read, watch, refused operations, where an Attr may go
|   |-- streamproc.py          helpers that run a stream end in another process
|   |-- test_bluebox_*.py      sharedbox.bluebox: codec, layout, channel, real devices, pipelines; skipped on 3.14t
|   |                          and without the bluebox group
|   |-- bluebox_compare.py, bluebox_devices.py, blueboxproc.py  their helpers; bluebox_data/ holds document files
|   |                          from bluesky-tiled-plugins
|   |-- test_properties_*.py   Hypothesis property tests, streams included
|   |-- stress/                stress tests, marker stress, deselected by default
|   |-- cpp/                   C++ tests (doctest, CTest) and the C smoke test
|   |   `-- consumer/          a C and C++ library built against an installed wheel, loaded by test_capsule.py
|   `-- type_checks/           checked by mypy, never imported at run time
|-- benchmarks/                not collected by the default pytest run
|   |-- test_bench_box.py      pytest-codspeed benchmarks, run by codspeed.yml
|   `-- test_bench_stream.py   pytest-codspeed stream benchmarks: send plus receive_into
|-- examples/capsule-consumer/ a scikit-build-core and nanobind package that takes a box and a stream with
|   |                          python.hpp and sends items from a C++ thread; left out of the sdist
|   |-- CMakeLists.txt         find_package(sharedbox) through the build environment's site-packages
|   |-- src/capsule_consumer/  Settings and Sample (_types.py), Producer (_producer.cpp); __init__.py passes
|   |                          their schema hashes to the extension at import
|   `-- tests/                 its pytest suite, run by the example job of ci.yaml against each wheel kind
|-- scripts/
|   |-- ops_compare.py         base against head table of two benchbox ops runs, for the Ops workflow
|   |-- stream_compare.py      base against head table of two benchbox stream runs, for the Streams workflow
|   |-- release_notes.py       prints a release's CHANGELOG.md section, for the release workflows
|   |-- vscode_setup.py        points VS Code's C/C++ extension at the build headers
|   `-- check_xrefs.py         reports unresolved cross-references, unread snippets and broken links in site/
|-- docs/                      Diataxis site built by Zensical: tutorials/, how-to/, explanation/, reference/
|   |-- tutorials/mailbox.py   the script the three tutorials build and include
|   |-- examples/              one script per how-to guide, included by the guide
|   |-- javascripts/charts.js  draws each div of class sbx-chart from a plotly figure JSON file
|   |-- assets/benchmarks/     the figure JSON files of the performance page, from benchbox plot
|   `-- reference/segment-layout.md  format 2.0, names and protocols
|-- includes/abbreviations.md  acronym tooltips appended to every page
|-- zensical.toml              site configuration and navigation
|-- .github/workflows/ci.yaml  lint, docs check, C++ tests, cibuildwheel wheels, tests, the example
|                              built against each wheel, stress, PyPI publish, release notes, site publish
|-- .github/workflows/check-changelog.yaml  requires a changelog.d entry unless labelled skip-changelog
|-- .github/workflows/prepare-release.yaml  writes a release's changelog section and opens its pull request
|-- .github/workflows/check-docs.yaml    builds the site and runs check_xrefs.py
|-- .github/workflows/publish-docs.yaml  deploys the checked site to GitHub Pages
|-- .github/workflows/codspeed.yml  benchmarks on CodSpeed
|-- .github/workflows/contention.yaml  benchbox contention on Linux and Windows, for pull requests
|                              that touch the native code, and by hand
|-- .github/workflows/ops.yaml  benchbox ops int and record rows, base branch against the pull
|                              request on Windows cp311, for pull requests labelled ops, and by hand
|-- .github/workflows/streams.yaml  benchbox stream, base branch against the pull request on Linux and
|                              Windows, for pull requests that touch the stream
|-- changelog.d/               towncrier entry files of the next release, and template.md, which shapes a release section
|-- CMakeLists.txt             sharedbox::headers, sharedbox::c, extension build
|-- stubtest-allowlist.txt     stubtest exceptions for nanobind types
|-- .clang-format              clang-format style for the C and C++ sources
|-- prek.toml                  prek hooks: ruff, clang-format, and the builtin checks
|-- pyproject.toml             scikit-build-core, setuptools-scm, pytest, cibuildwheel, mypy, tox
`-- uv.lock
```

- `_native.pyi` is written by hand. Update it whenever the bound API changes;
  the tox `mypy` env runs stubtest against it.

## Memory layout

The specification is `docs/reference/segment-layout.md`; the reasons are in
the pages of `docs/explanation/`.

One mapping per box, named `SBX:<name>`: `/dev/shm/SBX:<name>` on Linux
(mode `0600`), `Local\SBX:<name>` on Windows (page-file backed). Windows
waiter slot `i` also has an auto-reset event `Local\SBX:<name>#w<i>`. A
name is one or more segments of `[A-Za-z0-9_-]` joined by `:`, up to 240
characters; `.` is reserved. The box name is the `name` class keyword, the
name passed to `create()`, or by default 16 hex digits of SHA-256 over the
class's identity (the `identity` class keyword, by default
`module.qualname`, with `__mp_main__` counted as `__main__`). Creating
always asks for a new name and raises `SegmentExistsError` if it is taken.

Every segment starts with the same 64-byte line, whatever its kind. Format
version 2.0, from offset 0:

- Common line 0, written once at creation: `magic` (`SBX_BOX_` for a box,
  `SBX_STRM` for a stream), `layout_major` 2, `layout_minor` 0, a zero
  `u32`, `schema_hash`, `create_id`, `creator_start`,
  `creator_pidns`, `creator_pid`, `waiter_slots`, `size`.
- Box line 1, at offset 64: `seq` (sequence lock; the generation is
  `seq >> 1`, there is no generation field), `writer_pid`, `wake_word`, a
  reserved word and `sleepers`, which writes and waits change; then written
  once at creation `field_count`, `record_size`, `record`,
  `types_size`, `metadata_size` and `metadata` (the offset of the
  metadata area, 0 for none); last `metadata_head`, the newest metadata
  version, 0 for none, which each add changes. The header is 128 bytes.
- The tail: `field_count` field table entries of 16 bytes
  (`stored_field`: `u32 offset`, `u32 size`, `u8 kind`, `u8 align_log2`,
  `u16 reserved`, `u32 extra`; size and alignment are the span, `extra`
  the capacity of a `str`, `bytes` or `decimal`, the description's offset
  for kinds 64 and up, else 0; entries inside descriptions have the same
  shape), then the write counts, each a `u64` at the start of its own
  64-byte line, the first line at the first multiple of 64 after the table,
  then `waiter_slots` slots of 32 bytes (`owner`, the owner word
  `pid << 32 | gen << 8 | state`; `start` and `pidns`, the owner's stamps;
  `asleep_on`, the guard word `gen << 8 | index` of the sleeper count the
  slot's current wait added 1 to, which freeing a dead owner's slot takes
  back; `interrupt`), then the description table of `types_size` bytes. Kinds are 0 to 5, 6 to 12 (fixed-size
  scalars), 13 to 23 (fixed-width numbers and `datetime64`), and 64 to 77
  (described types; 75, an array up to a maximum shape, in a stream
  item or a box field, written as its shape line and the elements in use;
  76, an attribute, a box field only, holding the request part, the value
  part with `published` and the setpoint; 77, a value with an
  `i64` timestamp in ns, wherever a record may go, its timestamp `-2**63`
  replaced by the time of the write). A kind the reader does not know, as a
  field, a stream item or a member at any depth, opens as opaque bytes of
  its entry's span and its description is never read; C++ reads it and
  refuses to write it (`status::range`, `stream::sender` included), and
  the Python extension refuses the segment with `SchemaMismatchError`.
- The record, at a multiple of 64. `record + record_size <= 2**32 - 4096`.
- The metadata area, when `metadata` is not 0, at the first multiple of 64
  after the record, `metadata + metadata_size <= 2**32 - 4096`: a 64-byte
  line (`entries`, `ring_size`), `entries` version entries of 32 bytes
  (`seq`, `version`, `position`, `offset`, `length`), then a ring of
  `ring_size` bytes holding one CBOR document per version. The mapping size
  is rounded up to 4 KiB.

`magic` is stored last on create, with release ordering, after the initial
values are in the record; attach waits for it. Attach copies line 0 and the
bytes of line 1 written once, checks only that copy and uses it. It checks
the magic (an unknown one is `status::foreign`), the kind
(`status::kind_mismatch`), the format major, then every geometry field
against the mapping size, and refuses what fails. It copies the field table
and uses only the copy. It opens no segment of 0.12 or earlier, which carry
a core major of 1 where the format major now sits.
`static_assert`s in `core.hpp`, `box.hpp` and `stream.hpp` check every
`sizeof` and `offsetof`.

A stream's segment starts with a 256-byte header: the common line, a line
of geometry written once (the item's `stored_field` entry at 80, offset 0),
the sender's line and the readers' line. Then
come a 64-byte entry per reader, the waiter slots, `capacity` slots each
holding a `seq` and one item, the description table, and the metadata
area laid out as a box's. The stream layout keeps `metadata_size` and
`metadata` in the geometry line and `metadata_head` in the sender's line.
The sender's line holds the sender's owner word `sender` at 152, whose
state `ended` (4) marks the end of the stream for good, with its stamps
`sender_start` and `sender_pidns`; a reader entry has an owner word and
stamps too, and its `mode` is its guard word.
The geometry line does not store where the reader table, the slots and the
description table start; open computes them from `capacity`, `slot_size`,
`max_readers` and `types_size`. Every offset is 64-bit. The full
specification is in `docs/reference/segment-layout.md`.

### Record encoding

Fields and record members are placed in declared order, each starting at
the next multiple of its own alignment, as a C compiler places a struct's
members. A `str`, `bytes` or `decimal` takes `round_up(4 + capacity, 4)`
bytes and a `max_array` `round_up(64 + data, 64)`; the capacity stays the
write limit and the entry's `extra` holds it. The native module converts
values to and from these bytes; nothing is pickled. Everything is
little-endian. `docs/reference/segment-layout.md` gives every kind and its
bytes.

At most 256 fields; a capacity is 1 byte to 1 MiB, and a collection's
capacity counts elements, 1 to 1048576.

### Lifecycle

- `close()` interrupts and stops the watcher thread, stops the box's
  request servers, releasing each field, and cancels its pending request
  futures, stops forwarding started with `events.follow`, and detaches
  this box. Later reads and
  writes raise `BoxClosedError`. Garbage collection closes a box too, but
  forwarding it started keeps running until the cycle collector frees its
  events groups.
- `__sharedbox_box__()` returns a capsule whose handle has its own mapping
  of the segment; `close()` and `unlink()` do not affect it.
- `unlink()` removes the name on Linux and does nothing on Windows, where the
  OS frees the segment with its last handle.
- A Linux segment that is never unlinked stays in `/dev/shm`. Most tests use the
  `unique_name` fixture, which removes `/dev/shm/SBX:<name>` afterwards.
- On Linux every open box keeps a file descriptor, so about 1000 open boxes
  reach the default `ulimit -n` of 1024.

## Build

scikit-build-core drives CMake (3.30 or newer), which needs a C++20
compiler (MSVC or GCC) and nanobind (a build dependency); it needs
neither `VCPKG_ROOT` nor Boost. macOS is not supported.

The version comes from git tags through setuptools-scm, written to
`src/sharedbox/_version.py` (ignored by git).

```sh
uv sync --dev                          # creates .venv, builds and installs the extension
uv run python scripts/vscode_setup.py  # once, for VS Code's C/C++ extension
```

`[tool.uv] cache-keys` lists the C++ sources, headers and `cmake/`, so
`uv sync` rebuilds the extension after they change. Build folders are
`build/<wheel tag>`. The wheel also carries `include/sharedbox/` under
`sharedbox/include/` and the CMake config and config version file under
`sharedbox/share/cmake/sharedbox/`, where a scikit-build-core build of a
consumer finds it through its search of site-packages.

Wheels per platform (Windows x64, Linux x86_64 glibc and musl): `cp311-cp311`,
`cp312-abi3` for CPython 3.12 and newer, and `cp314-cp314t` for free-threaded
CPython 3.14. One `nanobind_add_module(... STABLE_ABI FREE_THREADED ...)` line
produces all three.

## Tests

```sh
uv run pytest                          # current interpreter
uv run pytest tests/test_box.py -k pickle
uv run pytest -n auto --dist loadfile  # same suite, split across files
uv run tox                             # py311 to py314, py314t, mypy, lint, docs
uv run tox -e py314t                   # one env
uv run tox -p auto                     # same environments, in parallel
```

`tests/conftest.py` sets `SHAREDBOX_TEST_RUN` once per pytest run and every
process it spawns inherits it, so the fixed segment names in
`tests/test_box.py` (`Motor`, and the two classes in
`test_default_name_ignores_the_spawned_main_module`) stay unique to that
run. That is what lets `-n auto --dist loadfile` and `tox -p auto` run
several workers or environments at once without fighting over the same
segment name.

C++ tests, in `tests/cpp/` (they add this repository the way a
`FetchContent` user does):

```sh
cmake -S tests/cpp -B build-cpp -DCMAKE_BUILD_TYPE=Release
cmake --build build-cpp --config Release
ctest --test-dir build-cpp -C Release --output-on-failure
```

`tests/test_capsule.py` builds the C and C++ consumer in `tests/cpp/consumer/`
against the installed wheel with CMake and skips when CMake is missing;
`SHAREDBOX_REQUIRE_C_CONSUMER=1` makes that a failure. The `cpp_header` CI
job runs the C++ tests on Linux and Windows, again on Linux with
AddressSanitizer and UndefinedBehaviorSanitizer, once more on Linux with
ThreadSanitizer (`tests/cpp/tsan.supp` lists the sequence lock's reads,
which race by design), then the C consumer with that variable set.

Performance check for changes to the read or write path: CodSpeed
(`.github/workflows/codspeed.yml`) counts instructions on Linux for every
pull request, and its check fails when a benchmark slows by more than the
threshold set for the project on CodSpeed. It does not see what MSVC does,
so a pull request that changes the C++ read or write path of a box also
gets the `ops` label, which runs the `Ops` workflow
(`.github/workflows/ops.yaml`); the workflow also runs by hand. On
Windows cp311 it times the `int` and `record` rows of `benchbox ops --fast`
three times on the base branch and three times on the pull request,
alternating, and `scripts/ops_compare.py` writes each side's median and the median of the three rounds' ratios to the job summary. Read the ratios of `read int/SharedBox`,
`write int/SharedBox` and `write+read record/SharedBox`; the last decodes
the record on every read. The `Streams` workflow
(`.github/workflows/streams.yaml`) does the same for `benchbox stream` on
Linux and Windows when a pull request touches the stream, and
`scripts/stream_compare.py` writes the table of medians and ratios.

Property tests (`tests/test_properties_*.py`) run in the normal suite under
the Hypothesis profile `ci` (50 examples); `--hypothesis-profile=thorough`
runs 2000.

Stress tests (`tests/stress/`) carry the `stress` marker and are deselected
by default:

```sh
uv run pytest -m stress                              # about 3 minutes
SHAREDBOX_STRESS_SCALE=0.05 uv run pytest -m stress  # a short run
```

They write their numbers to `build/stress/*.json` and print them at the end
of the run. On CI the `stress` job runs only when the workflow is started
by hand (`workflow_dispatch`), on ubuntu-latest and windows-latest against
the cp312 wheel, and also runs the property tests with the `thorough`
profile.

CI (`.github/workflows/ci.yaml`) builds the wheels above with cibuildwheel,
runs pytest against each wheel, and publishes to PyPI. Its `docs` job runs
`check-docs.yaml` (build the site, then `check_xrefs.py`), and
`publish_docs` publishes the site from `main` and from final releases.
Publishing to PyPI runs only from a GitHub release tagged `vX.Y.Z` and
marked as a release, or `vX.Y.ZrcN` and marked as a pre-release; any other
tag or mismatch between the tag and the pre-release flag fails the build
before it uploads, and so does a final release whose section is missing
from `CHANGELOG.md`. After the upload, `github_release` writes that section
into a final release's notes. Docker runs with `--shm-size=1g`, so keep test
segments under that.

## Usage

```python
import multiprocessing as mp
from typing import Annotated

from sharedbox import Capacity, SharedBox


class Mailbox(SharedBox):
    letters: int
    flag_up: bool
    owner: Annotated[str, Capacity(32)]


def deliver() -> None:
    mailbox = Mailbox.attach()  # finds the box by its class
    mailbox.letters = 1
    mailbox.close()


if __name__ == "__main__":
    with Mailbox(0, False, "Ada") as mailbox:
        mailbox.events.letters.connect(lambda new, old: print(old, "->", new))
        carrier = mp.Process(target=deliver)
        carrier.start()
        carrier.join()  # prints: 0 -> 1
    Mailbox.unlink()
```

A read decodes the stored bytes; a value that cannot be changed (a
`datetime`, or a frozen record, tuple or frozenset holding only such values)
is reused until its field is written. `update(**values)` writes several
fields at once; `watch(field)` and `events` report changes from any process.
`with box.locked() as b:` holds the write lock for the block, so a write
computed from the box's values, such as `b.count += 1`, loses no update; a
block that raises puts every field back. See
`docs/how-to/change-a-field-from-several-processes.md`.
A field declared `Attr[T]` with `attr()` is published by its owner with
`publish`, stamped with the time of each publish, and read by any process,
and may take requests the owner serves; `Setting[T]` adds a setpoint that
other processes change with `set`. See
`docs/how-to/request-work-from-the-owner.md`.
C++ and C code take a box through `__sharedbox_box__` (in C++ with
`sharedbox::python::take_box` from `python.hpp`) or open it by name, and
check its schema hash, which `get_schema_hash` returns in Python; see
`docs/how-to/accept-a-box-in-cpp.md`, `docs/how-to/accept-a-box-in-c.md` and
`docs/how-to/open-a-box-from-a-program.md`.

`SharedStream.create(Item, name, capacity=8)` makes a ring of typed items;
without `name` it gets a new name, and a child process given the stream
attaches to it.
One `SharedSendStream` fills it, and up to `max_readers` readers read it,
each a `SharedReceiveStream` in mode `lossless`, `lossy` or `latest`;
`receive_into` reads into arrays the caller allocated. See
`docs/how-to/send-items-through-a-stream.md`. C++ code takes a stream
through `__sharedbox_stream__`, with `sharedbox::python::take_stream` or
`sharedbox::stream::from_capsule`; see
`docs/how-to/accept-a-stream-in-cpp.md`.

`sharedbox.bluebox.DocumentSender.create(name)` is a `RunEngine` callback
that sends bluesky documents on a channel (`N:control`, one `N:e<seq>` per
descriptor, the box `N:state`), and `DocumentReceiver.attach(name, mode=...)`
receives them in order. Tests: `uv run --group bluebox pytest
tests/test_bluebox*.py`. See
`docs/how-to/send-bluesky-documents-to-another-process.md`.

## Docs

Build and check the site with `uv run tox -e docs`. The rules for pages,
docstrings, and tutorial and example scripts are in
`docs/how-to/write-docs.md`; the contributing guides are the other pages of
the Contributing section in `zensical.toml`.

## Conventions

- Changelog: one towncrier entry file per user-visible change in
  `changelog.d/`, named `<pull request>.<kind>.md`; a pull request with none
  carries the `skip-changelog` label. Nobody edits `CHANGELOG.md` by hand;
  the `Prepare release` workflow writes each section, dated `DD-MM-YYYY`.
  See `docs/how-to/commits-and-prs.md` and `docs/how-to/make-a-release.md`.
- Lint and format Python with `ruff` and C and C++ with `clang-format`
  (`src/sharedbox/_native/`, `include/sharedbox/`, `tests/cpp/`), both run
  through prek: `uv run prek run --all-files`, `uv run tox -e lint`.
- Change dependencies with `uv add` / `uv remove`, never by editing
  `pyproject.toml`.
- Docstrings in `.py` and `.pyi` use the numpydoc format; cross-references
  are mkdocs-style Markdown (``[`name`][path]``), never reStructuredText roles.
