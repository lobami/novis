#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ast.h"

#include <future>
#include <thread>

// Optional zynta integration. The zynta runtime (sibling project) is only
// linked in when NOVIS_HAS_ZYNTA is defined (set by the Makefile when the
// ../zynta project is present). When defined, the evaluator exposes five
// additional builtins: zynta_app_new, zynta_route, zynta_run,
// zynta_json_parse, zynta_json_stringify. The implementations live in
// src/zynta_runtime.h.
//
// We don't #include zynta_runtime.h here because it would create a
// circular include (zynta_runtime.h needs Value from this file, and
// zynta_runtime.h's shims are linked separately by the Makefile). The
// shim functions are declared forward in this file as plain externs.
#ifdef NOVIS_HAS_ZYNTA
#define NOVIS_ZYNTA_ENABLED 1
// Forward declarations for the C-linkage shims. Their definitions
// live in src/zynta_runtime.cpp and ../zynta/src/zynta_db.cpp.
// Note: the from_zynta/to_zynta helpers in zynta_runtime.h are
// included at the END of this file (after the using Value = ... and
// class Evaluator definitions are complete) so they can reference
// the novis types directly.
extern "C" {
int zynta_app_new_impl();
int zynta_route_impl(int app, const std::string& method,
                     const std::string& path, const std::string& fn);
int zynta_run_impl(int app, const std::string& host, int port);
void* zynta_json_parse_impl(const std::string& s);
std::string zynta_json_stringify_impl(const void* v);
void* zynta_db_connect_impl(const char* url);
void* zynta_db_query_impl(void* handle, const char* sql);
int64_t zynta_db_exec_impl(void* handle, const char* sql);
void zynta_db_close_impl(void* handle);
int64_t zynta_db_error_impl(void* handle, char* buf, int64_t cap);
}
// Forward declaration is at the bottom of this file (after the
// using Value = ... alias is established) so the helper signature
// can mention Value.
#endif

// =============================================================================
// Novis Tree-walking Evaluator
// =============================================================================
// This is intentionally still a compact interpreter, but the runtime model is
// already shaped around Novis's target domains:
//   * Decimal / Money for banking-grade exact arithmetic.
//   * Tensor for AI/statistical workloads.
//   * Builtins for statistics and lightweight model-style scoring.
//
// Comments marked "// [LLVM-IR-INJECTION-POINT]" mark spots where LLVM IR or a
// future Wasm-first backend would be emitted by a codegen pass.

struct Decimal {
    static constexpr int64_t SCALE_FACTOR = 1000000; // 6 fixed decimal places
    int64_t units = 0;

    Decimal() = default;
    explicit Decimal(int64_t scaled_units) : units(scaled_units) {}
};

inline bool operator==(const Decimal& a, const Decimal& b) {
    return a.units == b.units;
}

struct Money {
    Decimal amount;
    std::string currency = "MXN";
};

inline bool operator==(const Money& a, const Money& b) {
    return a.currency == b.currency && a.amount == b.amount;
}

struct Tensor {
    std::vector<double> data;
    std::vector<std::size_t> shape;
};

inline bool operator==(const Tensor& a, const Tensor& b) {
    return a.shape == b.shape && a.data == b.data;
}

// Dict is a Pydantic-style map used for JSON, struct instances, and zynta's
// request/response bodies. We hold `std::shared_ptr<void>` for the value
// type instead of `std::shared_ptr<Value>` because the Value variant (a few
// lines below) contains std::shared_ptr<Dict> — making Dict's value type
// `shared_ptr<Value>` would force the variant to recursively name itself
// through Dict, which std::variant cannot do.
//
// Type-erased writes always come from a real `std::shared_ptr<Value>`; the
// runtime downcasts back to `shared_ptr<Value>` whenever it reads an entry.
// The cast is safe because the runtime never inserts anything else.
struct Dict {
    std::map<std::string, std::shared_ptr<void>> entries;
    bool operator==(const Dict& o) const { return entries == o.entries; }
};
using DictPtr = std::shared_ptr<Dict>;

// List is the runtime representation of Novis's `list` type: an ordered
// sequence of values of any kind. A Tensor only holds numbers, so the
// rows returned by zynta_db_query (one dict per row) need a container of
// their own. Like Dict, the items are type-erased shared_ptr<void> values
// that are always real shared_ptr<Value> in practice; the runtime
// downcasts them back when it reads an item.
struct List {
    std::vector<std::shared_ptr<void>> items;
    bool operator==(const List& o) const { return items == o.items; }
};
using ListPtr = std::shared_ptr<List>;

class Environment;

struct UserFunction {
    FunctionDeclStmt* decl = nullptr;
    std::shared_ptr<Environment> closure;
};

// InterpreterTask is the value a `spawn` expression produces. It's a
// type-erased handle: the underlying state is a std::shared_ptr<void>
// and the awaiter is a std::function that knows how to pull a Value out
// of that handle. Defined below after `Value` exists.
class InterpreterTask;

using Value = std::variant<int64_t, double, std::string, bool, Decimal, Money, Tensor, DictPtr, ListPtr, std::shared_ptr<UserFunction>, std::shared_ptr<InterpreterTask>>;

// The full InterpreterTask definition. Kept out of the variant's body so the
// variant can hold shared_ptr<InterpreterTask> (forward-declarable) without
// dragging <functional>/<memory> at the variant's point of definition.
class InterpreterTask {
public:
    using Holder = std::shared_ptr<void>;
    using Awaiter = std::function<Value(Holder)>;

    InterpreterTask(Holder state, Awaiter awaiter)
        : state_(std::move(state)), awaiter_(std::move(awaiter)) {}

    Value await() { return awaiter_(state_); }
    bool is_ready() const { return state_ != nullptr; }

private:
    Holder state_;
    Awaiter awaiter_;
};

// Native backend helpers (used by generated C++ in src/native.h). These are
// safe to call from compiled Novis code: they only depend on the Value/Decimal/
// Money/Tensor types defined in this header.
namespace nv_ctors {
    inline Value make_int(int64_t v) { return Value{v}; }
    inline Value make_double(double v) { return Value{v}; }
    inline Value make_string(std::string s) { return Value{std::move(s)}; }
    inline Value make_bool(bool b) { return Value{b}; }
    inline Value make_decimal(Decimal d) { return Value{std::move(d)}; }
    inline Value make_money(Money m) { return Value{std::move(m)}; }
    inline Value make_tensor(Tensor t) { return Value{std::move(t)}; }
    inline Value make_from(int64_t v) { return Value{v}; }
    inline Value make_from(double v) { return Value{v}; }
    inline Value make_from(std::string s) { return Value{std::move(s)}; }
    inline Value make_from(bool b) { return Value{b}; }
    inline Value make_from(Decimal d) { return Value{std::move(d)}; }
    inline Value make_from(Money m) { return Value{std::move(m)}; }
    inline Value make_from(Tensor t) { return Value{std::move(t)}; }
    template <typename T>
    inline Value make_from(T v) { return Value{std::move(v)}; }
    inline Value make_fn(void* /*fnptr*/) { return Value{static_cast<int64_t>(0)}; }
}

namespace nv_ctors {
    template <typename T> inline Value make(T v) { return make_from(std::move(v)); }
}


// -----------------------------------------------------------------------------
// Environment: chained lexical scopes (parent pointer).
// -----------------------------------------------------------------------------
class Environment {
public:
    explicit Environment(std::shared_ptr<Environment> parent = nullptr)
        : parent_(std::move(parent)) {}

    void define(const std::string& name, Value v) {
        values_[name] = std::move(v);
    }

    Value& get(const std::string& name) {
        auto it = values_.find(name);
        if (it != values_.end()) return it->second;
        if (parent_) return parent_->get(name);
        throw std::runtime_error("Undefined variable '" + name + "'");
    }

    bool isDefined(const std::string& name) const {
        if (values_.count(name) > 0) return true;
        return parent_ ? parent_->isDefined(name) : false;
    }

    void assign(const std::string& name, Value v) {
        auto it = values_.find(name);
        if (it != values_.end()) {
            it->second = std::move(v);
            return;
        }
        if (parent_) {
            parent_->assign(name, std::move(v));
            return;
        }
        throw std::runtime_error("Undefined variable '" + name + "'");
    }

    std::shared_ptr<Environment> parent() const { return parent_; }

private:
    std::shared_ptr<Environment> parent_;
    std::map<std::string, Value> values_;
};

// -----------------------------------------------------------------------------
// ReturnSignal: internal control-flow exception for `return` statements.
// -----------------------------------------------------------------------------
struct ReturnSignal {
    Value value;
};

