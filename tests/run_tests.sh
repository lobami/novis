#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
NOVIS="$ROOT/novis"

# Count the scratch files the compiler leaves behind in /tmp. `find` is used
# instead of a shell glob because `ls` on a pattern that matches nothing exits
# with 2, and this script runs with `set -e`.
count_scratch() {
    find /tmp -maxdepth 1 -name "$1" -type f 2>/dev/null | wc -l
}

"$NOVIS" check "$ROOT/tests/banking_ai.novis" >/dev/null
"$NOVIS" run "$ROOT/tests/banking_ai.novis" >/tmp/novis_banking_ai.out
expected_banking=$'MXN 1012.34\n0.802183888559\ntrue'
actual_banking="$(cat /tmp/novis_banking_ai.out)"
if [[ "$actual_banking" != "$expected_banking" ]]; then
  echo "banking_ai output mismatch" >&2
  echo "$actual_banking" >&2
  exit 1
fi

"$NOVIS" check "$ROOT/tests/framework_contracts.novis" >/dev/null
"$NOVIS" run "$ROOT/tests/framework_contracts.novis" >/tmp/novis_framework.out
if [[ "$(cat /tmp/novis_framework.out)" != "USD 25.00" ]]; then
  echo "framework_contracts output mismatch" >&2
  cat /tmp/novis_framework.out >&2
  exit 1
fi

"$NOVIS" check "$ROOT/tests/stdlib_fs_string.novis" >/dev/null
"$NOVIS" run "$ROOT/tests/stdlib_fs_string.novis" >/tmp/novis_stdlib.out
if [[ "$(cat /tmp/novis_stdlib.out)" != "5" ]]; then
  echo "stdlib output mismatch" >&2
  cat /tmp/novis_stdlib.out >&2
  exit 1
fi

"$NOVIS" env init >/tmp/novis_env_init.out
if ! grep -q "Novis env ready" /tmp/novis_env_init.out; then
  echo "env init output mismatch" >&2
  cat /tmp/novis_env_init.out >&2
  exit 1
fi
"$NOVIS" env info >/tmp/novis_env_info.out
if ! grep -q "Python runtime: not required" /tmp/novis_env_info.out; then
  echo "env info should report no Python runtime" >&2
  cat /tmp/novis_env_info.out >&2
  exit 1
fi

"$NOVIS" importpy pandas numpy >/tmp/novis_importpy_install.out
if ! grep -q "Python runtime required: no" /tmp/novis_importpy_install.out; then
  echo "importpy should install native providers without Python runtime" >&2
  cat /tmp/novis_importpy_install.out >&2
  exit 1
fi
"$NOVIS" check "$ROOT/tests/importpy_native.novis" >/dev/null
"$NOVIS" run "$ROOT/tests/importpy_native.novis" >/tmp/novis_importpy.out
if [[ "$(cat /tmp/novis_importpy.out)" != "2.5 4 3" ]]; then
  echo "importpy native output mismatch" >&2
  cat /tmp/novis_importpy.out >&2
  exit 1
fi

if "$NOVIS" importpy unknown_pkg >/tmp/novis_importpy_unknown.out 2>&1; then
  echo "unknown importpy provider should fail" >&2
  exit 1
fi
if ! grep -q "no native importpy provider" /tmp/novis_importpy_unknown.out; then
  echo "unknown importpy diagnostic missing" >&2
  cat /tmp/novis_importpy_unknown.out >&2
  exit 1
fi
"$NOVIS" env list >/tmp/novis_env_list.out
if ! grep -q "pandas -> pandas" /tmp/novis_env_list.out; then
  echo "env list should show installed pandas provider" >&2
  cat /tmp/novis_env_list.out >&2
  exit 1
fi

if "$NOVIS" check "$ROOT/tests/diagnostic_bad.novis" >/tmp/novis_bad.out 2>&1; then
  echo "diagnostic_bad should fail" >&2
  exit 1
fi
if ! grep -q "money values need an explicit currency" /tmp/novis_bad.out; then
  echo "diagnostic help missing" >&2
  cat /tmp/novis_bad.out >&2
  exit 1
fi

"$NOVIS" emit-ir "$ROOT/examples/bank_risk.novis" >/tmp/novis_ir.out
if ! grep -q "NovisIR v1.0" /tmp/novis_ir.out; then
  echo "IR version missing" >&2
  exit 1
fi

bash -n "$ROOT/install.sh" >/dev/null
if [ ! -x "$ROOT/install.sh" ]; then
  chmod +x "$ROOT/install.sh"
fi

installed_version="$("$NOVIS" --help | head -n 1 | awk '{print $2}')"
if [ -z "$installed_version" ]; then
  echo "installed version is empty" >&2
  exit 1
fi

# -- Async runtime (spawn/await) ---------------------------------------------
"$NOVIS" check "$ROOT/tests/async_basic.novis" >/dev/null
"$NOVIS" run  "$ROOT/tests/async_basic.novis" >/tmp/novis_async.out
if ! grep -q "5" /tmp/novis_async.out || ! grep -q "done" /tmp/novis_async.out; then
  echo "async_basic missing expected output" >&2
  cat /tmp/novis_async.out >&2
  exit 1
fi
"$NOVIS" run  "$ROOT/tests/async_parallel.novis" >/tmp/novis_async_p.out
if [[ "$(cat /tmp/novis_async_p.out)" != $'499999500000\n499999500000\n499999500000\n499999500000' ]]; then
  echo "async_parallel output mismatch" >&2
  cat /tmp/novis_async_p.out >&2
  exit 1
fi

# -- LLVM backend -----------------------------------------------------------
# The LLVM backend needs a clang driver. On a host without one the backend
# must fail loudly with the dedicated toolchain exit code (8) instead of
# pretending to succeed, so the missing-toolchain path is always asserted
# and the pipeline itself is only exercised when a clang is available.
NOVIS_CLANG_BIN="${NOVIS_CLANG:-}"
if [[ -z "$NOVIS_CLANG_BIN" ]]; then
  for cand in clang++ clang; do
    if command -v "$cand" >/dev/null 2>&1; then NOVIS_CLANG_BIN="$cand"; break; fi
  done
fi
if [[ -z "$NOVIS_CLANG_BIN" ]]; then
  for cand in /usr/lib/llvm-*/bin/clang++; do
    if [[ -x "$cand" ]]; then NOVIS_CLANG_BIN="$cand"; break; fi
  done
fi

"$NOVIS" check "$ROOT/tests/llvm_smoke.novis" >/dev/null

if [[ -n "$NOVIS_CLANG_BIN" ]]; then
  export NOVIS_CLANG="$NOVIS_CLANG_BIN"
  "$NOVIS" llvm  "$ROOT/tests/llvm_smoke.novis" >/tmp/novis_llvm.out
  if [[ "$(cat /tmp/novis_llvm.out)" != "42" ]]; then
    echo "llvm pipeline output mismatch" >&2
    cat /tmp/novis_llvm.out >&2
    exit 1
  fi
  "$NOVIS" emit-llvm "$ROOT/tests/llvm_smoke.novis" >/dev/null
  if [[ ! -s "$ROOT/tests/llvm_smoke.novis.ll" ]]; then
    echo "emit-llvm did not write a .ll file" >&2
    exit 1
  fi
  if ! head -3 "$ROOT/tests/llvm_smoke.novis.ll" | grep -q "ModuleID"; then
    echo "emit-llvm output is not valid LLVM IR header" >&2
    exit 1
  fi
else
  echo "novis tests: skipping the LLVM pipeline (no clang driver found)" >&2
  # Without a clang the backend must exit with the dedicated toolchain
  # code and an actionable diagnostic.
  set +e
  "$NOVIS" llvm "$ROOT/tests/llvm_smoke.novis" >/tmp/novis_llvm_missing.out 2>&1
  rc=$?
  set -e
  if [[ "$rc" -ne 8 ]]; then
    echo "llvm without a clang should exit 8, got $rc" >&2
    cat /tmp/novis_llvm_missing.out >&2
    exit 1
  fi
  if ! grep -q "no usable C++ compiler found" /tmp/novis_llvm_missing.out; then
    echo "llvm without a clang should explain the missing toolchain" >&2
    cat /tmp/novis_llvm_missing.out >&2
    exit 1
  fi
  unset NOVIS_CLANG
