#pragma once

// =============================================================================
// Novis toolchain discovery - locate the C++ compilers the backends need.
// =============================================================================
// The native, LLVM and Wasm backends all lower Novis to C++ and then invoke a
// C++ driver to build it. That driver used to be hardcoded as the literal
// string "clang++", which made the compiler unusable on any host where clang
// is not installed under exactly that name:
//
//     error: native compile failed:
//     sh: 1: clang++: not found
//
// That is a common situation, not an exotic one:
//   * Debian/Ubuntu CI images ship clang under a versioned name
//     (clang++-18) or under /usr/lib/llvm-<v>/bin/.
//   * Fedora/RHEL install into /usr/lib/llvm-<v>/bin/.
//   * Homebrew installs into /opt/homebrew/opt/llvm/bin/.
//   * Containers and minimal images frequently ship g++ only.
//
// This header centralises the lookup so every backend behaves the same way,
// and so the failure message tells the user what was probed and how to
// override the choice.
//
// Two kinds of compiler are needed:
//
//   * A plain C++17 compiler for the native backend. Any driver will do -
//     g++ builds the generated code just as well as clang++.
//   * An LLVM-capable driver for the LLVM and Wasm backends. Those need
//     clang specifically: -emit-llvm and --target=wasm32-unknown-unknown are
//     clang flags that GCC does not understand.
//
// Environment overrides (authoritative - never silently replaced):
//
//   NOVIS_CLANG   Explicit LLVM-capable driver for the llvm/wasm backends.
//   NOVIS_CXX     Explicit C++ driver for the native backend.
//
// When an override is set it is the only candidate: if it is not usable the
// command fails with a diagnostic naming the variable, rather than quietly
// using a different compiler than the one the user asked for.
//
// The Wasm backend additionally prefers a Homebrew LLVM install, because
// Apple's system clang does not ship the wasm32 target.
//
// When nothing usable is found the backends print an actionable diagnostic
// and exit with kToolchainMissing, which is deliberately distinct from the
// compiler's own exit codes so scripts can tell "your program did not
// compile" apart from "this machine has no toolchain".

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