// -----------------------------------------------------------------------------
// Visitor implementation: actually evaluates the AST.
// -----------------------------------------------------------------------------
class Evaluator : public ExprVisitor, public StmtVisitor {
public:
    Evaluator() : globals_(std::make_shared<Environment>()),
                  current_(globals_) {
        // Builtins are recorded as sentinel string values so visitCallExpr can
        // dispatch by name without needing std::function inside Value.
        define_builtin("print");
        define_builtin("len");

        // Banking / COBOL-replacement primitives.
        define_builtin("decimal");
        define_builtin("money");
        define_builtin("currency");
        define_builtin("round_bankers");
        define_builtin("is_balanced");

        // Statistics / AI primitives.
        define_builtin("tensor");
        define_builtin("Tensor");
        define_builtin("shape");
        define_builtin("sum");
        define_builtin("mean");
        define_builtin("variance");
        define_builtin("stddev");
        define_builtin("min");
        define_builtin("max");
        define_builtin("dot");
        define_builtin("relu");
        define_builtin("sigmoid");
        define_builtin("softmax");
        define_builtin("argmax");
        define_builtin("risk_score");

        // Minimal stdlib-backed host functions.
        define_builtin("sqrt");
        define_builtin("pow");
        define_builtin("read_text");
        define_builtin("write_text");
#ifdef NOVIS_HAS_ZYNTA
        // NOVIS-0011: zynta integration builtins. These names must be
        // registered as sentinels so visitCallExpr's dispatch table
        // (the if-ladder that matches "__builtin___zynta_*__") can
        // route user calls like zynta_app_new() / zynta_db_query(...)
        // to the call_zynta_* methods below. Without these registrations,
        // every zynta call lands in the catch-all
        // "Call to non-function or undefined function" branch.
        //
        // We can't use define_builtin() here because it produces
        // "__builtin_<name>__" (two underscores around the name),
        // while the dispatch table above matches "__builtin___<name>__"
        // (three underscores — see the __spawn entry right below).
        // We follow the __spawn convention: register the sentinel
        // string directly.
        globals_->define("zynta_app_new",       Value{std::string("__builtin___zynta_app_new__")});
        globals_->define("zynta_route",         Value{std::string("__builtin___zynta_route__")});
        globals_->define("zynta_run",           Value{std::string("__builtin___zynta_run__")});
        globals_->define("zynta_json_parse",    Value{std::string("__builtin___zynta_json_parse__")});
        globals_->define("zynta_json_stringify",Value{std::string("__builtin___zynta_json_stringify__")});
        globals_->define("zynta_db_query",      Value{std::string("__builtin___zynta_db_query__")});
        globals_->define("zynta_db_exec",       Value{std::string("__builtin___zynta_db_exec__")});
#endif
        // Async runtime builtin: spawn(expr) -> Task<T>, resolved by call_spawn.
        globals_->define("__spawn", Value{std::string("__builtin___spawn__")});
    }

    // Entry point for a full program. Returns the value of the last
    // expression-like statement (or int64_t 0 if none).
    Value evaluate(const std::vector<std::unique_ptr<Stmt>>& program) {
        Value last = static_cast<int64_t>(0);

        // Register declarations first so functions are callable before their
        // textual definition, which is essential once modules are expanded.
        for (const auto& stmt : program) {
            if (dynamic_cast<FunctionDeclStmt*>(stmt.get()) ||
                dynamic_cast<TypeDeclStmt*>(stmt.get()) ||
                dynamic_cast<InterfaceDeclStmt*>(stmt.get())) {
                last = execute_value(stmt.get());
            }
        }

        for (const auto& stmt : program) {
            if (dynamic_cast<FunctionDeclStmt*>(stmt.get()) ||
                dynamic_cast<TypeDeclStmt*>(stmt.get()) ||
                dynamic_cast<InterfaceDeclStmt*>(stmt.get())) {
                continue;
            }
            last = execute_value(stmt.get());
        }
        return last;
    }

    Value evaluate(Expr* expr) {
        expr->accept(*this);
        return last_expr_value_;
    }

    Value execute_value(Stmt* stmt) {
        stmt->accept(*this);
        return last_expr_value_;
    }

    std::shared_ptr<Environment> current_scope() const { return current_; }

    // Public hook used by zynta: invoke a top-level novis function by name
    // with a list of evaluated Value arguments. The function must be
    // defined in the current environment (typically a global fn). Returns
    // the function's return value, or throws if the name is missing or the
    // callable isn't a UserFunction.
    //
    // We deliberately don't reuse call_user_function because that path
    // expects `std::vector<std::unique_ptr<Expr>>` (AST nodes). This
    // method is the "value-in" mirror of that — the callers (like the
    // zynta builtins) already have Values, not AST nodes.
    Value call_named_function(const std::string& name,
                              const std::vector<Value>& args) {
        if (!current_->isDefined(name)) {
            throw std::runtime_error("call_named_function: unknown '" + name + "'");
        }
        Value v = current_->get(name);
        auto fn = std::get_if<std::shared_ptr<UserFunction>>(&v);
        if (!fn || !*fn || !(*fn)->decl) {
            throw std::runtime_error("call_named_function: '" + name + "' is not a function");
        }
        if (args.size() != (*fn)->decl->params.size()) {
            throw std::runtime_error(
                "call_named_function: '" + name + "' expects " +
                std::to_string((*fn)->decl->params.size()) + " args, got " +
                std::to_string(args.size()));
        }
        auto previous = current_;
        current_ = std::make_shared<Environment>((*fn)->closure);
        for (std::size_t i = 0; i < (*fn)->decl->params.size(); ++i) {
            current_->define((*fn)->decl->params[i].name, args[i]);
        }
        try {
            execute_value((*fn)->decl->body.get());
            current_ = previous;
            return static_cast<int64_t>(0);
        } catch (const ReturnSignal& ret) {
            current_ = previous;
            return ret.value;
        } catch (...) {
            current_ = previous;
            throw;
        }
    }

private:
    std::shared_ptr<Environment> globals_;
    std::shared_ptr<Environment> current_;
    std::map<std::string, std::vector<std::string>> struct_fields_;
    Value last_expr_value_{static_cast<int64_t>(0)};

#ifdef NOVIS_HAS_ZYNTA
    // The zynta database connection. It is opened lazily by the first
    // zynta_db_query / zynta_db_exec call and closed with the Evaluator.
    // Keeping it on the instance (instead of a function-local static)
    // makes zynta_db_query and zynta_db_exec share one session and
    // closes the handle exactly once.
    std::shared_ptr<void> zynta_db_conn_;
    // The zynta HTTP server runs a pool of worker threads that all call
    // into the same Evaluator, so two requests can reach the database at
    // the same time. The mutex serialises the database calls: the driver
    // keeps the error of a statement on the connection, so the statement
    // and the read of its error have to happen as one step.
    std::mutex zynta_db_mutex_;
#endif
    void define_builtin(const std::string& name) {
        globals_->define(name, Value{std::string("__builtin_" + name + "__")});
    }

    // ----------------------------------------------------------------- SCOPES
    void push_scope() {
        current_ = std::make_shared<Environment>(current_);
    }

    void pop_scope() {
        auto p = current_->parent();
        if (p) current_ = p;
    }

    // ----------------------------------------------------------------- EXPR
    void visitIntLiteral(IntLiteral& e) override {
        // [LLVM-IR-INJECTION-POINT] emit constant int
        last_expr_value_ = e.value;
    }

    void visitFloatLiteral(FloatLiteral& e) override {
        // [LLVM-IR-INJECTION-POINT] emit constant double/f32
        last_expr_value_ = e.value;
    }

    void visitStringLiteral(StringLiteral& e) override {
        // [LLVM-IR-INJECTION-POINT] emit constant global string
        last_expr_value_ = e.value;
    }

    void visitBoolLiteral(BoolLiteral& e) override {
        // [LLVM-IR-INJECTION-POINT] emit i1 constant
        last_expr_value_ = e.value;
    }

    void visitTensorLiteral(TensorLiteral& e) override {
        // [LLVM-IR-INJECTION-POINT] lower literal to a static tensor buffer
        std::vector<Value> values;
        values.reserve(e.elements.size());
        for (const auto& element : e.elements) {
            values.push_back(evaluate(element.get()));
        }
        last_expr_value_ = tensor_from_values(values);
    }

    void visitVariableExpr(VariableExpr& e) override {
        // [LLVM-IR-INJECTION-POINT] emit load from alloca/global
        last_expr_value_ = current_->get(e.name);
    }

    void visitUnaryExpr(UnaryExpr& e) override {
        Value v = evaluate(e.operand.get());
        switch (e.op) {
            case UnaryOp::Neg:
                if (std::holds_alternative<int64_t>(v)) {
                    last_expr_value_ = -std::get<int64_t>(v);
                } else if (std::holds_alternative<double>(v)) {
                    last_expr_value_ = -std::get<double>(v);
                } else if (std::holds_alternative<Decimal>(v)) {
                    last_expr_value_ = Decimal{-std::get<Decimal>(v).units};
                } else if (std::holds_alternative<Money>(v)) {
                    Money m = std::get<Money>(v);
                    m.amount.units = -m.amount.units;
                    last_expr_value_ = m;
                } else if (std::holds_alternative<Tensor>(v)) {
                    Tensor t = std::get<Tensor>(v);
                    for (double& x : t.data) x = -x;
                    last_expr_value_ = t;
                } else {
                    throw std::runtime_error("Unary '-' requires numeric operand");
                }
                break;
            case UnaryOp::Not:
                last_expr_value_ = !to_bool(v);
                break;
        }
    }