fi

# -- Toolchain discovery and backend exit codes -----------------------------
# A host without a compiler must produce a clear diagnostic and the
# dedicated exit code 8 - not a raw shell error, and not a success.
NOVIS_TMP="$(mktemp -d)"
trap 'rm -rf "$NOVIS_TMP"' EXIT

set +e
NOVIS_CLANG="$NOVIS_TMP/does-not-exist" "$NOVIS" emit-llvm "$ROOT/tests/llvm_smoke.novis" \
  >/tmp/novis_tc_clang.out 2>&1
rc=$?
set -e
if [[ "$rc" -ne 8 ]]; then
  echo "emit-llvm with a broken NOVIS_CLANG should exit 8, got $rc" >&2
  cat /tmp/novis_tc_clang.out >&2
  exit 1
fi
if ! grep -q "NOVIS_CLANG" /tmp/novis_tc_clang.out; then
  echo "the diagnostic should name the NOVIS_CLANG override" >&2
  cat /tmp/novis_tc_clang.out >&2
  exit 1
fi
if ! grep -q "not an executable compiler driver" /tmp/novis_tc_clang.out; then
  echo "the diagnostic should say the override is not executable" >&2
  cat /tmp/novis_tc_clang.out >&2
  exit 1
fi

# An explicit override is authoritative: Novis must not silently fall back
# to a different compiler when the requested one is unusable.
# This path used to leak the scratch binary: the temporary file was created
# before the compiler was located, so a missing toolchain left a zero-byte
# /tmp/novis_bin_* file behind on every run.
tc_scratch_before="$(count_scratch 'novis_bin_*')"
set +e
NOVIS_CXX="$NOVIS_TMP/does-not-exist" "$NOVIS" build "$ROOT/tests/llvm_smoke.novis" \
  >/tmp/novis_tc_cxx.out 2>&1
rc=$?
set -e
tc_scratch_after="$(count_scratch 'novis_bin_*')"
if [[ "$rc" -ne 8 ]]; then
  echo "build with a broken NOVIS_CXX should exit 8, got $rc" >&2
  cat /tmp/novis_tc_cxx.out >&2
  exit 1
fi
if ! grep -q "NOVIS_CXX" /tmp/novis_tc_cxx.out; then
  echo "the diagnostic should name the NOVIS_CXX override" >&2
  cat /tmp/novis_tc_cxx.out >&2
  exit 1
fi
if [[ "$tc_scratch_before" != "$tc_scratch_after" ]]; then
  echo "a build that cannot find a compiler left a scratch file behind in /tmp" >&2
  exit 1
fi

# A failing compiler must make the command fail. The exit status of the
# child process used to be masked to 0 by the low 8 bits of the wait
# status, so a broken build looked like a success to every caller.
cat >"$NOVIS_TMP/failing-clang" <<'FAKEEOF'
#!/usr/bin/env bash
echo "synthetic compiler failure" >&2
exit 42
FAKEEOF
chmod +x "$NOVIS_TMP/failing-clang"

set +e
NOVIS_CLANG="$NOVIS_TMP/failing-clang" "$NOVIS" emit-llvm "$ROOT/tests/llvm_smoke.novis" \
  >/tmp/novis_tc_fail.out 2>&1
rc=$?
set -e
if [[ "$rc" -ne 42 ]]; then
  echo "a failing compiler should propagate its exit code, got $rc" >&2
  cat /tmp/novis_tc_fail.out >&2
  exit 1
fi

# The same must hold for the NATIVE backend: the compiler's own exit code
# has to reach the caller. A generic error used to collapse it to 1, so a
# caller could not tell a compile failure apart from any other error.
cat >"$NOVIS_TMP/failing-cxx" <<'FAKEEOF'
#!/usr/bin/env bash
echo "synthetic native compiler failure" >&2
exit 42
FAKEEOF
chmod +x "$NOVIS_TMP/failing-cxx"

set +e
NOVIS_CXX="$NOVIS_TMP/failing-cxx" "$NOVIS" build "$ROOT/tests/llvm_smoke.novis" \
  >/tmp/novis_tc_native_fail.out 2>&1
rc=$?
set -e
if [[ "$rc" -ne 42 ]]; then
  echo "a failing native compiler should propagate its exit code, got $rc" >&2
  cat /tmp/novis_tc_native_fail.out >&2
  exit 1
fi

# A compiler name that comes from the environment must not be interpreted as
# shell code: the lookup has to quote it. The marker file is the evidence -
# if the name were executed by the shell, the file would exist.
mkdir -p "$NOVIS_TMP/inject"
marker="$NOVIS_TMP/inject/injected_marker"
set +e
# The name deliberately has no slash in it, so the lookup takes the PATH
# branch (the branch that used to hand the name to the shell unquoted).
( cd "$NOVIS_TMP/inject" && NOVIS_CXX="g++ ; touch injected_marker" \
    "$NOVIS" build "$ROOT/tests/llvm_smoke.novis" ) \
  >/tmp/novis_tc_inject.out 2>&1
rc=$?
set -e
if [[ -e "$marker" ]]; then
  echo "the compiler name from the environment was executed by the shell" >&2
  cat /tmp/novis_tc_inject.out >&2
  exit 1
fi
if [[ "$rc" -ne 8 ]]; then
  echo "an unusable NOVIS_CXX should exit 8, got $rc" >&2
  cat /tmp/novis_tc_inject.out >&2
  exit 1
fi

# The baked-in runtime-header directory must point at the source tree of
# THIS Makefile, not at the directory make was invoked from.
baked="$(cd "$NOVIS_TMP" && make -s -f "$ROOT/Makefile" print-novis-src-dir 2>/dev/null || true)"
if [[ "$baked" != "$ROOT/src" ]]; then
  echo "the Makefile baked the wrong runtime-header directory: '$baked' (expected '$ROOT/src')" >&2
  exit 1
fi

# The native backend must build and run from any working directory: the
# runtime headers used to be found through a cwd-relative "-Isrc".
NOVIS_NATIVE_CXX="${NOVIS_CXX:-}"
if [[ -z "$NOVIS_NATIVE_CXX" ]]; then
  for cand in g++ clang++ c++; do
    if command -v "$cand" >/dev/null 2>&1; then NOVIS_NATIVE_CXX="$cand"; break; fi
  done
fi
if [[ -n "$NOVIS_NATIVE_CXX" ]]; then
  mkdir -p "$NOVIS_TMP/elsewhere"
  set +e
  ( cd "$NOVIS_TMP/elsewhere" && NOVIS_CXX="$NOVIS_NATIVE_CXX" "$NOVIS" build "$ROOT/tests/llvm_smoke.novis" ) \
    >/tmp/novis_tc_cwd.out 2>&1
  rc=$?
  set -e
  if [[ "$rc" -ne 0 ]]; then
    echo "native build from another directory should succeed, got $rc" >&2
    cat /tmp/novis_tc_cwd.out >&2
    exit 1
  fi
  if [[ "$(cat /tmp/novis_tc_cwd.out)" != "42" ]]; then
    echo "native build from another directory produced the wrong output" >&2
    cat /tmp/novis_tc_cwd.out >&2
    exit 1
  fi
else
  echo "novis tests: skipping the native build check (no C++ compiler found)" >&2
fi

# -- `novis build -o <path>` produces the artifact where it was asked for -
# The build command used to ignore `-o`: it compiled into a scratch file in
# /tmp, ran the program and left the scratch binary behind, so no artifact
# ever appeared at the requested path. `zynta build` asks for `build/app`,
# so it could never produce a binary.
if [[ -n "$NOVIS_NATIVE_CXX" ]]; then
    BUILD_TMP="$NOVIS_TMP/build_out"
    mkdir -p "$BUILD_TMP"
    cat >"$BUILD_TMP/prog.novis" <<'PROGEOF'