namespace novis_toolchain {

// Exit code returned by the backends when the host has no usable compiler.
// It is deliberately distinct from the compiler's own exit codes so scripts
// can tell "your program did not compile" apart from "this machine has no
// toolchain".
constexpr int kToolchainMissing = 8;

// ---------------------------------------------------------------------------
// Process status helpers
// ---------------------------------------------------------------------------

// Convert a wait status (as returned by pclose()/system()) into the exit
// code a shell would observe.
//
// This matters: pclose() returns the raw wait status, not the exit code.
// For a child that exited with 127 the status is 127 << 8 == 32512, and
// returning that from main() hands 32512 to the shell, which keeps only the
// low 8 bits - 0. A failed build would therefore look like a successful one
// to every script and CI job watching it.
inline int exit_code_from_wait_status(int status) {
    if (status == -1) return 1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

inline std::string rstrip_newlines(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// Quote a path so it can be embedded in a shell command line.
inline std::string shell_quote(const std::string& path) {
    std::string out = "'";
    for (char c : path) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

// Resolve a program name to a path using the shell's PATH lookup.
// Returns "" when the program cannot be found or is not executable.
inline std::string which(const std::string& name) {
    if (name.empty()) return "";
    if (name.find('/') != std::string::npos) {
        // An explicit path: it is used as-is when executable.
        return (::access(name.c_str(), X_OK) == 0) ? name : "";
    }
    // The name comes from the environment (NOVIS_CXX / NOVIS_CLANG / CXX),
    // so it must be quoted: an unquoted name containing shell metacharacters
    // would be executed by the shell rather than looked up.
    FILE* p = popen(("command -v " + shell_quote(name) + " 2>/dev/null").c_str(), "r");
    if (!p) return "";
    char buf[4096];
    std::string out;
    while (std::fgets(buf, sizeof(buf), p)) out += buf;
    int rc = pclose(p);
    if (rc != 0) return "";
    out = rstrip_newlines(out);
    return out;
}

// Expand a glob through the shell and return the matching paths.
inline std::vector<std::string> glob_paths(const std::string& pattern) {
    std::vector<std::string> out;
    FILE* p = popen(("ls -1 " + pattern + " 2>/dev/null").c_str(), "r");
    if (!p) return out;
    char buf[4096];
    std::string line;
    while (std::fgets(buf, sizeof(buf), p)) {
        line = rstrip_newlines(buf);
        if (!line.empty()) out.push_back(line);
    }
    pclose(p);
    return out;
}

// A driver is usable for the LLVM backends when its name says clang: GCC's
// g++ has no -emit-llvm and would fail with a confusing "unknown argument"
// error instead of "you need clang".
inline bool looks_like_clang(const std::string& path) {
    return path.find("clang") != std::string::npos;
}

// Extract a trailing version number, e.g. "llvm@22" -> 22, "llvm-18" -> 18.
// Used to order multiple installed LLVM versions newest-first.
inline int version_suffix(const std::string& s) {
    size_t at = s.find_last_of('@');
    if (at == std::string::npos) at = s.find_last_of('-');
    if (at == std::string::npos) return 0;
    int v = 0;
    bool any = false;
    for (size_t i = at + 1; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) break;
        v = v * 10 + (s[i] - '0');
        any = true;
    }
    return any ? v : 0;
}

// Sort paths newest-version-first. Paths without a version keep their
// relative order at the end.
inline void sort_newest_first(std::vector<std::string>& paths) {
    std::stable_sort(paths.begin(), paths.end(),
                     [](const std::string& a, const std::string& b) {
                         return version_suffix(a) > version_suffix(b);
                     });
}

// ---------------------------------------------------------------------------
// Candidate lists
// ---------------------------------------------------------------------------

// The Homebrew LLVM prefixes, newest first.
inline std::vector<std::string> homebrew_llvm_paths() {
    std::vector<std::string> out;
    for (const char* pattern : {"/opt/homebrew/opt/llvm*/bin/clang++",
                                "/usr/local/opt/llvm*/bin/clang++"}) {
        for (const std::string& p : glob_paths(pattern)) out.push_back(p);
    }
    sort_newest_first(out);
    return out;
}

// The distro LLVM prefixes, newest first.
inline std::vector<std::string> distro_llvm_paths() {
    std::vector<std::string> out;
    for (const std::string& p : glob_paths("/usr/lib/llvm-*/bin/clang++")) {
        out.push_back(p);
    }
    sort_newest_first(out);
    return out;
}

// Versioned clang names commonly present on Debian/Ubuntu, newest first.
inline std::vector<std::string> versioned_clang_names() {
    std::vector<std::string> out;
    for (int v = 21; v >= 12; --v) {
        out.push_back("clang++-" + std::to_string(v));
    }
    return out;
}

// Candidates for an LLVM-capable driver.
//
// prefer_homebrew is used by the Wasm backend, which needs a clang that
// ships the wasm32 target; Apple's system clang does not.
inline std::vector<std::string> llvm_candidates(bool prefer_homebrew) {
    std::vector<std::string> cands;

    if (prefer_homebrew) {
        for (const std::string& p : homebrew_llvm_paths()) cands.push_back(p);
    }

    cands.push_back("clang++");
    cands.push_back("clang");
    for (const std::string& p : versioned_clang_names()) cands.push_back(p);
    for (const std::string& p : distro_llvm_paths()) cands.push_back(p);

    // A user who built Novis with a specific clang may want the same one
    // for the LLVM backends.
    const char* cxx = std::getenv("CXX");
    if (cxx && *cxx && looks_like_clang(cxx)) cands.push_back(cxx);

    return cands;
}

// Candidates for a plain C++17 compiler (native backend).
//
// $CXX comes first so that a user who explicitly built Novis with a
// particular driver gets that same driver for the programs Novis compiles.
inline std::vector<std::string> cxx_candidates() {
    std::vector<std::string> cands;
    const char* cxx = std::getenv("CXX");
    if (cxx && *cxx) cands.push_back(cxx);
    cands.push_back("clang++");
    cands.push_back("g++");
    cands.push_back("c++");
    cands.push_back("clang");
    return cands;
}

// ---------------------------------------------------------------------------
// Resolution
// ---------------------------------------------------------------------------

// Resolve one candidate to an absolute path, or "" when unusable.
inline std::string resolve_candidate(const std::string& candidate) {
    if (candidate.empty()) return "";
    if (candidate.find('/') != std::string::npos) {
        return (::access(candidate.c_str(), X_OK) == 0) ? candidate : "";
    }
    return which(candidate);
}

// Find an LLVM-capable compiler, or "" when the host has none.
//
// prefer_homebrew is used by the Wasm backend, which needs a clang that
// ships the wasm32 target.
inline std::string find_llvm_compiler(bool prefer_homebrew = false) {
    const char* override_env = std::getenv("NOVIS_CLANG");
    if (override_env && *override_env) {
        // Authoritative: use it or fail, never silently substitute.
        return resolve_candidate(override_env);
    }
    for (const std::string& cand : llvm_candidates(prefer_homebrew)) {
        std::string path = resolve_candidate(cand);
        if (!path.empty()) return path;
    }
    return "";
}

// Find a C++17 compiler for the native backend, or "" when the host has none.
inline std::string find_cxx_compiler() {
    const char* override_env = std::getenv("NOVIS_CXX");
    if (override_env && *override_env) {
        // Authoritative: use it or fail, never silently substitute.
        return resolve_candidate(override_env);
    }
    for (const std::string& cand : cxx_candidates()) {
        std::string path = resolve_candidate(cand);
        if (!path.empty()) return path;
    }
    return "";
}

// True when the caller explicitly pinned a compiler through the given
// environment variable.
inline bool has_explicit_override(const char* var) {
    const char* v = std::getenv(var);
    return v && *v;
}

// The actionable diagnostic shown when no compiler is available.
//
// backend is the backend name ("native", "llvm", "wasm") and override the
// environment variable that pins the compiler for that backend.
inline std::string missing_toolchain_message(const std::string& backend,
                                             const std::string& override) {
    std::string msg;
    msg += "error: no usable C++ compiler found for the " + backend + " backend\n";

    if (has_explicit_override(override.c_str())) {
        const char* v = std::getenv(override.c_str());
        msg += "  " + override + "='" + std::string(v ? v : "") +
               "' is not an executable compiler driver\n";
        msg += "  it is authoritative: Novis will not substitute a different compiler\n";
    } else {
        msg += "  probed: $CXX, clang++, clang, clang++-<version>, "
               "/usr/lib/llvm-*/bin/clang++\n";
        msg += "  install one, e.g.:\n";
        msg += "    apt-get install clang      # Debian/Ubuntu\n";
        msg += "    dnf install clang          # Fedora/RHEL\n";
        msg += "    brew install llvm          # macOS\n";
        msg += "  or point Novis at an existing compiler:\n";
        msg += "    " + override + "=/path/to/clang++ novis " + backend +
               " <file.novis>\n";
    }
    return msg;
}

// ---------------------------------------------------------------------------
// Raised when the host has no usable compiler for a backend.
// ---------------------------------------------------------------------------
// The backends throw this instead of a generic std::runtime_error so that the
// driver can exit with kToolchainMissing and print the actionable diagnostic
// without a source-annotated error frame.
class ToolchainMissing : public std::runtime_error {
public:
    explicit ToolchainMissing(const std::string& what) : std::runtime_error(what) {}
};

// ---------------------------------------------------------------------------
// Raised when the compiler was found and ran, but the compilation failed.
// ---------------------------------------------------------------------------
// The compiler's own exit code is carried along so the driver can propagate
// it verbatim. A generic std::runtime_error would lose it, and the driver
// would have to invent one - which is how a failing build ended up looking
// like any other error to the caller. The code is kept separate from
// kToolchainMissing (8): "there is no compiler" and "the compiler said no"
// are different situations and callers can tell them apart.
class CompileFailed : public std::runtime_error {
public:
    CompileFailed(const std::string& what, int exit_code)
        : std::runtime_error(what), exit_code_(exit_code) {}

    // The exit code the compiler itself reported.
    int exit_code() const { return exit_code_; }

private:
    int exit_code_;
};

// ---------------------------------------------------------------------------
// Source directory resolution
// ---------------------------------------------------------------------------

// The generated C++ includes "evaluator.h" and "nv_runtime.h", both of which
// live in the Novis source directory. The backends used to pass a literal
// "-Isrc", which only resolves when the compiler is invoked from the
// repository root:
//
//     $ cd /tmp && novis build hello.novis
//     fatal error: 'evaluator.h' file not found
//
// The include directory is therefore resolved to an absolute path at
// runtime, probing in this order:
//
//   1. $NOVIS_SRC_DIR              - explicit override.
//   2. The compile-time NOVIS_SRC_DIR - baked in by the Makefile, so a
//      binary built from a source tree keeps working from any directory.
//   3. <dir of the executable>/../src and <dir of the executable>/src
//      - covers installed layouts that ship the headers next to the
//      binary.
//   4. ./src                       - the historical behaviour, kept as a
//      last resort.
//
// Returns "" when no directory contains nv_runtime.h.

// The absolute path of the running executable, when known.
inline std::string& executable_path_ref() {
    static std::string path;
    return path;
}

// Record argv[0] so the include directory can be located relative to the
// binary. Called once from main().
inline void set_executable_path(const std::string& argv0) {
    if (argv0.empty()) return;
    if (argv0.find('/') != std::string::npos) {
        executable_path_ref() = argv0;
        return;
    }
    // A bare name: resolve it through PATH.
    std::string resolved = which(argv0);
    executable_path_ref() = resolved.empty() ? argv0 : resolved;
}

// The directory containing the given path.
inline std::string dirname_of(const std::string& path) {
    size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

// True when dir looks like a Novis source directory.
inline bool is_novis_src_dir(const std::string& dir) {
    if (dir.empty()) return false;
    return ::access((dir + "/nv_runtime.h").c_str(), R_OK) == 0;
}

// Resolve the directory holding the Novis runtime headers, or "" if none.
inline std::string resolve_include_dir() {
    const char* env = std::getenv("NOVIS_SRC_DIR");
    if (env && *env && is_novis_src_dir(env)) return env;

#ifdef NOVIS_SRC_DIR
    if (is_novis_src_dir(NOVIS_SRC_DIR)) return NOVIS_SRC_DIR;
#endif

    const std::string& exe = executable_path_ref();
    if (!exe.empty()) {
        std::string base = dirname_of(exe);
        if (is_novis_src_dir(base + "/../src")) return base + "/../src";
        if (is_novis_src_dir(base + "/src")) return base + "/src";
        if (is_novis_src_dir(base + "/../share/novis/src")) {
            return base + "/../share/novis/src";
        }
    }

    if (is_novis_src_dir("src")) return "src";

    return "";
}

// The diagnostic shown when the runtime headers cannot be located.
inline std::string missing_include_dir_message() {
    std::string msg;
    msg += "error: cannot locate the Novis runtime headers (nv_runtime.h)\n";
    msg += "  probed: $NOVIS_SRC_DIR, the compile-time source directory, "
           "<exe dir>/../src, ./src\n";
    msg += "  set NOVIS_SRC_DIR to the directory that contains nv_runtime.h:\n";
    msg += "    NOVIS_SRC_DIR=/path/to/novis/src novis build <file.novis>\n";
    return msg;
}

// ---------------------------------------------------------------------------
// Requirements
// ---------------------------------------------------------------------------

// Return a usable C++ compiler for the native backend, or throw
// ToolchainMissing with an actionable diagnostic.
inline std::string require_cxx_compiler() {
    std::string cxx = find_cxx_compiler();
    if (!cxx.empty()) return cxx;
    throw ToolchainMissing(missing_toolchain_message("native", "NOVIS_CXX"));
}

// Return a usable LLVM-capable compiler, or throw ToolchainMissing with an
// actionable diagnostic.
inline std::string require_llvm_compiler(const std::string& backend,
                                         bool prefer_homebrew = false) {
    std::string clang = find_llvm_compiler(prefer_homebrew);
    if (!clang.empty()) return clang;
    throw ToolchainMissing(missing_toolchain_message(backend, "NOVIS_CLANG"));
}

// Return the include directory for the runtime headers, or throw
// ToolchainMissing.
inline std::string require_include_dir() {
    std::string dir = resolve_include_dir();
    if (!dir.empty()) return dir;
    throw ToolchainMissing(missing_include_dir_message());
}

// Quote a path for use as a command-line argument.
inline std::string quote_arg(const std::string& value) {
    return shell_quote(value);
}

}  // namespace novis_toolchain