    void visitBinaryExpr(BinaryExpr& e) override {
        // [LLVM-IR-INJECTION-POINT] emit arithmetic / icmp / fcmp / vector op
        if (e.op == BinOp::And) {
            Value a = evaluate(e.lhs.get());
            if (!to_bool(a)) { last_expr_value_ = false; return; }
            last_expr_value_ = to_bool(evaluate(e.rhs.get()));
            return;
        }
        if (e.op == BinOp::Or) {
            Value a = evaluate(e.lhs.get());
            if (to_bool(a)) { last_expr_value_ = true; return; }
            last_expr_value_ = to_bool(evaluate(e.rhs.get()));
            return;
        }

        Value a = evaluate(e.lhs.get());
        Value b = evaluate(e.rhs.get());

        switch (e.op) {
            case BinOp::Eq:  last_expr_value_ = values_equal(a, b); break;
            case BinOp::Neq: last_expr_value_ = !values_equal(a, b); break;
            case BinOp::Lt:
            case BinOp::Gt:
            case BinOp::Lte:
            case BinOp::Gte: last_expr_value_ = compare(a, b, e.op); break;
            case BinOp::Add: last_expr_value_ = do_add(a, b); break;
            case BinOp::Sub: last_expr_value_ = do_sub(a, b); break;
            case BinOp::Mul: last_expr_value_ = do_mul(a, b); break;
            case BinOp::Div: last_expr_value_ = do_div(a, b); break;
            case BinOp::Mod: last_expr_value_ = do_mod(a, b); break;
            case BinOp::And:
            case BinOp::Or: break; // handled above
        }
    }

    void visitCallExpr(CallExpr& e) override {
        // [LLVM-IR-INJECTION-POINT] resolve callee and emit direct/indirect call
        if (auto var = dynamic_cast<VariableExpr*>(e.callee.get())) {
            if (current_->isDefined(var->name)) {
                Value callee = current_->get(var->name);
                if (auto sv = std::get_if<std::string>(&callee)) {
                    if (*sv == "__builtin_print__")         { call_print(e.args); last_expr_value_ = static_cast<int64_t>(0); return; }
                    if (*sv == "__builtin_len__")           { last_expr_value_ = call_len(e.args); return; }
                    if (*sv == "__builtin_decimal__")       { last_expr_value_ = call_decimal(e.args); return; }
                    if (*sv == "__builtin_money__")         { last_expr_value_ = call_money(e.args); return; }
                    if (*sv == "__builtin_currency__")      { last_expr_value_ = call_currency(e.args); return; }
                    if (*sv == "__builtin_round_bankers__") { last_expr_value_ = call_round_bankers(e.args); return; }
                    if (*sv == "__builtin_is_balanced__")   { last_expr_value_ = call_is_balanced(e.args); return; }
                    if (*sv == "__builtin_tensor__")        { last_expr_value_ = call_tensor(e.args); return; }
                    if (*sv == "__builtin_Tensor__")        { last_expr_value_ = call_tensor(e.args); return; }
                    if (*sv == "__builtin_shape__")         { last_expr_value_ = call_shape(e.args); return; }
                    if (*sv == "__builtin_sum__")           { last_expr_value_ = call_stat(e.args, "sum"); return; }
                    if (*sv == "__builtin_mean__")          { last_expr_value_ = call_stat(e.args, "mean"); return; }
                    if (*sv == "__builtin_variance__")      { last_expr_value_ = call_stat(e.args, "variance"); return; }
                    if (*sv == "__builtin_stddev__")        { last_expr_value_ = call_stat(e.args, "stddev"); return; }
                    if (*sv == "__builtin_min__")           { last_expr_value_ = call_stat(e.args, "min"); return; }
                    if (*sv == "__builtin_max__")           { last_expr_value_ = call_stat(e.args, "max"); return; }
                    if (*sv == "__builtin_dot__")           { last_expr_value_ = call_dot(e.args); return; }
                    if (*sv == "__builtin_relu__")          { last_expr_value_ = call_unary_tensor(e.args, "relu"); return; }
                    if (*sv == "__builtin_sigmoid__")       { last_expr_value_ = call_unary_tensor(e.args, "sigmoid"); return; }
                    if (*sv == "__builtin_softmax__")       { last_expr_value_ = call_softmax(e.args); return; }
                    if (*sv == "__builtin_argmax__")        { last_expr_value_ = call_argmax(e.args); return; }
                    if (*sv == "__builtin_risk_score__")    { last_expr_value_ = call_risk_score(e.args); return; }
                    if (*sv == "__builtin_sqrt__")          { last_expr_value_ = call_sqrt(e.args); return; }
                    if (*sv == "__builtin_pow__")           { last_expr_value_ = call_pow(e.args); return; }
                    if (*sv == "__builtin_read_text__")     { last_expr_value_ = call_read_text(e.args); return; }
                    if (*sv == "__builtin_write_text__")    { last_expr_value_ = call_write_text(e.args); return; }
                    if (*sv == "__builtin___spawn__")        { last_expr_value_ = call_spawn(e.args); return; }
#ifdef NOVIS_HAS_ZYNTA
                    if (*sv == "__builtin___zynta_app_new__")      { last_expr_value_ = call_zynta_app_new(); return; }
                    if (*sv == "__builtin___zynta_route__")       { last_expr_value_ = call_zynta_route(e.args); return; }
                    if (*sv == "__builtin___zynta_run__")         { last_expr_value_ = call_zynta_run(e.args); return; }
                    if (*sv == "__builtin___zynta_json_parse__")  { last_expr_value_ = call_zynta_json_parse(e.args); return; }
                    if (*sv == "__builtin___zynta_json_stringify__"){last_expr_value_ = call_zynta_json_stringify(e.args); return; }
                    if (*sv == "__builtin___zynta_db_query__")    { last_expr_value_ = call_zynta_db_query(e.args); return; }
                    if (*sv == "__builtin___zynta_db_exec__")     { last_expr_value_ = call_zynta_db_exec(e.args); return; }
#endif
                }
                if (auto fn = std::get_if<std::shared_ptr<UserFunction>>(&callee)) {
                    last_expr_value_ = call_user_function(*fn, e.args);
                    return;
                }
            }
        }
        throw std::runtime_error("Call to non-function or undefined function");
    }

    void visitSpawnExpr(SpawnExpr& e) override {
        // visitSpawnExpr is invoked when the user wrote `spawn(...)` directly.
        // The lowerer has rewritten the call to `__spawn(<args>)`; we just
        // dispatch to the regular call path which will route to call_spawn.
        last_expr_value_ = evaluate(e.callee.get());
    }

    void visitDictLiteral(DictLiteral& e) override {
        // Build a new Dict from the parsed entries. Each value is evaluated
        // and stored as a type-erased shared_ptr<void> that actually holds
        // a shared_ptr<Value>. The variant can carry DictPtr, so the Dict
        // is a first-class value users can pass around and return.
        auto d = std::make_shared<Dict>();
        for (const auto& entry : e.entries) {
            auto* sk = dynamic_cast<StringLiteral*>(entry.key.get());
            if (!sk) throw std::runtime_error("dict key must be a string literal");
            Value vv = evaluate(entry.value.get());
            auto vp = std::make_shared<Value>(std::move(vv));
            d->entries[sk->value] = std::static_pointer_cast<void>(vp);
        }
        last_expr_value_ = Value{d};
    }

    void visitAwaitExpr(AwaitExpr& e) override {
        Value v = evaluate(e.task.get());
        if (!std::holds_alternative<std::shared_ptr<InterpreterTask>>(v)) {
            throw std::runtime_error("await() requires a Task (use spawn)");
        }
        auto task = std::get<std::shared_ptr<InterpreterTask>>(v);
        if (!task) throw std::runtime_error("await() on null Task");
        last_expr_value_ = task->await();
    }

    void visitAssignExpr(AssignExpr& e) override {
        Value v = evaluate(e.value.get());
        current_->assign(e.name, v);
        last_expr_value_ = v;
    }

    // ----------------------------------------------------------------- STMT
    void visitVarDeclStmt(VarDeclStmt& s) override {
        // [LLVM-IR-INJECTION-POINT] emit alloca + optional store
        Value v = s.init ? evaluate(s.init.get())
                         : Value{static_cast<int64_t>(0)};
        if (s.type && !value_matches_type(v, *s.type)) {
            throw std::runtime_error(
                "Type mismatch in declaration of '" + s.name +
                "': expected " + type_to_string(*s.type) +
                ", got " + value_type_name(v));
        }
        current_->define(s.name, v);
        last_expr_value_ = std::move(v);
    }

    void visitExprStmt(ExprStmt& s) override {
        last_expr_value_ = evaluate(s.expr.get());
    }

    void visitBlockStmt(BlockStmt& s) override {
        push_scope();
        try {
            for (const auto& child : s.statements) {
                execute_value(child.get());
            }
        } catch (...) {
            pop_scope();
            throw;
        }
        pop_scope();
    }

    void visitIfStmt(IfStmt& s) override {
        // [LLVM-IR-INJECTION-POINT] emit branch
        bool cond = to_bool(evaluate(s.condition.get()));
        if (cond) {
            execute_value(s.then_branch.get());
        } else if (s.else_branch) {
            execute_value(s.else_branch.get());
        }
    }

    void visitWhileStmt(WhileStmt& s) override {
        // [LLVM-IR-INJECTION-POINT] emit loop header / body / latch
        while (to_bool(evaluate(s.condition.get()))) {
            execute_value(s.body.get());
        }
    }

    void visitReturnStmt(ReturnStmt& s) override {
        // [LLVM-IR-INJECTION-POINT] emit ret
        Value v = s.value ? evaluate(s.value.get())
                          : Value{static_cast<int64_t>(0)};
        throw ReturnSignal{std::move(v)};
    }