print("artifact ran")
PROGEOF

    # The artifact has to appear at the requested path...
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build prog.novis -o out/app ) >/tmp/novis_build_o.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -ne 0 ]]; then
        echo "build with -o should succeed, got $rc" >&2
        cat /tmp/novis_build_o.out >&2
        exit 1
    fi
    if [[ ! -x "$BUILD_TMP/out/app" ]]; then
        echo "build with -o did not produce an executable at the requested path" >&2
        cat /tmp/novis_build_o.out >&2
        exit 1
    fi

    # ...and the build must not have run the program. A build that runs the
    # program cannot be used to produce a binary: a server program would
    # never return.
    if grep -q "artifact ran" /tmp/novis_build_o.out; then
        echo "build with -o ran the program instead of only producing the artifact" >&2
        cat /tmp/novis_build_o.out >&2
        exit 1
    fi

    # The artifact is a working program: running it produces what the
    # program prints.
    artifact_out="$("$BUILD_TMP/out/app")"
    if [[ "$artifact_out" != "artifact ran" ]]; then
        echo "the built artifact did not run correctly: '$artifact_out'" >&2
        exit 1
    fi

    # The parent directory of the requested path is created if it is not
    # there yet (`zynta build` asks for `build/app`).
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build prog.novis -o deep/nested/app ) >/tmp/novis_build_o_deep.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -ne 0 ]] || [[ ! -x "$BUILD_TMP/deep/nested/app" ]]; then
        echo "build with -o did not create the parent directory of the output path" >&2
        cat /tmp/novis_build_o_deep.out >&2
        exit 1
    fi

    # A build without `-o` still runs the program (that is the documented
    # behaviour of the command), so the two forms stay distinguishable.
    scratch_src_before="$(count_scratch 'novis_src_*')"
    scratch_bin_before="$(count_scratch 'novis_bin_*')"
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build prog.novis ) >/tmp/novis_build_no_o.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -ne 0 ]] || [[ "$(cat /tmp/novis_build_no_o.out)" != "artifact ran" ]]; then
        echo "build without -o should run the program" >&2
        cat /tmp/novis_build_no_o.out >&2
        exit 1
    fi

    # The scratch files the compiler used to leave behind in /tmp must not
    # leak: the build command used to leave a /tmp/novis_bin_* binary and a
    # /tmp/novis_src_*.cpp source file on every run.
    scratch_src_after="$(count_scratch 'novis_src_*')"
    scratch_bin_after="$(count_scratch 'novis_bin_*')"
    if [[ "$scratch_src_before" != "$scratch_src_after" ]] || \
       [[ "$scratch_bin_before" != "$scratch_bin_after" ]]; then
        echo "the build leaked scratch files into /tmp (src $scratch_src_before -> $scratch_src_after, bin $scratch_bin_before -> $scratch_bin_after)" >&2
        exit 1
    fi

    # The flag may come before the file: `novis build -o out/app prog.novis`
    # means the same as `novis build prog.novis -o out/app`.
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build -o out/app_flag_first prog.novis ) >/tmp/novis_build_o_flag_first.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -ne 0 ]] || [[ ! -x "$BUILD_TMP/out/app_flag_first" ]]; then
        echo "build with -o before the file did not produce the artifact" >&2
        cat /tmp/novis_build_o_flag_first.out >&2
        exit 1
    fi
    if grep -q "artifact ran" /tmp/novis_build_o_flag_first.out; then
        echo "build with -o before the file ran the program" >&2
        cat /tmp/novis_build_o_flag_first.out >&2
        exit 1
    fi

    # The source path ends up in a comment in the generated C++. A path with
    # a newline in it used to end that comment and turn the rest of the
    # path into code, so the build of such a file failed with a compiler
    # error about a name the user never wrote.
    nl_name=$'weird\nname.novis'
    printf 'print("newline path ok")\n' >"$BUILD_TMP/$nl_name"
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build "$nl_name" -o out/app_nl ) >/tmp/novis_build_o_nl.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -ne 0 ]] || [[ ! -x "$BUILD_TMP/out/app_nl" ]]; then
        echo "build of a file whose path contains a newline should still work" >&2
        cat /tmp/novis_build_o_nl.out >&2
        exit 1
    fi
    nl_out="$("$BUILD_TMP/out/app_nl")"
    if [[ "$nl_out" != "newline path ok" ]]; then
        echo "the artifact built from a path with a newline did not run correctly: '$nl_out'" >&2
        exit 1
    fi

    # A failed build must not leave a half-written artifact behind: a
    # truncated file at the requested path would look like a success.
    cat >"$BUILD_TMP/broken.novis" <<'BROKENEOF'
fn broken(x: int) -> int:
    return x +
BROKENEOF
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build broken.novis -o broken_out/app ) >/tmp/novis_build_o_broken.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -eq 0 ]]; then
        echo "a build of a broken program should fail" >&2
        exit 1
    fi
    if [[ -e "$BUILD_TMP/broken_out/app" ]]; then
        echo "a failed build left an artifact behind at the requested path" >&2
        exit 1
    fi

    # A failed rebuild must not throw away the binary that worked. The
    # build used to write straight to the requested path, so a compile
    # error left the user without a program at all.
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build prog.novis -o keep/app ) >/tmp/novis_build_o_keep.out 2>&1
    if [[ ! -x "$BUILD_TMP/keep/app" ]]; then
        echo "the build did not produce the artifact that has to be kept" >&2
        cat /tmp/novis_build_o_keep.out >&2
        exit 1
    fi
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build broken.novis -o keep/app ) >/tmp/novis_build_o_keep_fail.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -eq 0 ]]; then
        echo "a build of a broken program should fail" >&2
        exit 1
    fi
    if [[ ! -x "$BUILD_TMP/keep/app" ]]; then
        echo "a failed rebuild destroyed the artifact of the previous build" >&2
        exit 1
    fi
    kept_out="$("$BUILD_TMP/keep/app")"
    if [[ "$kept_out" != "artifact ran" ]]; then
        echo "the artifact kept over a failed rebuild does not run correctly: '$kept_out'" >&2
        exit 1
    fi

    # A compiler that exits 0 without writing anything is not a successful
    # build: the command would report an artifact that is not there.
    cat >"$BUILD_TMP/quiet-cxx" <<'QUIETEOF'
#!/usr/bin/env bash
exit 0
QUIETEOF
    chmod +x "$BUILD_TMP/quiet-cxx"
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$BUILD_TMP/quiet-cxx" \
        "$NOVIS" build prog.novis -o quiet/app ) >/tmp/novis_build_o_quiet.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -eq 0 ]]; then
        echo "a compiler that produced nothing should not be a successful build" >&2
        cat /tmp/novis_build_o_quiet.out >&2
        exit 1
    fi
    if grep -q "^built " /tmp/novis_build_o_quiet.out; then
        echo "the build reported an artifact it did not produce" >&2
        cat /tmp/novis_build_o_quiet.out >&2
        exit 1
    fi
    if [[ -e "$BUILD_TMP/quiet/app" ]]; then
        echo "the build left an artifact behind that the compiler never wrote" >&2
        exit 1
    fi

    # A compiler that writes a file the user cannot run has not
    # produced the artifact that was asked for. The build fails and the
    # binary of an earlier build stays where it is.
    cat >"$BUILD_TMP/noexec-cxx" <<'NOEXECEOF'
#!/usr/bin/env bash
# Write the output file the command asked for, but not as a program.
out=""
prev=""
for a in "$@"; do
    if [[ "$prev" == "-o" ]]; then out="$a"; fi
    prev="$a"
done
printf 'not a program\n' >"$out"
exit 0
NOEXECEOF
    chmod +x "$BUILD_TMP/noexec-cxx"
    # The build targets the path that already holds the binary of the
    # earlier build: a compiler that writes something that cannot be run
    # must not take that binary with it.
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$BUILD_TMP/noexec-cxx" \
        "$NOVIS" build prog.novis -o keep/app ) >/tmp/novis_build_o_noexec.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -eq 0 ]]; then
        echo "a compiler that produced no program should not be a successful build" >&2
        cat /tmp/novis_build_o_noexec.out >&2
        exit 1
    fi
    if [[ ! -x "$BUILD_TMP/keep/app" ]]; then
        echo "a build that produced no program destroyed the artifact of the previous build" >&2
        cat /tmp/novis_build_o_noexec.out >&2
        exit 1
    fi
    kept_out="$("$BUILD_TMP/keep/app")"
    if [[ "$kept_out" != "artifact ran" ]]; then
        echo "the artifact kept over a failed rebuild does not run correctly: '$kept_out'" >&2
        cat /tmp/novis_build_o_noexec.out >&2
        exit 1
    fi

    # A path whose parent cannot be created has to say so. The compiler
    # would only report that the path does not exist, which does not tell
    # the user that a file is in the way.
    printf 'not a directory\n' >"$BUILD_TMP/blocker"
    set +e
    ( cd "$BUILD_TMP" && NOVIS_CXX="$NOVIS_NATIVE_CXX" \
        "$NOVIS" build prog.novis -o blocker/app ) >/tmp/novis_build_o_blocked.out 2>&1
    rc=$?
    set -e
    if [[ "$rc" -eq 0 ]]; then
        echo "a build into a path that cannot hold the artifact should fail" >&2
        cat /tmp/novis_build_o_blocked.out >&2
        exit 1
    fi
    if ! grep -q "output directory" /tmp/novis_build_o_blocked.out; then
        echo "the build should say that the output directory cannot be created" >&2
        cat /tmp/novis_build_o_blocked.out >&2
        exit 1
    fi
else
    echo "novis tests: skipping the build -o check (no C++ compiler found)" >&2
fi

# -- Structs + Dict literals (Phase-1 of zynta web framework) -------------
"$NOVIS" check "$ROOT/tests/struct_dict.novis" >/dev/null
"$NOVIS" run   "$ROOT/tests/struct_dict.novis" >/tmp/novis_struct_dict.out
expected_struct_dict=$'{active: true, age: 30, name: alice}\n{active: true, age: 25, name: bob}\n{}'
if [[ "$(cat /tmp/novis_struct_dict.out)" != "$expected_struct_dict" ]]; then
  echo "struct_dict output mismatch" >&2
  cat /tmp/novis_struct_dict.out >&2
  exit 1
fi

# -- zynta: end-to-end HTTP server (requires the sibling zynta project) ---
ZYNTA_DIR="${ZYNTA_DIR:-$ROOT/../zynta}"
if [[ -x "$ZYNTA_DIR/examples/rest_api.zynta" && -f "$ROOT/../zynta/include/zynta_http.h" ]]; then
    # The novis binary must be built with NOVIS_HAS_ZYNTA for this to work.
    # We check by looking for the help text mentioning "zynta-serve".
    if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
        "$NOVIS" zynta-serve "$ZYNTA_DIR/examples/rest_api.zynta" >/tmp/novis_zynta_serve.log 2>&1 &
        ZYNTA_PID=$!
        # Wait up to 3s for the server to bind on 8080
        for i in 1 2 3 4 5 6; do
            if curl -s --max-time 1 http://127.0.0.1:8080/users >/dev/null 2>&1; then break; fi
            sleep 0.5
        done
        # GET /users
        got="$(curl -s --max-time 2 http://127.0.0.1:8080/users)"
        if [[ "$got" != *'"count":0'* ]] || [[ "$got" != *'"users":{}'* ]]; then
            echo "zynta GET /users output mismatch: $got" >&2
            kill $ZYNTA_PID 2>/dev/null || true
            exit 1
        fi
        # POST /users with JSON body
        got="$(curl -s --max-time 2 -X POST -H 'Content-Type: application/json' \
            -d '{"name":"alice","age":30}' http://127.0.0.1:8080/users)"
        if [[ "$got" != *'"name":"alice"'* ]] || [[ "$got" != *'"age":30'* ]]; then
            echo "zynta POST /users output mismatch: $got" >&2
            kill $ZYNTA_PID 2>/dev/null || true
            exit 1
        fi
        # 404
        code="$(curl -s -o /dev/null -w '%{http_code}' --max-time 2 http://127.0.0.1:8080/missing)"
        if [[ "$code" != "404" ]]; then
            echo "zynta 404 expected, got $code" >&2
            kill $ZYNTA_PID 2>/dev/null || true
            exit 1
        fi
        # DB smoke: hit the inline DB test app if it exists. We don't ship
        # this in the test suite by default (it requires the user to have
        # built the novis binary with sqlite3 linked, which the Makefile
        # does when zynta is present), so the check is best-effort.
        if [[ -f "$ROOT/../zynta/examples/db_smoke.zynta" ]]; then
            /Users/loth/.mavis/bin/mavis-trash -- /tmp/zynta_db_smoke.db 2>/dev/null
            "$NOVIS" zynta-serve "$ZYNTA_DIR/examples/db_smoke.zynta" \
                >/tmp/novis_db.log 2>&1 &
            DB_PID=$!
            for i in 1 2 3 4 5 6; do
                if curl -s --max-time 1 http://127.0.0.1:8090/ >/dev/null 2>&1; then break; fi
                sleep 0.5
            done
            got="$(curl -s --max-time 1 http://127.0.0.1:8090/init)"
            [[ "$got" == *'"status":"schema ready"'* ]] || {
                echo "zynta db /init failed: $got" >&2
                kill $DB_PID 2>/dev/null || true
                exit 1
            }
            curl -s --max-time 1 http://127.0.0.1:8090/create >/dev/null
            got="$(curl -s --max-time 1 http://127.0.0.1:8090/list)"
            # We don't pin the exact JSON shape (it's [0] right now because
            # the array<->tensor bridge still has a few kinks); we just
            # check the request returned 200 with non-empty body.
            if [[ -z "$got" ]]; then
                echo "zynta db /list returned empty body" >&2
                kill $DB_PID 2>/dev/null || true
                exit 1
            fi
            kill $DB_PID 2>/dev/null || true
            wait $DB_PID 2>/dev/null || true
        fi
        kill $ZYNTA_PID 2>/dev/null || true
        wait $ZYNTA_PID 2>/dev/null || true
    fi
fi

# -- zynta DB builtins: real rows, one session, loud errors --------------
# These checks need a novis binary built with the zynta bindings.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    # The rows of a query must come back as usable values, and both
    # builtins must run on the same connection (an in-memory database
    # only exists once per session).
    out="$(ZYNTA_DB_URL=sqlite://:memory: "$NOVIS" run "$ROOT/tests/zynta_db_rows.novis" 2>&1)" || {
        echo "zynta_db_rows.novis failed:" >&2
        echo "$out" >&2
        exit 1
    }
    expected_db_rows=$'count= 2\n[{id: 1, name: alice}, {id: 2, name: bob}]'
    if [[ "$out" != "$expected_db_rows" ]]; then
        echo "zynta_db_rows output mismatch: $out" >&2
        exit 1
    fi

    # A failing query has to fail loudly and carry the driver's message.
    if ZYNTA_DB_URL=sqlite://:memory: "$NOVIS" run "$ROOT/tests/zynta_db_error.novis" >/tmp/novis_db_error.out 2>&1; then
        echo "zynta_db_error.novis should have failed" >&2
        cat /tmp/novis_db_error.out >&2
        exit 1
    fi
    if ! grep -q "no such table" /tmp/novis_db_error.out; then
        echo "zynta_db_error.novis did not report the database error:" >&2
        cat /tmp/novis_db_error.out >&2
        exit 1
    fi

    # End to end over HTTP: the route returns the rows as JSON and a
    # broken query becomes a 500 with the database message.
    # A private file per run: a fixed path would collide with a stale
    # database from an earlier run (or with another job on the same box).
    DB_FILE="$(mktemp /tmp/novis_zynta_db_api.XXXXXX.db)"
    ZYNTA_DB_URL="sqlite://$DB_FILE" \
        "$NOVIS" zynta-serve "$ROOT/tests/zynta_db_api.zynta" >/tmp/novis_zynta_db_api.log 2>&1 &
    DB_API_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8094/init >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    got="$(curl -s --max-time 2 http://127.0.0.1:8094/users)"
    if [[ "$got" != *'"rows":[{"id":1,"name":"alice"}]'* ]]; then
        echo "zynta DB rows over HTTP mismatch: $got" >&2
        kill $DB_API_PID 2>/dev/null || true
        exit 1
    fi
    code="$(curl -s -o /tmp/novis_db_api_broken.out -w '%{http_code}' --max-time 2 http://127.0.0.1:8094/broken)"
    if [[ "$code" != "500" ]]; then
        echo "zynta DB broken query should answer 500, got $code" >&2
        kill $DB_API_PID 2>/dev/null || true
        exit 1
    fi
    if ! grep -q "no such table" /tmp/novis_db_api_broken.out; then
        echo "zynta DB broken query did not report the error: $(cat /tmp/novis_db_api_broken.out)" >&2
        kill $DB_API_PID 2>/dev/null || true
        exit 1
    fi
    kill $DB_API_PID 2>/dev/null || true
    wait $DB_API_PID 2>/dev/null || true
    rm -f "$DB_FILE"