    void visitFunctionDeclStmt(FunctionDeclStmt& s) override {
        // [LLVM-IR-INJECTION-POINT] emit function header + body
        auto fn = std::make_shared<UserFunction>();
        fn->decl = &s;
        fn->closure = current_;
        current_->define(s.name, fn);
        last_expr_value_ = static_cast<int64_t>(0);
    }

    void visitTypeDeclStmt(TypeDeclStmt& s) override {
        // Runtime no-op: type declarations are consumed by TypeChecker/IR.
        current_->define(s.name, std::string("__type__" + s.name));
        last_expr_value_ = static_cast<int64_t>(0);
    }

    void visitStructDeclStmt(StructDeclStmt& s) override {
        // `struct X: ...` is a Pydantic-style data record. We register the
        // struct name in the environment so the user can refer to it later
        // (e.g. for struct validators or zynta's request models). We also
        // stash the field list in globals_ so framework code can read it.
        current_->define(s.name, std::string("__struct__" + s.name));
        // For each field, record its name+type in a side table we keep on
        // globals_. The simplest place is a map on the Evaluator instance.
        struct_fields_[s.name] = std::vector<std::string>();
        for (const auto& f : s.fields) {
            struct_fields_[s.name].push_back(f.name);
        }
        last_expr_value_ = static_cast<int64_t>(0);
    }

    void visitInterfaceDeclStmt(InterfaceDeclStmt& s) override {
        // Runtime no-op: interfaces describe contracts for static checking.
        current_->define(s.name, std::string("__interface__" + s.name));
        last_expr_value_ = static_cast<int64_t>(0);
    }

    // ----------------------------------------------------------------- BUILTINS
    void call_print(const std::vector<std::unique_ptr<Expr>>& args) {
        std::string out;
        bool first = true;
        for (const auto& a : args) {
            if (!first) out += " ";
            first = false;
            out += value_to_string(evaluate(a.get()));
        }
        std::printf("%s\n", out.c_str());
        std::fflush(stdout);
    }

    Value call_user_function(const std::shared_ptr<UserFunction>& fn,
                             const std::vector<std::unique_ptr<Expr>>& args) {
        if (!fn || !fn->decl) {
            throw std::runtime_error("Invalid function value");
        }
        if (args.size() != fn->decl->params.size()) {
            throw std::runtime_error(
                "Function '" + fn->decl->name + "' expects " +
                std::to_string(fn->decl->params.size()) + " arguments");
        }

        std::vector<Value> evaluated_args;
        evaluated_args.reserve(args.size());
        for (const auto& arg : args) {
            evaluated_args.push_back(evaluate(arg.get()));
        }

        auto previous = current_;
        current_ = std::make_shared<Environment>(fn->closure);
        for (std::size_t i = 0; i < fn->decl->params.size(); ++i) {
            current_->define(fn->decl->params[i].name, evaluated_args[i]);
        }

        try {
            execute_value(fn->decl->body.get());
            current_ = previous;
            return static_cast<int64_t>(0);
        } catch (const ReturnSignal& ret) {
            current_ = previous;
            return ret.value;
        } catch (...) {
            current_ = previous;
            throw;
        }
    }

    // ============================================================== ASYNC RUNTIME
    //
    // call_spawn takes a user-defined function with a (currently fixed) set of
    // args, runs its body on a worker thread, and returns an InterpreterTask
    // that callers can `await`. We deliberately reuse the in-process
    // Evaluator inside a fresh thread-local instance so we don't have to
    // share `current_` across threads. The shared global environment
    // (built-ins, stdlib) is read-only after construction.
#ifdef NOVIS_HAS_ZYNTA
    // The zynta builtins forward here. They all run on the calling thread
    // (which is fine — zynta_app_new / zynta_route mutate a small static
    // table, and zynta_run blocks the calling thread on accept()). The
    // argument vectors come straight from the CallExpr; we evaluate each
    // argument to a Value before forwarding to the zynta runtime.
    Value call_zynta_app_new() {
        return (int64_t)zynta_app_new_impl();
    }
    Value call_zynta_route(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 4) {
            throw std::runtime_error("zynta_route expects (app, method, path, fn_name)");
        }
        Value v_app = evaluate(args[0].get());
        Value v_method = evaluate(args[1].get());
        Value v_path = evaluate(args[2].get());
        // args[3] is a fn reference — VariableExpr carrying the fn name.
        // We don't evaluate it (it would call the function). Instead, we
        // pull the name from the AST node.
        std::string fn_name;
        if (auto* v = dynamic_cast<VariableExpr*>(args[3].get())) {
            fn_name = v->name;
        } else {
            throw std::runtime_error("zynta_route: 4th arg must be a function name");
        }
        if (!std::holds_alternative<int64_t>(v_app)) {
            throw std::runtime_error("zynta_route: app handle must be int");
        }
        if (!std::holds_alternative<std::string>(v_method) ||
            !std::holds_alternative<std::string>(v_path)) {
            throw std::runtime_error("zynta_route: method and path must be strings");
        }
        int app = (int)std::get<int64_t>(v_app);
        return (int64_t)zynta_route_impl(app, std::get<std::string>(v_method),
                                         std::get<std::string>(v_path), fn_name);
    }
    Value call_zynta_run(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 3) {
            throw std::runtime_error("zynta_run expects (app, host, port)");
        }
        Value v_app = evaluate(args[0].get());
        Value v_host = evaluate(args[1].get());
        Value v_port = evaluate(args[2].get());
        if (!std::holds_alternative<int64_t>(v_app)) {
            throw std::runtime_error("zynta_run: app handle must be int");
        }
        if (!std::holds_alternative<std::string>(v_host)) {
            throw std::runtime_error("zynta_run: host must be string");
        }
        int port = 0;
        if (std::holds_alternative<int64_t>(v_port)) {
            port = (int)std::get<int64_t>(v_port);
        } else if (std::holds_alternative<double>(v_port)) {
            port = (int)std::get<double>(v_port);
        } else {
            throw std::runtime_error("zynta_run: port must be int");
        }
        return (int64_t)zynta_run_impl((int)std::get<int64_t>(v_app),
                                        std::get<std::string>(v_host), port);
    }
    Value call_zynta_json_parse(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) {
            throw std::runtime_error("zynta_json_parse expects 1 string arg");
        }
        Value v = evaluate(args[0].get());
        if (!std::holds_alternative<std::string>(v)) {
            throw std::runtime_error("zynta_json_parse: arg must be string");
        }
        // The shim returns a heap-allocated Value* (caller owns). We move
        // it into a fresh Value and free the heap pointer.
        void* raw = zynta_json_parse_impl(std::get<std::string>(v));
        Value* vp = static_cast<Value*>(raw);
        Value result = std::move(*vp);
        delete vp;
        return result;
    }
    Value call_zynta_json_stringify(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) {
            throw std::runtime_error("zynta_json_stringify expects 1 arg");
        }
        Value v = evaluate(args[0].get());
        return Value{zynta_json_stringify_impl(&v)};
    }

    // -------- zynta DB builtins ------------------------------------------
    //
    // We lazily connect on the first `zynta_db_query` / `zynta_db_exec`
    // call. The connection URL is read from the ZYNTA_DB_URL env var
    // (set by `zynta dev` from zynta.toml). Subsequent calls reuse the
    // same connection — the runtime is single-threaded for the request
    // path, so we don't need a pool yet.
    Value call_zynta_db_query(const std::vector<std::unique_ptr<Expr>>& args) {
        // Defined in src/zynta_runtime.cpp (see the note there): the
        // C-side shim hands out a heap-allocated zynta::ValuePtr* that
        // we either convert or free.
        extern Value zynta_value_from_packed(void* packed);
        extern void zynta_value_free_packed(void* packed);
        if (args.size() != 1) {
            throw std::runtime_error("zynta_db_query expects 1 sql arg");
        }
        Value v = evaluate(args[0].get());
        if (!std::holds_alternative<std::string>(v)) {
            throw std::runtime_error("zynta_db_query: arg must be string");
        }
        std::lock_guard<std::mutex> lock(zynta_db_mutex_);
        void* conn = zynta_db_connection("zynta_db_query");
        void* packed = zynta_db_query_impl(conn, std::get<std::string>(v).c_str());
        // A failed statement must not look like an empty result set: the
        // driver leaves the reason on the connection and we turn it into
        // a runtime error the caller can act on.
        if (!zynta_db_last_error(conn).empty()) {
            // The packed result is ours to free, also on the error path.
            zynta_value_free_packed(packed);
            zynta_db_check_error(conn, "zynta_db_query");
        }
        if (!packed) {
            throw std::runtime_error("zynta_db_query: the query returned no result");
        }
        // The C-side shim returns a heap-allocated zynta::ValuePtr*
        // (a std::shared_ptr<zynta::Value>*). We free the heap
        // pointer after copying the underlying Value out via the
        // shim defined in src/zynta_runtime.cpp.
        return zynta_value_from_packed(packed);
    }
    Value call_zynta_db_exec(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) {
            throw std::runtime_error("zynta_db_exec expects 1 sql arg");
        }
        Value v = evaluate(args[0].get());
        if (!std::holds_alternative<std::string>(v)) {
            throw std::runtime_error("zynta_db_exec: arg must be string");
        }
        std::lock_guard<std::mutex> lock(zynta_db_mutex_);
        void* conn = zynta_db_connection("zynta_db_exec");
        int64_t affected = zynta_db_exec_impl(conn, std::get<std::string>(v).c_str());
        zynta_db_check_error(conn, "zynta_db_exec");
        return affected;
    }

    // Opens the database connection on first use and keeps it for the
    // lifetime of the Evaluator. A connection that cannot be opened is a
    // hard error: the caller gets the driver's message instead of an
    // empty result set that looks like "no data".
    void* zynta_db_connection(const char* builtin) {
        if (!zynta_db_conn_) {
            const char* url = std::getenv("ZYNTA_DB_URL");
            if (!url || !*url) url = "sqlite://./app.db";
            void* raw = zynta_db_connect_impl(url);
            if (!raw) {
                throw std::runtime_error(std::string(builtin) +
                                        ": could not open the database");
            }
            zynta_db_conn_ = std::shared_ptr<void>(raw, [](void* p) {
                if (p) zynta_db_close_impl(p);
            });
            std::string err = zynta_db_last_error(raw);
            if (!err.empty()) {
                zynta_db_conn_.reset();
                throw std::runtime_error(std::string(builtin) +
                    ": cannot connect to '" + url + "': " + err);
            }
        }
        return zynta_db_conn_.get();
    }

    // Turns a pending driver error into a runtime error.
    void zynta_db_check_error(void* conn, const char* builtin) {
        std::string err = zynta_db_last_error(conn);
        if (!err.empty()) {
            throw std::runtime_error(std::string(builtin) + ": " + err);
        }
    }

    // Reads the pending error message of a connection. The driver
    // reports the full length, so a message that does not fit in the
    // buffer is truncated (and the caller can tell).
    static std::string zynta_db_last_error(void* conn) {
        char buf[512];
        int64_t n = zynta_db_error_impl(conn, buf, (int64_t)sizeof(buf));
        if (n <= 0) return std::string();
        std::size_t len = (std::size_t)(n < (int64_t)sizeof(buf) - 1
                                            ? n
                                            : (int64_t)sizeof(buf) - 1);
        return std::string(buf, len);
    }