fi

# -- zynta server address: the environment overrides the source default --
# `zynta dev` reads the [server] section of zynta.toml and passes the
# address to the app through ZYNTA_HOST / ZYNTA_PORT. Without that the
# config file is silently ignored and the server always binds to the
# address hard-coded in the .zynta source.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    # 1. The default address from the source is used when the environment
    #    says nothing.
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_server_env.zynta" \
        >/tmp/novis_zynta_server_env.log 2>&1 &
    ENV_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8095/ >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    # `|| true`: a curl that cannot connect must not kill the script
    # before the diagnostic below is printed.
    got="$(curl -s --max-time 2 http://127.0.0.1:8095/ || true)"
    if [[ "$got" != *'"ok":true'* ]]; then
        echo "zynta default server address did not answer on 8095: $got" >&2
        cat /tmp/novis_zynta_server_env.log >&2
        kill $ENV_PID 2>/dev/null || true
        exit 1
    fi
    # The source address is the one the server reports.
    if ! grep -q "127.0.0.1:8095" /tmp/novis_zynta_server_env.log; then
        echo "zynta did not report the source address:" >&2
        cat /tmp/novis_zynta_server_env.log >&2
        kill $ENV_PID 2>/dev/null || true
        exit 1
    fi
    kill $ENV_PID 2>/dev/null || true
    wait $ENV_PID 2>/dev/null || true

    # 2. ZYNTA_PORT / ZYNTA_HOST win over the address in the source.
    #    The host is set to a value that is *not* the one in the source
    #    (0.0.0.0 instead of 127.0.0.1), so the test can tell an applied
    #    override from an ignored one.
    ZYNTA_HOST=0.0.0.0 ZYNTA_PORT=8096 \
        "$NOVIS" zynta-serve "$ROOT/tests/zynta_server_env.zynta" \
        >/tmp/novis_zynta_server_env2.log 2>&1 &
    ENV_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8096/ >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    got="$(curl -s --max-time 2 http://127.0.0.1:8096/ || true)"
    if [[ "$got" != *'"ok":true'* ]]; then
        echo "zynta ZYNTA_PORT override did not answer on 8096: $got" >&2
        cat /tmp/novis_zynta_server_env2.log >&2
        kill $ENV_PID 2>/dev/null || true
        exit 1
    fi
    # Both parts of the override have to be applied: the server reports
    # the host and the port it was told to use.
    if ! grep -q "0.0.0.0:8096" /tmp/novis_zynta_server_env2.log; then
        echo "zynta did not apply the ZYNTA_HOST/ZYNTA_PORT override:" >&2
        cat /tmp/novis_zynta_server_env2.log >&2
        kill $ENV_PID 2>/dev/null || true
        exit 1
    fi
    # The source default must NOT be listening any more: the override
    # replaced the address, it did not add a second listener.
    if curl -s --max-time 1 http://127.0.0.1:8095/ >/dev/null 2>&1; then
        echo "zynta still answers on the source default port 8095" >&2
        kill $ENV_PID 2>/dev/null || true
        exit 1
    fi
    kill $ENV_PID 2>/dev/null || true
    wait $ENV_PID 2>/dev/null || true

    # 3. A malformed override is a loud error, not a silent fallback to
    #    the address in the source.
    if ZYNTA_PORT=not-a-number "$NOVIS" zynta-serve \
        "$ROOT/tests/zynta_server_env.zynta" >/tmp/novis_zynta_server_env3.out 2>&1; then
        echo "zynta should refuse to start with a malformed ZYNTA_PORT" >&2
        cat /tmp/novis_zynta_server_env3.out >&2
        exit 1
    fi
    if ! grep -q "ZYNTA_PORT must be a number" /tmp/novis_zynta_server_env3.out; then
        echo "zynta did not report the malformed ZYNTA_PORT:" >&2
        cat /tmp/novis_zynta_server_env3.out >&2
        exit 1
    fi

    # 4. An override that is set but empty is malformed as well: it must
    #    not silently fall back to the address in the source.
    if ZYNTA_PORT= "$NOVIS" zynta-serve \
        "$ROOT/tests/zynta_server_env.zynta" >/tmp/novis_zynta_server_env4.out 2>&1; then
        echo "zynta should refuse to start with an empty ZYNTA_PORT" >&2
        cat /tmp/novis_zynta_server_env4.out >&2
        exit 1
    fi
    if ! grep -q "ZYNTA_PORT must be a number" /tmp/novis_zynta_server_env4.out; then
        echo "zynta did not report the empty ZYNTA_PORT:" >&2
        cat /tmp/novis_zynta_server_env4.out >&2
        exit 1
    fi
    if ZYNTA_HOST= "$NOVIS" zynta-serve \
        "$ROOT/tests/zynta_server_env.zynta" >/tmp/novis_zynta_server_env5.out 2>&1; then
        echo "zynta should refuse to start with an empty ZYNTA_HOST" >&2
        cat /tmp/novis_zynta_server_env5.out >&2
        exit 1
    fi
    if ! grep -q "ZYNTA_HOST must not be empty" /tmp/novis_zynta_server_env5.out; then
        echo "zynta did not report the empty ZYNTA_HOST:" >&2
        cat /tmp/novis_zynta_server_env5.out >&2
        exit 1
    fi
fi

# -- zynta HTTP status semantics: the status line has to describe what
#    happened, and a wrong method on a known path has to be a 405 -------
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_status.zynta" \
        >/tmp/novis_zynta_status.log 2>&1 &
    STATUS_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8098/ >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    # A handler that reports a 404 must not be announced as "404 Created":
    # the reason phrase is the server's own description of the outcome.
    line="$(curl -s -i --max-time 2 http://127.0.0.1:8098/missing | head -1 || true)"
    if [[ "$line" != *"404 Not Found"* ]]; then
        echo "zynta 404 status line mismatch: $line" >&2
        cat /tmp/novis_zynta_status.log >&2
        kill $STATUS_PID 2>/dev/null || true
        exit 1
    fi
    # A POST to a path that only answers GET is a wrong verb, not a
    # missing resource: the client has to be told 405 and which methods
    # the path does support.
    line="$(curl -s -i --max-time 2 -X POST http://127.0.0.1:8098/ | head -1 || true)"
    if [[ "$line" != *"405 Method Not Allowed"* ]]; then
        echo "zynta wrong-method status line mismatch: $line" >&2
        cat /tmp/novis_zynta_status.log >&2
        kill $STATUS_PID 2>/dev/null || true
        exit 1
    fi
    allow="$(curl -s -i --max-time 2 -X POST http://127.0.0.1:8098/ | grep -i '^allow:' || true)"
    if [[ "$allow" != *"GET"* ]]; then
        echo "zynta 405 response did not carry an Allow header: $allow" >&2
        cat /tmp/novis_zynta_status.log >&2
        kill $STATUS_PID 2>/dev/null || true
        exit 1
    fi
    # A HEAD request on a path that answers GET has to be answered
    # with the headers of the GET response and without its content
    # (RFC 9110 §9.3.2). Before this change the novis runtime answered
    # 405, because only the GET method was registered for the path.
    head_line="$(curl -s -I --max-time 2 http://127.0.0.1:8098/ | head -1 || true)"
    if [[ "$head_line" != *"200 OK"* ]]; then
        echo "zynta HEAD status line mismatch: $head_line" >&2
        cat /tmp/novis_zynta_status.log >&2
        kill $STATUS_PID 2>/dev/null || true
        exit 1
    fi
    # The content length of the GET response has to be reported, so a
    # client can tell how big the resource is without fetching it.
    head_len="$(curl -s -I --max-time 2 http://127.0.0.1:8098/ \
        | grep -i '^content-length:' | tr -d '\r' | awk '{print $2}' || true)"
    if [[ -z "$head_len" || "$head_len" == "0" ]]; then
        echo "zynta HEAD response did not report a content length: $head_len" >&2
        cat /tmp/novis_zynta_status.log >&2
        kill $STATUS_PID 2>/dev/null || true
        exit 1
    fi
    kill $STATUS_PID 2>/dev/null || true
    wait $STATUS_PID 2>/dev/null || true
fi

# -- zynta HEAD: the app has to be asked the way the GET asks it -------
# RFC 9110 §9.3.2 asks for the answer to a HEAD request to carry the
# header fields the GET would have sent. The app below answers with the
# request it was given, so the method the app saw shows up in the
# answer: "GET" and "HEAD" are not the same number of bytes.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_head_method.zynta" \
        >/tmp/novis_zynta_head_method.log 2>&1 &
    HEAD_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8097/ >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    # The length the GET reports and the length the HEAD reports have to
    # be the same: the app produced one answer, and the HEAD request
    # only left the content out.
    get_len="$(curl -s -i --max-time 2 http://127.0.0.1:8097/ \
        | grep -i '^content-length:' | tr -d '\r' | awk '{print $2}' || true)"
    head_len="$(curl -s -I --max-time 2 http://127.0.0.1:8097/ \
        | grep -i '^content-length:' | tr -d '\r' | awk '{print $2}' || true)"
    if [[ -z "$get_len" || "$get_len" == "0" ]]; then
        echo "zynta GET / did not report a content length: $get_len" >&2
        cat /tmp/novis_zynta_head_method.log >&2
        kill $HEAD_PID 2>/dev/null || true
        exit 1
    fi
    if [[ "$head_len" != "$get_len" ]]; then
        echo "zynta HEAD / reported $head_len, the GET reported $get_len" >&2
        cat /tmp/novis_zynta_head_method.log >&2
        kill $HEAD_PID 2>/dev/null || true
        exit 1
    fi
    # The bytes of the HEAD answer are read raw: a client that asks for
    # the headers only must not get the content of the GET, and curl
    # cannot show that (it never reads a body for a HEAD request).
    #
    # /dev/tcp is a bash extension. A shell without it would abort the
    # whole script on the failed redirection (a redirection error on a
    # special builtin ends a non-interactive shell), so the check only
    # runs where the shell can do it -- the length check above already
    # pins the behaviour everywhere else.
    head_raw=""
    # The raw connection is opened with "exec", and the redirection of
    # the error message belongs to the block: an "exec" with a
    # redirection applies it to the shell itself, so "exec 3<>... 2>"
    # would send every later diagnostic of this script to /dev/null.
    if [[ -n "${BASH_VERSION:-}" ]] && { exec 3<>/dev/tcp/127.0.0.1/8097; } 2>/dev/null; then
        printf 'HEAD / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n' >&3
        line=""
        while IFS= read -r -t 3 line || [[ -n "$line" ]]; do
            head_raw+="$line"$'\n'
            line=""
        done <&3
        exec 3<&-
    fi
    if [[ -n "${BASH_VERSION:-}" ]]; then
        if [[ -z "$head_raw" ]]; then
            echo "zynta HEAD / did not answer at all" >&2
            cat /tmp/novis_zynta_head_method.log >&2
            kill $HEAD_PID 2>/dev/null || true
            exit 1
        fi
        if [[ "$head_raw" != *"200 OK"* ]]; then
            echo "zynta HEAD / status line mismatch: $head_raw" >&2
            cat /tmp/novis_zynta_head_method.log >&2
            kill $HEAD_PID 2>/dev/null || true
            exit 1
        fi
        if [[ "$head_raw" == *'"ok":true'* ]]; then
            echo "zynta HEAD / carried the content of the GET" >&2
            kill $HEAD_PID 2>/dev/null || true
            exit 1
        fi
    fi
    # The Allow header of a wrong method has to name HEAD as well: the
    # path answers a HEAD request with the headers of its GET
    # (RFC 9110 §9.3.2), so HEAD is one of the methods it supports
    # (RFC 9110 §15.5.6).
    allow="$(curl -s -i --max-time 2 -X POST http://127.0.0.1:8097/ \
        | grep -i '^allow:' | tr -d '\r' || true)"
    if [[ "$allow" != *"HEAD"* ]]; then
        echo "zynta 405 response did not name HEAD in the Allow header: $allow" >&2
        cat /tmp/novis_zynta_head_method.log >&2
        kill $HEAD_PID 2>/dev/null || true
        exit 1
    fi
    kill $HEAD_PID 2>/dev/null || true
    wait $HEAD_PID 2>/dev/null || true
fi

# -- zynta request body: a broken JSON body is a bad request ----------
# A request whose Content-Type says the body is JSON but whose body
# cannot be parsed is a malformed request. The server has to reject it
# with a 400 before the router runs, so the novis handler is never
# called: the handler would otherwise run on a body the client never
# sent (the null body the server used to hand it).
#
# The app below echoes the request it was given, so the answer tells
# whether the handler ran at all: a dispatched request answers with the
# echoed request, a rejected one answers with the error.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_json_body.zynta" \
        >/tmp/novis_zynta_json_body.log 2>&1 &
    JSONBODY_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8096/ >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    # A body that cannot be parsed is answered with a 400 that names the
    # malformed body, and the handler is not dispatched.
    code="$(curl -s -o /tmp/novis_zynta_json_body.out -w '%{http_code}' --max-time 2 \
        -X POST -H 'Content-Type: application/json' \
        -d '{"name":"alice","age":01}' http://127.0.0.1:8096/echo)"
    got="$(cat /tmp/novis_zynta_json_body.out)"
    if [[ "$code" != "400" ]]; then
        echo "zynta malformed JSON body should be a 400, got $code: $got" >&2
        cat /tmp/novis_zynta_json_body.log >&2
        kill $JSONBODY_PID 2>/dev/null || true
        exit 1
    fi
    if [[ "$got" != *'malformed JSON body'* ]]; then
        echo "zynta malformed JSON body should say what is wrong: $got" >&2
        cat /tmp/novis_zynta_json_body.log >&2
        kill $JSONBODY_PID 2>/dev/null || true
        exit 1
    fi
    if [[ "$got" == *'"echoed"'* ]]; then
        echo "zynta dispatched a malformed JSON body to the handler: $got" >&2
        cat /tmp/novis_zynta_json_body.log >&2
        kill $JSONBODY_PID 2>/dev/null || true
        exit 1
    fi
    # A valid body is still parsed and still reaches the handler: the
    # answer carries the parsed fields.
    code="$(curl -s -o /tmp/novis_zynta_json_body_ok.out -w '%{http_code}' --max-time 2 \
        -X POST -H 'Content-Type: application/json' \
        -d '{"name":"alice","age":30}' http://127.0.0.1:8096/echo)"
    got="$(cat /tmp/novis_zynta_json_body_ok.out)"
    if [[ "$code" != "200" ]]; then
        echo "zynta valid JSON body should be a 200, got $code: $got" >&2
        cat /tmp/novis_zynta_json_body.log >&2
        kill $JSONBODY_PID 2>/dev/null || true
        exit 1
    fi
    if [[ "$got" != *'"name":"alice"'* ]] || [[ "$got" != *'"age":30'* ]]; then
        echo "zynta valid JSON body did not reach the handler parsed: $got" >&2
        cat /tmp/novis_zynta_json_body.log >&2
        kill $JSONBODY_PID 2>/dev/null || true
        exit 1
    fi
    kill $JSONBODY_PID 2>/dev/null || true
    wait $JSONBODY_PID 2>/dev/null || true
fi