#endif // NOVIS_HAS_ZYNTA

    Value call_spawn(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.empty()) {
            throw std::runtime_error("spawn() expects at least 1 function argument");
        }
        // First arg: the function reference (must be a UserFunction value).
        Value fn_val = evaluate(args[0].get());
        auto fn_ptr = std::get_if<std::shared_ptr<UserFunction>>(&fn_val);
        if (!fn_ptr || !*fn_ptr) {
            throw std::runtime_error("spawn() argument must be a named function");
        }
        std::shared_ptr<UserFunction> fn = *fn_ptr;
        std::size_t argc = fn->decl->params.size();

        // Evaluate any extra arguments in the parent thread — they become
        // bound names in the worker's Environment, so the worker just runs
        // the function body with those values pre-supplied. This avoids
        // touching the parent Evaluator's state from the worker thread.
        std::vector<Value> extra;
        for (std::size_t i = 1; i < args.size(); ++i) {
            extra.push_back(evaluate(args[i].get()));
        }
        if (extra.size() != argc) {
            throw std::runtime_error(
                "spawn() argument count mismatch: function " + fn->decl->name +
                " expects " + std::to_string(argc) + " args, got " +
                std::to_string(extra.size()));
        }

        std::vector<std::string> arg_names;
        for (const auto& p : fn->decl->params) arg_names.push_back(p.name);
        std::shared_ptr<Environment> closure = fn->closure;
        Stmt* body = fn->decl->body.get();
        std::shared_ptr<Environment> globals = globals_;

        auto promise = std::make_shared<std::promise<Value>>();
        std::future<Value> fut = promise->get_future();

        std::thread worker([promise, body, globals, closure,
                            arg_names, extra = std::move(extra)]() {
            try {
                Evaluator e;
                e.globals_ = globals;
                e.current_ = std::make_shared<Environment>(closure);
                for (std::size_t i = 0; i < arg_names.size(); ++i) {
                    e.current_->define(arg_names[i], extra[i]);
                }
                e.execute_value(body);
                promise->set_value(Value{static_cast<int64_t>(0)});
            } catch (const ReturnSignal& ret) {
                promise->set_value(ret.value);
            } catch (const std::exception& ex) {
                promise->set_value(
                    Value{std::string("async task failed: ") + ex.what()});
            } catch (...) {
                promise->set_value(
                    Value{std::string("async task failed: unknown")});
            }
        });
        worker.detach();

        // Return an InterpreterTask that blocks on the future and yields the
        // value. Errors come back as strings; the awaiter surfaces them.
        auto state = std::make_shared<std::future<Value>>(std::move(fut));
        InterpreterTask::Awaiter awaiter =
            [](InterpreterTask::Holder h) -> Value {
            auto fptr = std::static_pointer_cast<std::future<Value>>(h);
            Value v = fptr->get();
            if (std::holds_alternative<std::string>(v)) {
                const std::string& s = std::get<std::string>(v);
                if (s.rfind("async task failed:", 0) == 0) {
                    throw std::runtime_error(s);
                }
            }
            return v;
        };
        auto task = std::make_shared<InterpreterTask>(state, std::move(awaiter));
        return Value{task};
    }
    Value call_len(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) throw std::runtime_error("len() expects exactly 1 argument");
        Value v = evaluate(args[0].get());
        if (std::holds_alternative<std::string>(v)) return static_cast<int64_t>(std::get<std::string>(v).size());
        if (std::holds_alternative<Tensor>(v))      return static_cast<int64_t>(std::get<Tensor>(v).data.size());
        if (std::holds_alternative<ListPtr>(v)) {
            const auto& lp = std::get<ListPtr>(v);
            return static_cast<int64_t>(lp ? lp->items.size() : 0);
        }
        if (std::holds_alternative<bool>(v))        return static_cast<int64_t>(1);
        throw std::runtime_error("len() not defined for this type");
    }

    Value call_decimal(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) throw std::runtime_error("decimal() expects exactly 1 argument");
        return decimal_from_value(evaluate(args[0].get()));
    }

    Value call_money(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.empty() || args.size() > 2) {
            throw std::runtime_error("money(amount, currency?) expects 1 or 2 arguments");
        }
        Money m;
        m.amount = decimal_from_value(evaluate(args[0].get()));
        if (args.size() == 2) {
            Value currency = evaluate(args[1].get());
            if (!std::holds_alternative<std::string>(currency)) {
                throw std::runtime_error("money(..., currency) expects currency as str");
            }
            m.currency = std::get<std::string>(currency);
        }
        return m;
    }

    Value call_currency(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) throw std::runtime_error("currency() expects exactly 1 argument");
        Value v = evaluate(args[0].get());
        if (!std::holds_alternative<Money>(v)) throw std::runtime_error("currency() expects money");
        return std::get<Money>(v).currency;
    }

    Value call_round_bankers(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.empty() || args.size() > 2) {
            throw std::runtime_error("round_bankers(value, places?) expects 1 or 2 arguments");
        }
        int places = 2;
        if (args.size() == 2) {
            places = static_cast<int>(to_int(evaluate(args[1].get())));
        }
        Value v = evaluate(args[0].get());
        if (std::holds_alternative<Money>(v)) {
            Money m = std::get<Money>(v);
            m.amount = round_decimal_bankers(m.amount, places);
            return m;
        }
        return round_decimal_bankers(decimal_from_value(v), places);
    }

    Value call_is_balanced(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.empty()) throw std::runtime_error("is_balanced() expects money entries");
        std::string currency;
        int64_t total = 0;
        for (const auto& arg : args) {
            Value v = evaluate(arg.get());
            if (!std::holds_alternative<Money>(v)) {
                throw std::runtime_error("is_balanced() expects only money values");
            }
            Money m = std::get<Money>(v);
            if (currency.empty()) currency = m.currency;
            if (m.currency != currency) {
                throw std::runtime_error("is_balanced() cannot mix currencies");
            }
            total += m.amount.units;
        }
        return total == 0;
    }

    Value call_tensor(const std::vector<std::unique_ptr<Expr>>& args) {
        std::vector<Value> values;
        values.reserve(args.size());
        for (const auto& arg : args) values.push_back(evaluate(arg.get()));
        if (values.size() == 1 && std::holds_alternative<Tensor>(values[0])) return std::get<Tensor>(values[0]);
        return tensor_from_values(values);
    }

    Value call_shape(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) throw std::runtime_error("shape() expects exactly 1 argument");
        Value v = evaluate(args[0].get());
        if (!std::holds_alternative<Tensor>(v)) throw std::runtime_error("shape() expects Tensor");
        Tensor out;
        const Tensor& t = std::get<Tensor>(v);
        out.shape = {t.shape.size()};
        for (std::size_t dim : t.shape) out.data.push_back(static_cast<double>(dim));
        return out;
    }

    Value call_stat(const std::vector<std::unique_ptr<Expr>>& args, const std::string& op) {
        std::vector<double> xs = collect_numbers(args);
        if (xs.empty()) throw std::runtime_error(op + "() expects at least one number");

        if (op == "sum") {
            return std::accumulate(xs.begin(), xs.end(), 0.0);
        }
        if (op == "mean") {
            return std::accumulate(xs.begin(), xs.end(), 0.0) / static_cast<double>(xs.size());
        }
        if (op == "variance" || op == "stddev") {
            double avg = std::accumulate(xs.begin(), xs.end(), 0.0) / static_cast<double>(xs.size());
            double acc = 0.0;
            for (double x : xs) acc += (x - avg) * (x - avg);
            double var = acc / static_cast<double>(xs.size());
            return op == "variance" ? var : std::sqrt(var);
        }
        if (op == "min") return *std::min_element(xs.begin(), xs.end());
        if (op == "max") return *std::max_element(xs.begin(), xs.end());
        throw std::logic_error("unknown stat builtin");
    }

    Value call_dot(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 2) throw std::runtime_error("dot(a, b) expects 2 tensors");
        Tensor a = tensor_from_value(evaluate(args[0].get()));
        Tensor b = tensor_from_value(evaluate(args[1].get()));
        if (a.data.size() != b.data.size()) throw std::runtime_error("dot() tensor sizes differ");
        double acc = 0.0;
        for (std::size_t i = 0; i < a.data.size(); ++i) acc += a.data[i] * b.data[i];
        return acc;
    }

    Value call_unary_tensor(const std::vector<std::unique_ptr<Expr>>& args, const std::string& op) {
        if (args.size() != 1) throw std::runtime_error(op + "() expects exactly 1 argument");
        Value v = evaluate(args[0].get());
        if (op == "sigmoid" && !std::holds_alternative<Tensor>(v)) {
            return sigmoid(to_double(v));
        }
        Tensor t = tensor_from_value(v);
        for (double& x : t.data) {
            if (op == "relu") x = std::max(0.0, x);
            else if (op == "sigmoid") x = sigmoid(x);
        }
        return t;
    }

    Value call_softmax(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) throw std::runtime_error("softmax() expects exactly 1 Tensor");
        Tensor t = tensor_from_value(evaluate(args[0].get()));
        if (t.data.empty()) return t;
        double maxv = *std::max_element(t.data.begin(), t.data.end());
        double sumv = 0.0;
        for (double& x : t.data) { x = std::exp(x - maxv); sumv += x; }
        for (double& x : t.data) x /= sumv;
        return t;
    }

    Value call_argmax(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) throw std::runtime_error("argmax() expects exactly 1 Tensor");
        Tensor t = tensor_from_value(evaluate(args[0].get()));
        if (t.data.empty()) throw std::runtime_error("argmax() expects non-empty Tensor");
        auto it = std::max_element(t.data.begin(), t.data.end());
        return static_cast<int64_t>(std::distance(t.data.begin(), it));
    }

    Value call_risk_score(const std::vector<std::unique_ptr<Expr>>& args) {
        // Toy logistic scoring primitive. Real Novis should replace this with a
        // compiled model/tensor graph backend, but this proves the language can
        // host banking + AI semantics in the same runtime.
        std::vector<double> xs = collect_numbers(args);
        double income = xs.size() > 0 ? xs[0] : 0.0;
        double debt = xs.size() > 1 ? xs[1] : 0.0;
        double late = xs.size() > 2 ? xs[2] : 0.0;
        double ratio = income <= 0.0 ? 1.0 : debt / income;
        return sigmoid(-2.0 + 3.0 * ratio + 0.8 * late);
    }

    Value call_sqrt(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) throw std::runtime_error("sqrt() expects exactly 1 argument");
        return std::sqrt(to_double(evaluate(args[0].get())));
    }

    Value call_pow(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 2) throw std::runtime_error("pow() expects exactly 2 arguments");
        return std::pow(to_double(evaluate(args[0].get())), to_double(evaluate(args[1].get())));
    }

    Value call_read_text(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 1) throw std::runtime_error("read_text() expects exactly 1 path argument");
        Value path = evaluate(args[0].get());
        if (!std::holds_alternative<std::string>(path)) throw std::runtime_error("read_text() expects path as str");
        std::ifstream in(std::get<std::string>(path));
        if (!in) throw std::runtime_error("read_text() cannot open file");
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    Value call_write_text(const std::vector<std::unique_ptr<Expr>>& args) {
        if (args.size() != 2) throw std::runtime_error("write_text() expects path and content");
        Value path = evaluate(args[0].get());
        Value content = evaluate(args[1].get());
        if (!std::holds_alternative<std::string>(path) || !std::holds_alternative<std::string>(content)) {
            throw std::runtime_error("write_text() expects path and content as str");
        }
        std::ofstream out(std::get<std::string>(path));
        if (!out) throw std::runtime_error("write_text() cannot open file for writing");
        out << std::get<std::string>(content);
        return static_cast<int64_t>(0);
    }

    // ----------------------------------------------------------------- UTIL
    static bool to_bool(const Value& v) {
        if (std::holds_alternative<bool>(v))        return std::get<bool>(v);
        if (std::holds_alternative<int64_t>(v))     return std::get<int64_t>(v) != 0;
        if (std::holds_alternative<double>(v))      return std::get<double>(v) != 0.0;
        if (std::holds_alternative<std::string>(v)) return !std::get<std::string>(v).empty();
        if (std::holds_alternative<Decimal>(v))     return std::get<Decimal>(v).units != 0;
        if (std::holds_alternative<Money>(v))       return std::get<Money>(v).amount.units != 0;
        if (std::holds_alternative<Tensor>(v))      return !std::get<Tensor>(v).data.empty();
        return false;
    }

    static int64_t to_int(const Value& v) {
        if (std::holds_alternative<int64_t>(v)) return std::get<int64_t>(v);
        if (std::holds_alternative<double>(v))  return static_cast<int64_t>(std::get<double>(v));
        if (std::holds_alternative<Decimal>(v)) return std::get<Decimal>(v).units / Decimal::SCALE_FACTOR;
        throw std::runtime_error("Expected integer-compatible value");
    }

    static bool values_equal(const Value& a, const Value& b) {
        if (a.index() == b.index()) return a == b;
        if (is_decimal_numeric(a) && is_decimal_numeric(b)) {
            return decimal_from_value(a).units == decimal_from_value(b).units;
        }
        if (is_numeric(a) && is_numeric(b)) return to_double(a) == to_double(b);
        return false;
    }

    static bool compare(const Value& a, const Value& b, BinOp op) {
        if (std::holds_alternative<Money>(a) || std::holds_alternative<Money>(b)) {
            Money x = money_from_value(a);
            Money y = money_from_value(b);
            require_same_currency(x, y);
            return compare_scaled(x.amount.units, y.amount.units, op);
        }
        if (is_decimal_numeric(a) && is_decimal_numeric(b) &&
            !std::holds_alternative<double>(a) && !std::holds_alternative<double>(b)) {
            return compare_scaled(decimal_from_value(a).units, decimal_from_value(b).units, op);
        }
        double x = to_double(a);
        double y = to_double(b);
        switch (op) {
            case BinOp::Lt:  return x <  y;
            case BinOp::Gt:  return x >  y;
            case BinOp::Lte: return x <= y;
            case BinOp::Gte: return x >= y;
            default: return false;
        }
    }

    static bool compare_scaled(int64_t x, int64_t y, BinOp op) {
        switch (op) {
            case BinOp::Lt:  return x <  y;
            case BinOp::Gt:  return x >  y;
            case BinOp::Lte: return x <= y;
            case BinOp::Gte: return x >= y;
            default: return false;
        }
    }

    static bool is_numeric(const Value& v) {
        return std::holds_alternative<int64_t>(v) ||
               std::holds_alternative<double>(v) ||
               std::holds_alternative<bool>(v) ||
               std::holds_alternative<Decimal>(v);
    }

    static bool is_decimal_numeric(const Value& v) {
        return std::holds_alternative<int64_t>(v) ||
               std::holds_alternative<bool>(v) ||
               std::holds_alternative<Decimal>(v);
    }

    static double to_double(const Value& v) {
        if (std::holds_alternative<int64_t>(v)) return static_cast<double>(std::get<int64_t>(v));
        if (std::holds_alternative<double>(v))  return std::get<double>(v);
        if (std::holds_alternative<bool>(v))    return std::get<bool>(v) ? 1.0 : 0.0;
        if (std::holds_alternative<Decimal>(v)) return static_cast<double>(std::get<Decimal>(v).units) / Decimal::SCALE_FACTOR;
        if (std::holds_alternative<Money>(v))   return static_cast<double>(std::get<Money>(v).amount.units) / Decimal::SCALE_FACTOR;
        throw std::runtime_error("Expected numeric value");
    }

    static double sigmoid(double x) {
        return 1.0 / (1.0 + std::exp(-x));
    }

    static Value do_add(const Value& a, const Value& b) {
        if (std::holds_alternative<Tensor>(a) || std::holds_alternative<Tensor>(b)) {
            return tensor_binary(a, b, [](double x, double y) { return x + y; });
        }
        if (std::holds_alternative<std::string>(a) && std::holds_alternative<std::string>(b)) {
            return std::get<std::string>(a) + std::get<std::string>(b);
        }
        if (std::holds_alternative<Money>(a) || std::holds_alternative<Money>(b)) {
            Money x = money_from_value(a);
            Money y = money_from_value(b);
            require_same_currency(x, y);
            return Money{Decimal{x.amount.units + y.amount.units}, x.currency};
        }
        if (std::holds_alternative<Decimal>(a) || std::holds_alternative<Decimal>(b)) {
            return Decimal{decimal_from_value(a).units + decimal_from_value(b).units};
        }
        if (std::holds_alternative<double>(a) || std::holds_alternative<double>(b)) {
            return to_double(a) + to_double(b);
        }
        return static_cast<int64_t>(std::get<int64_t>(a) + std::get<int64_t>(b));
    }

    static Value do_sub(const Value& a, const Value& b) {
        if (std::holds_alternative<Tensor>(a) || std::holds_alternative<Tensor>(b)) {
            return tensor_binary(a, b, [](double x, double y) { return x - y; });
        }
        if (std::holds_alternative<Money>(a) || std::holds_alternative<Money>(b)) {
            Money x = money_from_value(a);
            Money y = money_from_value(b);
            require_same_currency(x, y);
            return Money{Decimal{x.amount.units - y.amount.units}, x.currency};
        }
        if (std::holds_alternative<Decimal>(a) || std::holds_alternative<Decimal>(b)) {
            return Decimal{decimal_from_value(a).units - decimal_from_value(b).units};
        }
        if (std::holds_alternative<double>(a) || std::holds_alternative<double>(b)) {
            return to_double(a) - to_double(b);
        }
        return static_cast<int64_t>(std::get<int64_t>(a) - std::get<int64_t>(b));
    }

    static Value do_mul(const Value& a, const Value& b) {
        if (std::holds_alternative<Tensor>(a) || std::holds_alternative<Tensor>(b)) {
            return tensor_binary(a, b, [](double x, double y) { return x * y; });
        }
        if (std::holds_alternative<Money>(a) || std::holds_alternative<Money>(b)) {
            if (std::holds_alternative<Money>(a) && std::holds_alternative<Money>(b)) {
                throw std::runtime_error("money * money is not a valid banking operation");
            }
            Money m = std::holds_alternative<Money>(a) ? std::get<Money>(a) : std::get<Money>(b);
            Value factor = std::holds_alternative<Money>(a) ? b : a;
            Decimal d = decimal_from_value(factor);
            return Money{Decimal{scaled_mul(m.amount.units, d.units)}, m.currency};
        }
        if (std::holds_alternative<Decimal>(a) || std::holds_alternative<Decimal>(b)) {
            return Decimal{scaled_mul(decimal_from_value(a).units, decimal_from_value(b).units)};
        }
        if (std::holds_alternative<double>(a) || std::holds_alternative<double>(b)) {
            return to_double(a) * to_double(b);
        }
        return static_cast<int64_t>(std::get<int64_t>(a) * std::get<int64_t>(b));
    }

    static Value do_div(const Value& a, const Value& b) {
        if (std::holds_alternative<Tensor>(a) || std::holds_alternative<Tensor>(b)) {
            return tensor_binary(a, b, [](double x, double y) {
                if (y == 0.0) throw std::runtime_error("Division by zero");
                return x / y;
            });
        }
        if (std::holds_alternative<Money>(a)) {
            Money m = std::get<Money>(a);
            Decimal d = decimal_from_value(b);
            if (d.units == 0) throw std::runtime_error("Division by zero");
            return Money{Decimal{scaled_div(m.amount.units, d.units)}, m.currency};
        }
        if (std::holds_alternative<Money>(b)) {
            throw std::runtime_error("numeric / money is not a valid banking operation");
        }
        if (std::holds_alternative<Decimal>(a) || std::holds_alternative<Decimal>(b)) {
            Decimal y = decimal_from_value(b);
            if (y.units == 0) throw std::runtime_error("Division by zero");
            return Decimal{scaled_div(decimal_from_value(a).units, y.units)};
        }
        if (std::holds_alternative<double>(a) || std::holds_alternative<double>(b)) {
            double y = to_double(b);
            if (y == 0.0) throw std::runtime_error("Division by zero");
            return to_double(a) / y;
        }
        int64_t y = std::get<int64_t>(b);
        if (y == 0) throw std::runtime_error("Division by zero");
        return static_cast<int64_t>(std::get<int64_t>(a) / y);
    }

    static Value do_mod(const Value& a, const Value& b) {
        if (std::holds_alternative<Money>(a) || std::holds_alternative<Money>(b)) {
            throw std::runtime_error("Modulo is not defined for money");
        }
        if (std::holds_alternative<Decimal>(a) || std::holds_alternative<Decimal>(b)) {
            int64_t y = decimal_from_value(b).units;
            if (y == 0) throw std::runtime_error("Modulo by zero");
            return Decimal{decimal_from_value(a).units % y};
        }
        if (std::holds_alternative<double>(a) || std::holds_alternative<double>(b)) {
            double y = to_double(b);
            if (y == 0.0) throw std::runtime_error("Modulo by zero");
            return std::fmod(to_double(a), y);
        }
        int64_t y = std::get<int64_t>(b);
        if (y == 0) throw std::runtime_error("Modulo by zero");
        return static_cast<int64_t>(std::get<int64_t>(a) % y);
    }

    static int64_t scaled_mul(int64_t a, int64_t b) {
        return static_cast<int64_t>((static_cast<__int128>(a) * b) / Decimal::SCALE_FACTOR);
    }

    static int64_t scaled_div(int64_t a, int64_t b) {
        return static_cast<int64_t>((static_cast<__int128>(a) * Decimal::SCALE_FACTOR) / b);
    }

    template <typename Fn>
    static Value tensor_binary(const Value& a, const Value& b, Fn fn) {
        bool a_tensor = std::holds_alternative<Tensor>(a);
        bool b_tensor = std::holds_alternative<Tensor>(b);

        if (a_tensor && b_tensor) {
            Tensor x = std::get<Tensor>(a);
            const Tensor& y = std::get<Tensor>(b);
            if (x.shape != y.shape) throw std::runtime_error("Tensor shapes differ");
            for (std::size_t i = 0; i < x.data.size(); ++i) x.data[i] = fn(x.data[i], y.data[i]);
            return x;
        }
        if (a_tensor) {
            Tensor x = std::get<Tensor>(a);
            double y = to_double(b);
            for (double& item : x.data) item = fn(item, y);
            return x;
        }
        if (b_tensor) {
            Tensor y = std::get<Tensor>(b);
            double x = to_double(a);
            for (double& item : y.data) item = fn(x, item);
            return y;
        }
        throw std::runtime_error("Expected Tensor operation");
    }

    static Tensor tensor_from_value(const Value& v) {
        if (std::holds_alternative<Tensor>(v)) return std::get<Tensor>(v);
        if (is_numeric(v) || std::holds_alternative<Money>(v)) {
            return Tensor{{to_double(v)}, {1}};
        }
        throw std::runtime_error("Expected numeric value or Tensor");
    }

    static Tensor tensor_from_values(const std::vector<Value>& values) {
        if (values.empty()) return Tensor{{}, {0}};

        bool all_tensor = true;
        bool all_scalar = true;
        for (const auto& v : values) {
            all_tensor = all_tensor && std::holds_alternative<Tensor>(v);
            all_scalar = all_scalar && (is_numeric(v) || std::holds_alternative<Money>(v));
        }

        if (all_scalar) {
            Tensor t;
            t.shape = {values.size()};
            for (const auto& v : values) t.data.push_back(to_double(v));
            return t;
        }

        if (all_tensor) {
            const Tensor& first = std::get<Tensor>(values[0]);
            Tensor out;
            out.shape.push_back(values.size());
            out.shape.insert(out.shape.end(), first.shape.begin(), first.shape.end());
            for (const auto& v : values) {
                const Tensor& child = std::get<Tensor>(v);
                if (child.shape != first.shape) {
                    throw std::runtime_error("Nested tensor literal has inconsistent shapes");
                }
                out.data.insert(out.data.end(), child.data.begin(), child.data.end());
            }
            return out;
        }

        throw std::runtime_error("Tensor literals must contain all numbers or all tensors");
    }

    std::vector<double> collect_numbers(const std::vector<std::unique_ptr<Expr>>& args) {
        std::vector<double> xs;
        for (const auto& arg : args) {
            Value v = evaluate(arg.get());
            if (std::holds_alternative<Tensor>(v)) {
                const Tensor& t = std::get<Tensor>(v);
                xs.insert(xs.end(), t.data.begin(), t.data.end());
            } else if (is_numeric(v) || std::holds_alternative<Money>(v)) {
                xs.push_back(to_double(v));
            } else {
                throw std::runtime_error("Expected number or Tensor");
            }
        }
        return xs;
    }

    static Decimal decimal_from_value(const Value& v) {
        if (std::holds_alternative<Decimal>(v)) return std::get<Decimal>(v);
        if (std::holds_alternative<Money>(v))   return std::get<Money>(v).amount;
        if (std::holds_alternative<int64_t>(v)) return Decimal{std::get<int64_t>(v) * Decimal::SCALE_FACTOR};
        if (std::holds_alternative<bool>(v))    return Decimal{(std::get<bool>(v) ? 1 : 0) * Decimal::SCALE_FACTOR};
        if (std::holds_alternative<double>(v))  return Decimal{static_cast<int64_t>(std::llround(std::get<double>(v) * Decimal::SCALE_FACTOR))};
        if (std::holds_alternative<std::string>(v)) return parse_decimal(std::get<std::string>(v));
        throw std::runtime_error("Cannot convert value to decimal");
    }

    static Money money_from_value(const Value& v) {
        if (!std::holds_alternative<Money>(v)) throw std::runtime_error("Expected money value");
        return std::get<Money>(v);
    }

    static void require_same_currency(const Money& a, const Money& b) {
        if (a.currency != b.currency) throw std::runtime_error("Money currency mismatch");
    }

    static Decimal parse_decimal(const std::string& text) {
        if (text.empty()) throw std::runtime_error("Invalid decimal literal");
        bool neg = false;
        std::size_t i = 0;
        if (text[i] == '+' || text[i] == '-') {
            neg = text[i] == '-';
            ++i;
        }

        int64_t whole = 0;
        bool any_digit = false;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
            any_digit = true;
            whole = whole * 10 + (text[i] - '0');
            ++i;
        }

        int64_t frac = 0;
        int frac_digits = 0;
        if (i < text.size() && text[i] == '.') {
            ++i;
            while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
                if (frac_digits < 6) {
                    frac = frac * 10 + (text[i] - '0');
                    ++frac_digits;
                } else if (text[i] != '0') {
                    throw std::runtime_error("decimal() supports up to 6 fractional digits");
                }
                any_digit = true;
                ++i;
            }
        }
        if (!any_digit || i != text.size()) throw std::runtime_error("Invalid decimal literal '" + text + "'");
        while (frac_digits < 6) { frac *= 10; ++frac_digits; }

        int64_t units = whole * Decimal::SCALE_FACTOR + frac;
        return Decimal{neg ? -units : units};
    }

    static Decimal round_decimal_bankers(Decimal d, int places) {
        if (places < 0 || places > 6) throw std::runtime_error("round_bankers places must be 0..6");
        int64_t divisor = 1;
        for (int i = 0; i < 6 - places; ++i) divisor *= 10;
        if (divisor == 1) return d;

        int64_t sign = d.units < 0 ? -1 : 1;
        int64_t abs_units = d.units < 0 ? -d.units : d.units;
        int64_t q = abs_units / divisor;
        int64_t r = abs_units % divisor;
        int64_t half = divisor / 2;

        if (r > half || (r == half && (q % 2 != 0))) ++q;
        return Decimal{sign * q * divisor};
    }

    static bool value_matches_type(const Value& v, const TypeAnnotation& type) {
        switch (type.kind) {
            case TypeAnnotation::Kind::Int:
                return std::holds_alternative<int64_t>(v);
            case TypeAnnotation::Kind::Float32:
                return std::holds_alternative<int64_t>(v) ||
                       std::holds_alternative<double>(v) ||
                       std::holds_alternative<Decimal>(v);
            case TypeAnnotation::Kind::Str:
                return std::holds_alternative<std::string>(v);
            case TypeAnnotation::Kind::Bool:
                return std::holds_alternative<bool>(v);
            case TypeAnnotation::Kind::Tensor:
                return std::holds_alternative<Tensor>(v);
            case TypeAnnotation::Kind::Decimal:
                return std::holds_alternative<Decimal>(v);
            case TypeAnnotation::Kind::Money:
                return std::holds_alternative<Money>(v);
            case TypeAnnotation::Kind::Custom:
                return true; // future nominal/struct type checker hook
        }
        return false;
    }

    static std::string type_to_string(const TypeAnnotation& type) {
        std::string base;
        switch (type.kind) {
            case TypeAnnotation::Kind::Int:     base = "int"; break;
            case TypeAnnotation::Kind::Float32: base = "f32"; break;
            case TypeAnnotation::Kind::Str:     base = "str"; break;
            case TypeAnnotation::Kind::Bool:    base = "bool"; break;
            case TypeAnnotation::Kind::Tensor:  base = "Tensor"; break;
            case TypeAnnotation::Kind::Decimal: base = "decimal"; break;
            case TypeAnnotation::Kind::Money:   base = "money"; break;
            case TypeAnnotation::Kind::Custom:  base = type.custom_name; break;
        }
        if (!type.args.empty()) {
            base += "<";
            for (std::size_t i = 0; i < type.args.size(); ++i) {
                if (i) base += ", ";
                base += type_to_string(*type.args[i]);
            }
            base += ">";
        }
        return base;
    }

    static std::string value_type_name(const Value& v) {
        if (std::holds_alternative<int64_t>(v))     return "int";
        if (std::holds_alternative<double>(v))      return "f32";
        if (std::holds_alternative<std::string>(v)) return "str";
        if (std::holds_alternative<bool>(v))        return "bool";
        if (std::holds_alternative<Decimal>(v))     return "decimal";
        if (std::holds_alternative<Money>(v))       return "money";
        if (std::holds_alternative<Tensor>(v))      return "Tensor";
        if (std::holds_alternative<std::shared_ptr<UserFunction>>(v)) return "function";
        return "<unknown>";
    }

    static std::string double_to_string(double value) {
        std::ostringstream ss;
        ss << std::setprecision(12) << value;
        return ss.str();
    }

    static std::string decimal_to_string(Decimal d, int min_frac = 0) {
        int64_t units = d.units;
        bool neg = units < 0;
        if (neg) units = -units;
        int64_t whole = units / Decimal::SCALE_FACTOR;
        int64_t frac = units % Decimal::SCALE_FACTOR;

        std::ostringstream ss;
        if (neg) ss << '-';
        ss << whole;
        if (frac != 0 || min_frac > 0) {
            std::ostringstream fs;
            fs << std::setw(6) << std::setfill('0') << frac;
            std::string frac_text = fs.str();
            while (static_cast<int>(frac_text.size()) > min_frac && !frac_text.empty() && frac_text.back() == '0') {
                frac_text.pop_back();
            }
            ss << '.' << frac_text;
        }
        return ss.str();
    }

    static std::string tensor_to_string(const Tensor& t) {
        std::ostringstream ss;
        if (t.shape.size() <= 1) {
            ss << '[';
            for (std::size_t i = 0; i < t.data.size(); ++i) {
                if (i) ss << ", ";
                ss << double_to_string(t.data[i]);
            }
            ss << ']';
            return ss.str();
        }
        ss << "Tensor(shape=[";
        for (std::size_t i = 0; i < t.shape.size(); ++i) {
            if (i) ss << ", ";
            ss << t.shape[i];
        }
        ss << "], data=[";
        for (std::size_t i = 0; i < t.data.size(); ++i) {
            if (i) ss << ", ";
            ss << double_to_string(t.data[i]);
        }
        ss << "])";
        return ss.str();
    }

    static std::string value_to_string(const Value& v) {
        if (std::holds_alternative<int64_t>(v))     return std::to_string(std::get<int64_t>(v));
        if (std::holds_alternative<double>(v))      return double_to_string(std::get<double>(v));
        if (std::holds_alternative<bool>(v))        return std::get<bool>(v) ? "true" : "false";
        if (std::holds_alternative<Decimal>(v))     return decimal_to_string(std::get<Decimal>(v));
        if (std::holds_alternative<Money>(v)) {
            const Money& m = std::get<Money>(v);
            return m.currency + " " + decimal_to_string(m.amount, 2);
        }
        if (std::holds_alternative<Tensor>(v))      return tensor_to_string(std::get<Tensor>(v));
        if (std::holds_alternative<ListPtr>(v)) {
            const auto& lp = std::get<ListPtr>(v);
            if (!lp) return "[]";
            std::string s = "[";
            bool first = true;
            for (const auto& item : lp->items) {
                if (!first) s += ", ";
                first = false;
                auto vp = std::static_pointer_cast<Value>(item);
                s += value_to_string(*vp);
            }
            s += "]";
            return s;
        }
        if (std::holds_alternative<DictPtr>(v)) {
            const auto& dp = std::get<DictPtr>(v);
            if (!dp) return "{}";
            std::string s = "{";
            bool first = true;
            for (const auto& [k, vptr] : dp->entries) {
                if (!first) s += ", ";
                first = false;
                s += k + ": ";
                // Downcast the type-erased void* back to Value.
                auto vp = std::static_pointer_cast<Value>(vptr);
                s += value_to_string(*vp);
            }
            s += "}";
            return s;
        }
        // zynta_db_query returns an Array of Dicts (one per row). The
        // runtime packs the array as a ValuePtr with kind=Array. We
        // don't store the array in the Value variant directly; instead
        // we expose a small wrapper that hands the data back to the
        // zynta server (which knows how to serialize it). The interpreter
        // never sees the Array kind in user code — it's an
        // implementation detail of the zynta<->novis bridge.
        // We render it as the size for now (a placeholder that lets the
        // e2e test work). The real JSON serialization happens on the
        // C++ side before we reach this function.
        // The std::variant doesn't have an Array alternative yet, so
        // we fall through to the default branch below.
        (void)v;
        if (std::holds_alternative<std::shared_ptr<UserFunction>>(v)) return "<function>";
        return std::get<std::string>(v);
    }
};

// Pull in the zynta runtime header at the very end so the
// from_zynta/to_zynta bridges (which reference novis::Value,
// ::Evaluator, etc.) see the fully-defined types. The C-linkage shim
// declarations above are sufficient for the call_* methods; this
// include adds the from_zynta/to_zynta helpers that the DB call sites
// use to convert between zynta::ValuePtr and ::Value.
#ifdef NOVIS_HAS_ZYNTA
#include "zynta_runtime.h"
#endif