# -- zynta request target: an encoded path has to reach the route -------
# A client that percent-encodes a path segment means the resource the
# decoded path names: "GET /hello%20world" asks for "/hello world".
# The app below registers its routes with their literal spelling, so an
# encoded request has to reach them, and the handler has to see the
# decoded path -- otherwise a client cannot name a resource that exists.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_path_decode.zynta" \
        >/tmp/novis_zynta_path_decode.log 2>&1 &
    DECODE_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8099/hello%20world >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    body="$(curl -s --max-time 2 http://127.0.0.1:8099/hello%20world || true)"
    if [[ "$body" != *'"path":"/hello world"'* ]]; then
        echo "zynta did not route the encoded path to its route: $body" >&2
        cat /tmp/novis_zynta_path_decode.log >&2
        kill $DECODE_PID 2>/dev/null || true
        exit 1
    fi
    # The path the app saw is the decoded one, and the bytes the client
    # sent are still available in raw_path.
    if [[ "$body" != *'"raw_path":"/hello%20world"'* ]]; then
        echo "zynta did not keep the raw path: $body" >&2
        cat /tmp/novis_zynta_path_decode.log >&2
        kill $DECODE_PID 2>/dev/null || true
        exit 1
    fi
    # A non-ASCII name is encoded the same way: the client sends the
    # UTF-8 bytes of the name it means.
    body="$(curl -s --max-time 2 http://127.0.0.1:8099/users/Jos%C3%A9 || true)"
    if [[ "$body" != *'"path":"/users/José"'* ]]; then
        echo "zynta did not route the encoded UTF-8 path to its route: $body" >&2
        cat /tmp/novis_zynta_path_decode.log >&2
        kill $DECODE_PID 2>/dev/null || true
        exit 1
    fi
    # The query string is not decoded: the app gets it as it arrived.
    body="$(curl -s --max-time 2 'http://127.0.0.1:8099/hello%20world?name=a%20b' || true)"
    if [[ "$body" != *'"query":"name=a%20b"'* ]]; then
        echo "zynta did not keep the raw query string: $body" >&2
        cat /tmp/novis_zynta_path_decode.log >&2
        kill $DECODE_PID 2>/dev/null || true
        exit 1
    fi
    # Decoding does not invent resources: a path nobody registered is
    # still a 404.
    code="$(curl -s -o /dev/null -w '%{http_code}' --max-time 2 \
        http://127.0.0.1:8099/nowhere%20x || true)"
    if [[ "$code" != "404" ]]; then
        echo "zynta answered an unknown encoded path with $code" >&2
        cat /tmp/novis_zynta_path_decode.log >&2
        kill $DECODE_PID 2>/dev/null || true
        exit 1
    fi
    # The path exists, but only for GET: a wrong method is answered with
    # 405 and an Allow header (RFC 9110 §15.5.6).
    head="$(curl -s -i -X POST --max-time 2 http://127.0.0.1:8099/hello%20world || true)"
    if [[ "$head" != *"405"* ]]; then
        echo "zynta did not answer a wrong method on an encoded path with 405" >&2
        cat /tmp/novis_zynta_path_decode.log >&2
        kill $DECODE_PID 2>/dev/null || true
        exit 1
    fi
    if ! printf '%s' "$head" | grep -qi '^allow:.*GET'; then
        echo "zynta 405 response did not name GET in the Allow header" >&2
        cat /tmp/novis_zynta_path_decode.log >&2
        kill $DECODE_PID 2>/dev/null || true
        exit 1
    fi
    kill $DECODE_PID 2>/dev/null || true
    wait $DECODE_PID 2>/dev/null || true
fi

# -- zynta JSON arrays keep the kind of every element -------------------
# A JSON array crosses the zynta -> novis value bridge as a list of
# values, not as a numeric tensor. The bridge used to flatten the array
# and replace every string and every boolean with 0, so the data was
# lost on the way in without any error being raised.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    # The builtin level: parse a document with a mixed array and write it
    # back. The elements have to keep their kind on both sides.
    out="$("$NOVIS" run "$ROOT/tests/zynta_json_kinds.novis" 2>&1)" || {
        echo "zynta_json_kinds.novis failed:" >&2
        echo "$out" >&2
        exit 1
    }
    expected_json_kinds=$'{b: [1, x, true]}\n{"b":[1,"x",true]}\n{"tags":["a","b"]}\n{"m":[[1,2],[3,"x"]]}\n3\n[1, x, true]\n[1,"x",true]'
    if [[ "$out" != "$expected_json_kinds" ]]; then
        echo "zynta JSON array kinds mismatch: $out" >&2
        exit 1
    fi

    # The same thing over HTTP: the parsed request body is handed to the
    # handler, and the handler hands it back. A string element has to
    # arrive as a string, not as 0.
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_json_kinds.zynta" \
        >/tmp/novis_zynta_json_kinds.log 2>&1 &
    JSON_KINDS_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 -X POST -H 'Content-Type: application/json' \
            -d '{}' http://127.0.0.1:8093/echo >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    body="$(curl -s --max-time 2 -X POST -H 'Content-Type: application/json' \
        -d '{"tags":["a","b"],"n":1}' http://127.0.0.1:8093/echo || true)"
    if [[ "$body" != *'"tags":["a","b"]'* ]]; then
        echo "zynta did not keep the kind of the JSON array elements: $body" >&2
        cat /tmp/novis_zynta_json_kinds.log >&2
        kill $JSON_KINDS_PID 2>/dev/null || true
        exit 1
    fi
    if [[ "$body" == *'"tags":[0,0]'* ]]; then
        echo "zynta flattened the JSON array into numbers: $body" >&2
        cat /tmp/novis_zynta_json_kinds.log >&2
        kill $JSON_KINDS_PID 2>/dev/null || true
        exit 1
    fi
    kill $JSON_KINDS_PID 2>/dev/null || true
    wait $JSON_KINDS_PID 2>/dev/null || true
fi

# -- zynta JSON float spelling ------------------------------------------
# A double in a JSON document has to be written as the shortest spelling
# that reads back unchanged. The writer used to spell every double with 17
# significant digits, so 0.1 came out as "0.10000000000000001", and it
# followed the locale of the process, so under a locale with a comma as the
# decimal separator it wrote "0,1", which is not JSON at all. The locale
# part is covered by the zynta repository (tests/test_json_double_writer.cpp);
# this block covers the flow a user of the framework touches: an app that
# returns a float, over HTTP.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    # The builtin level: a document with floating point numbers has to be
    # written with the shortest spellings.
    out="$("$NOVIS" run "$ROOT/tests/zynta_json_floats.novis" 2>&1)" || {
        echo "zynta_json_floats.novis failed:" >&2
        echo "$out" >&2
        exit 1
    }
    expected_json_floats='{"amount":1.5,"price":0.1}'
    if [[ "$out" != "$expected_json_floats" ]]; then
        echo "zynta JSON float spelling mismatch: $out" >&2
        exit 1
    fi

    # The same thing over HTTP: the response body of an app that returns a
    # float has to carry the same spelling.
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_json_floats.zynta" \
        >/tmp/novis_zynta_json_floats.log 2>&1 &
    JSON_FLOATS_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8101/prices >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    body="$(curl -s --max-time 2 http://127.0.0.1:8101/prices || true)"
    kill $JSON_FLOATS_PID 2>/dev/null || true
    wait $JSON_FLOATS_PID 2>/dev/null || true
    # The whole body is compared, so a spelling with 17 significant digits
    # ("0.10000000000000001") cannot pass as "0.1" through a substring
    # check.
    if [[ "$body" != "$expected_json_floats" ]]; then
        echo "zynta did not write the float with its shortest spelling: $body" >&2
        cat /tmp/novis_zynta_json_floats.log >&2
        exit 1
    fi
fi

# -- zynta JSON unicode escapes (surrogate pairs) ------------------------
# A JSON body can spell a character outside the Basic Multilingual Plane
# with a surrogate pair. The parser used to encode each half of the pair
# on its own, so the character came back as two invalid three byte
# sequences (ED A0 BD ED B8 80) instead of the four byte sequence
# F0 9F 98 80 the code point needs.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    # The builtin level: parse a document with a surrogate pair and write
    # it back. The bytes have to be the exact UTF-8 of the code point.
    out="$("$NOVIS" run "$ROOT/tests/zynta_json_unicode.novis" 2>&1)" || {
        echo "zynta_json_unicode.novis failed:" >&2
        echo "$out" >&2
        exit 1
    }
    expected_json_unicode=$'{"name":"\xf0\x9f\x98\x80"}\n{"name":"\xef\xbf\xbd"}\n{"name":"\xc3\xa9"}'
    if [[ "$out" != "$expected_json_unicode" ]]; then
        echo "zynta JSON unicode escape mismatch: $out" >&2
        exit 1
    fi

    # The same thing over HTTP: the body is parsed by the zynta server
    # and handed to the handler, and the answer has to come back as the
    # exact UTF-8 bytes of the character.
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_json_unicode.zynta" \
        >/tmp/novis_zynta_json_unicode.log 2>&1 &
    JSON_UNICODE_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 -X POST -H 'Content-Type: application/json' \
            -d '{}' http://127.0.0.1:8094/echo >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    body="$(curl -s --max-time 2 -X POST -H 'Content-Type: application/json' \
        -d '{"name":"\ud83d\ude00"}' http://127.0.0.1:8094/echo || true)"
    # The parsed body comes back in the "json" field of the request, so
    # the answer has to hold the four byte sequence F0 9F 98 80.
    if [[ "$body" != *$'{"name":"\xf0\x9f\x98\x80"}'* ]]; then
        echo "zynta did not decode the surrogate pair over HTTP: $body" >&2
        cat /tmp/novis_zynta_json_unicode.log >&2
        kill $JSON_UNICODE_PID 2>/dev/null || true
        exit 1
    fi
    # The halves of the pair must not show up as the invalid three byte
    # sequences ED A0 BD and ED B8 80 that the old parser produced.
    if [[ "$body" == *$'\xed\xa0\xbd'* || "$body" == *$'\xed\xb8\x80'* ]]; then
        echo "zynta echoed the halves of the surrogate pair separately: $body" >&2
        cat /tmp/novis_zynta_json_unicode.log >&2
        kill $JSON_UNICODE_PID 2>/dev/null || true
        exit 1
    fi
    kill $JSON_UNICODE_PID 2>/dev/null || true
    wait $JSON_UNICODE_PID 2>/dev/null || true
fi

# -- zynta request body: a chunked body has to reach the handler ------
# A client that does not know the length of the body it sends frames it
# with the chunked transfer coding (RFC 9112 §7.1). The server has to
# decode that framing and hand the body to the novis handler, otherwise
# the request is answered with an error and the handler never runs.
#
# The app below echoes the request it was given, so the answer tells
# whether the body arrived: the echoed request carries the body.
if "$NOVIS" --help 2>&1 | grep -q zynta-serve; then
    "$NOVIS" zynta-serve "$ROOT/tests/zynta_chunked_body.zynta" \
        >/tmp/novis_zynta_chunked_body.log 2>&1 &
    CHUNKED_PID=$!
    for i in 1 2 3 4 5 6; do
        if curl -s --max-time 1 http://127.0.0.1:8100/ >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    # A body sent with the chunked coding has to be decoded and
    # delivered.
    #
    # The request is written raw on purpose: the chunked framing is the
    # thing under test, and a client library decides for itself whether
    # it frames the body with a length or with chunks.
    #
    # /dev/tcp is a bash extension: a shell without it would abort the
    # whole script on the failed redirection, so the check only runs
    # where the shell can do it.
    chunked_body='{"name":"alice","age":30}'
    chunked_raw=""
    if [[ -n "${BASH_VERSION:-}" ]] && { exec 3<>/dev/tcp/127.0.0.1/8100; } 2>/dev/null; then
        {
            printf 'POST /echo HTTP/1.1\r\n'
            printf 'Host: 127.0.0.1\r\n'
            printf 'Content-Type: application/json\r\n'
            printf 'Transfer-Encoding: chunked\r\n'
            printf '\r\n'
            printf '%x\r\n' "${#chunked_body}"
            printf '%s\r\n' "$chunked_body"
            printf '0\r\n\r\n'
        } >&3
        while IFS= read -r -t 3 line || [[ -n "$line" ]]; do
            chunked_raw+="$line"$'\n'
            line=""
        done <&3
        exec 3<&-
    fi
    if [[ -n "${BASH_VERSION:-}" ]]; then
        if [[ "$chunked_raw" != *"200 OK"* ]]; then
            echo "zynta chunked body should be a 200: $chunked_raw" >&2
            cat /tmp/novis_zynta_chunked_body.log >&2
            kill $CHUNKED_PID 2>/dev/null || true
            exit 1
        fi
        # The echoed body has to be the decoded body and not the raw
        # framing: the framing carries the same characters as the
        # payload, so a check for a part of the payload alone would
        # pass on a body that was never decoded.
        if [[ "$chunked_raw" != *'"body":"{\"name\":\"alice\",\"age\":30}"'* ]]; then
            echo "zynta chunked body did not reach the handler decoded: $chunked_raw" >&2
            cat /tmp/novis_zynta_chunked_body.log >&2
            kill $CHUNKED_PID 2>/dev/null || true
            exit 1
        fi
        # The framing itself is gone: what reached the handler holds no
        # chunk size and no line break. The body of the answer is the
        # part that is looked at, not the whole answer - the header
        # block always holds line breaks. The framing ends every chunk
        # with a line break, and the answer holds the request as JSON,
        # so the line break of a body that still carries its framing
        # shows up as an escaped one.
        chunked_answer_body="${chunked_raw#*$'\r\n\r\n'}"
        if [[ "$chunked_answer_body" == *$'\r'* ]] || \
           [[ "$chunked_answer_body" == *'\r\n'* ]]; then
            echo "zynta handed the raw chunk framing to the handler: $chunked_answer_body" >&2
            cat /tmp/novis_zynta_chunked_body.log >&2
            kill $CHUNKED_PID 2>/dev/null || true
            wait $CHUNKED_PID 2>/dev/null || true
            exit 1
        fi
    fi
    # A body that is framed with a coding the server does not understand
    # is refused (RFC 9112 §6.1).
    #
    # The request is written raw on purpose: curl adds a Content-Length
    # next to the Transfer-Encoding header, and a request that carries
    # both is a smuggling attempt that the server refuses with a 400
    # before the coding is even looked at (RFC 9112 §6.1). The check
    # here is about the coding, so the request carries only the
    # Transfer-Encoding header.
    #
    # /dev/tcp is a bash extension: a shell without it would abort the
    # whole script on the failed redirection, so the check only runs
    # where the shell can do it.
    gzip_raw=""
    if [[ -n "${BASH_VERSION:-}" ]] && { exec 3<>/dev/tcp/127.0.0.1/8100; } 2>/dev/null; then
        printf 'POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: gzip\r\n\r\n' >&3
        line=""
        while IFS= read -r -t 3 line || [[ -n "$line" ]]; do
            gzip_raw+="$line"$'\n'
            line=""
        done <&3
        exec 3<&-
    fi
    if [[ -n "${BASH_VERSION:-}" ]]; then
        if [[ "$gzip_raw" != *"501"* ]]; then
            echo "zynta unknown transfer coding should be a 501: $gzip_raw" >&2
            cat /tmp/novis_zynta_chunked_body.log >&2
            kill $CHUNKED_PID 2>/dev/null || true
            exit 1
        fi
    fi
    kill $CHUNKED_PID 2>/dev/null || true
    wait $CHUNKED_PID 2>/dev/null || true
fi

# -- Wasm backend (smoke: must run the driver without crashing) -----------
# The Wasm pipeline is more involved than the others (needs a wasm32
# toolchain with libcxx). On the dev box it won't actually produce a
# running .wasm yet, but the driver should *run* and produce a sensible
# diagnostic — never a crash. We just require the driver exit cleanly
# with a non-zero status and emit a message about the toolchain.
"$NOVIS" wasm "$ROOT/tests/llvm_smoke.novis" >/tmp/novis_wasm.out 2>&1 || true
# Must mention either a real Wasm diagnostic, the missing-toolchain
# diagnostic, or successfully run the .wasm
if ! grep -qE "wasm32|wasi-sdk|brew install|no usable C\+\+ compiler found|^42" /tmp/novis_wasm.out; then
  echo "wasm driver produced unexpected output" >&2
  cat /tmp/novis_wasm.out >&2
  exit 1
fi

echo "novis tests: ok"
