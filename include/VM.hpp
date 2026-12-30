/**
 * @file VM.hpp
 * @brief Bytecode virtual machine for the Rhodesia language.
 *
 * The VM executes compiled Chunk objects produced by the Compiler.  It uses a
 * value stack, a call-frame stack, a try-frame stack, and a separate iterator
 * stack for for-loop support.
 *
 * RhoFunction objects that carry compiled bytecode store a shared_ptr<Chunk>
 * via the existing bodyNode_ field (as a shared_ptr<void> that actually points
 * to a Chunk) and a vector of captured RhoValues in the closure_ map under the
 * synthetic keys "__upvalue_0", "__upvalue_1", … .  The helpers compiledChunk()
 * and upvalues() below encapsulate those conventions so the rest of the VM does
 * not need to know the encoding.
 */

#pragma once
#ifndef RHODESIA_VM_HPP
#define RHODESIA_VM_HPP

#include "Bytecode.hpp"
#include "RhoValue.hpp"
#include "Builtins.hpp"
#include "Error.hpp"
#include "Evaluator.hpp"

#include <Eigen/Dense>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace Rhodesia {


// VMError


class VMError : public std::runtime_error {
public:
    explicit VMError(const std::string& msg)
        : std::runtime_error("VMError: " + msg) {}
};


// Helpers to work with compiled RhoFunction objects
//
// Convention used by the Compiler (and expected by the VM):
//   - A "compiled" RhoFunction has its bodyNode_ pointing to a Chunk
//     (wrapped in a no-op-deleter shared_ptr<void>).
//   - Captured upvalues are stored as a std::vector<RhoValue> pointed to by
//     a shared_ptr stored at key "__upvalue_vec__" in the closure_ map as a
//     native-function wrapper around the vector.
//
// Because modifying RhoValue.hpp is out of scope here we expose two free
// functions that encapsulate the encoding:
//
//   compiledChunk(f)  -> shared_ptr<Chunk> or nullptr
//   upvalues(f)       -> vector<RhoValue>&  (mutable reference)
//   setUpvalues(f, v) -> store a vector of upvalues into f
//   isCompiled(f)     -> true if f carries bytecode


/**
 * @brief A small box that lets us store a mutable vector<RhoValue> as a
 *        native-function-like closure entry inside RhoFunction.
 *
 * We allocate one UpvalueBox per compiled closure and store a shared_ptr to
 * it inside a thin NativeFunc wrapper so the shared_ptr keeps it alive as long
 * as any RhoFunction referencing it exists.
 */
struct UpvalueBox {
    std::vector<RhoValue> values;
};

/** Shared null value: avoids a heap allocation per local slot / per null push. */
inline const RhoValue& nullValue() {
    static const RhoValue v{std::make_shared<RhoNull>()};
    return v;
}


// Global registry for UpvalueBox objects (keyed by a monotonically
// increasing ID stored in the RhoFunction closure as "__upvalue_id__").


namespace detail {

inline std::unordered_map<int64_t, std::shared_ptr<UpvalueBox>>& upvalueRegistry() {
    static std::unordered_map<int64_t, std::shared_ptr<UpvalueBox>> reg;
    return reg;
}

inline int64_t nextUpvalueId() {
    static int64_t counter = 1;
    return counter++;
}

} // namespace detail

/**
 * @brief Create a compiled RhoFunction from a Chunk and an upvalue vector.
 *
 * This is called by MAKE_CLOSURE in the VM.
 *
 * @param chunk        The compiled chunk (function body).
 * @param upvalues     Initial captured upvalues (may be empty).
 * @return             A new RhoFunction carrying the chunk and upvalues.
 */
inline std::shared_ptr<RhoFunction> makeCompiledFunction(
    std::shared_ptr<Chunk> chunk,
    std::vector<RhoValue> upvalues)
{
    // Box the upvalues in the registry.
    int64_t uid = detail::nextUpvalueId();
    auto box = std::make_shared<UpvalueBox>();
    box->values = std::move(upvalues);
    detail::upvalueRegistry()[uid] = box;

    // Build a closure map that marks this function as compiled.
    std::unordered_map<std::string, RhoValue> cl;
    cl["__compiled__"] = int64_t(1);
    cl["__upvalue_id__"] = uid;

    // Build parameter name list from chunk arity.
    std::vector<std::string> params;
    params.reserve(static_cast<size_t>(chunk->arity));
    for (int i = 0; i < chunk->arity; ++i) {
        params.push_back("__p" + std::to_string(i));
    }

    // Wrap the Chunk pointer as a shared_ptr<void> with no-op deleter so
    // the Chunk's actual shared_ptr (owned by the constant pool) keeps it
    // alive independently.
    std::shared_ptr<void> bodyVoid(chunk, static_cast<void*>(chunk.get()));

    auto fn = std::make_shared<RhoFunction>(std::move(params), std::move(bodyVoid),
                                            false, std::move(cl));
    fn->vmChunk = chunk.get();
    fn->vmUpvalueBox = box.get();  // registry keeps the box alive forever
    return fn;
}

/**
 * @brief Check whether a RhoFunction carries bytecode.
 */
inline bool isCompiledFunction(const RhoFunction& f) {
    return f.closure().count("__compiled__") != 0;
}

/**
 * @brief Retrieve the Chunk of a compiled RhoFunction.  Returns nullptr if
 *        the function is not compiled.
 */
inline std::shared_ptr<Chunk> compiledChunk(const RhoFunction& f) {
    if (!isCompiledFunction(f)) return nullptr;
    void* raw = f.body().get();
    if (!raw) return nullptr;
    return std::shared_ptr<Chunk>(f.body(), static_cast<Chunk*>(raw));
}

/**
 * @brief Return the UpvalueBox for a compiled RhoFunction, or nullptr.
 */
inline UpvalueBox* upvalueBoxRaw(const RhoFunction& f);  // defined below

inline std::shared_ptr<UpvalueBox> upvalueBoxOf(const RhoFunction& f) {
    const auto& cl = f.closure();
    auto it = cl.find("__upvalue_id__");
    if (it == cl.end()) return nullptr;
    if (!std::holds_alternative<int64_t>(it->second)) return nullptr;
    int64_t uid = std::get<int64_t>(it->second);
    auto& reg = detail::upvalueRegistry();
    auto rit = reg.find(uid);
    if (rit == reg.end()) return nullptr;
    return rit->second;
}


/** Cached raw box pointer (set by makeCompiledFunction); registry lookup otherwise. */
inline UpvalueBox* upvalueBoxRaw(const RhoFunction& f) {
    if (f.vmUpvalueBox) return static_cast<UpvalueBox*>(f.vmUpvalueBox);
    auto box = upvalueBoxOf(f);
    f.vmUpvalueBox = box.get();  // registry keeps it alive
    return box.get();
}


// ValueStack

/**
 * The operand stack. Same interface as the std::vector<RhoValue> it replaces,
 * except that destroying a scalar is free: std::variant's destructor goes
 * through a jump table even for ints, which dominated call-heavy code.
 * Alternatives 0..9 (the integer types, double and bool) are trivially destructible.
 */
class ValueStack {
public:
    ValueStack() = default;
    ValueStack(const ValueStack&) = delete;
    ValueStack& operator=(const ValueStack&) = delete;
    ~ValueStack() { clear(); ::operator delete(data_); }

    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    RhoValue& operator[](size_t i) { return data_[i]; }
    RhoValue& back() { return data_[size_ - 1]; }
    RhoValue* begin() { return data_; }
    RhoValue* end() { return data_ + size_; }

    void reserve(size_t n) { if (n > cap_) grow(n); }

    template <class... A>
    void emplace_back(A&&... a) {
        if (size_ == cap_) {                 // args may alias an element: build first, then grow
            RhoValue tmp(std::forward<A>(a)...);
            grow(cap_ ? cap_ * 2 : 1024);
            ::new (data_ + size_++) RhoValue(std::move(tmp));
            return;
        }
        ::new (data_ + size_++) RhoValue(std::forward<A>(a)...);
    }
    void push_back(RhoValue v) { emplace_back(std::move(v)); }

    void pop_back() { destroy(data_[--size_]); }

    void resize(size_t n, const RhoValue& fill = RhoValue{}) {
        while (size_ > n) pop_back();
        if (n > size_) {
            reserve(n);
            while (size_ < n) ::new (data_ + size_++) RhoValue(fill);
        }
    }
    void clear() { resize(0); }

    static void destroy(RhoValue& v) { if (v.index() > 9) v.~RhoValue(); }

private:
    void grow(size_t n) {
        auto* nd = static_cast<RhoValue*>(::operator new(n * sizeof(RhoValue)));
        for (size_t i = 0; i < size_; ++i) {
            ::new (nd + i) RhoValue(std::move(data_[i]));
            destroy(data_[i]);
        }
        ::operator delete(data_);
        data_ = nd;
        cap_ = n;
    }

    RhoValue* data_ = nullptr;
    size_t    size_ = 0, cap_ = 0;
};

/** Overwrite a value with a scalar; skips the destructor when the old value is a scalar too. */
template <class T>
inline void setScalar(RhoValue& dst, T v) {
    if (dst.index() <= 9) std::construct_at(&dst, std::in_place_type<T>, v);
    else dst.emplace<T>(v);
}


// CallFrame


struct CallFrame {
    Chunk*                    chunk;    ///< Currently executing chunk (kept alive by closure / run() arg)
    const Instruction*        code;     ///< chunk->code.data(), cached for fetch()
    size_t                    ip;       ///< Instruction pointer (index into code)
    size_t                    bp;       ///< Base pointer: index of arg0 on stack_
    RhoFunction*              closure;  ///< Current closure (nullptr for top-level); kept alive by the callee slot bp-1
    size_t                    iterDepth = 0; ///< iterStack_.size() on entry
    size_t                    tryDepth  = 0; ///< tryStack_.size() on entry
    size_t                    usingDepth = 0; ///< usings_.size() on entry
};


// TryFrame


struct TryFrame {
    int32_t catchTarget;  ///< Absolute instruction index of the catch handler
    size_t  stackDepth;   ///< stack_.size() to restore on exception
    size_t  frameDepth;   ///< frames_.size() to restore on exception
    size_t  iterDepth;    ///< iterStack_.size() to restore on exception
    size_t  usingDepth;   ///< usings_.size() to restore on exception
    std::string catchVar; ///< (informational; actual binding done by CATCH_BIND)
};


// VM


class VM {
public:
    VM() = default;

    /** An error nobody caught still closes the open `using` resources. */
    ~VM() { closeUsings(0); }

    
    // Public API
    

    /**
     * @brief Execute a top-level chunk and return the final value.
     *
     * The main chunk is treated like a function with arity 0.  After execution
     * the return value (or null if the stack is empty) is returned.
     */
    RhoValue run(std::shared_ptr<Chunk> mainChunk) {
        stack_.clear();
        stack_.reserve(1u << 14);
        frames_.reserve(256);
        frames_.clear();
        tryStack_.clear();
        iterStack_.clear();
        usings_.clear();

        // Reserve locals for the main chunk.
        size_t numLocals = static_cast<size_t>(mainChunk->numLocals);
        stack_.resize(numLocals, nullValue());

        frames_.push_back(CallFrame{
            mainChunk.get(),
            mainChunk->code.data(),
            /*ip=*/0,
            /*bp=*/0,
            /*closure=*/nullptr
        });

        return concurrency::runProgram(forker(), caller(), [this] { return execute(); });
    }

private:
    /** State shared with the VMs of the threads started by this program. */
    struct Globals {
        std::unordered_map<std::string, RhoValue> values;
        std::vector<RhoValue> graveyard;  ///< overwritten global functions, kept alive
    };

    VM(std::shared_ptr<Globals> state, std::shared_ptr<Evaluator> evaluator)
        : state_(std::move(state)), evaluator_(std::move(evaluator)) {
        stack_.reserve(1u << 14);
        frames_.reserve(256);
    }

    concurrency::Caller caller() {
        return [this](const RhoValue& fn, const std::vector<RhoValue>& args) {
            return callValue(fn, args);
        };
    }

    concurrency::Forker forker() {
        return [this](const RhoValue& fn, std::vector<RhoValue> args) -> concurrency::Task {
            evaluator();  // built here so the threads share it
            std::shared_ptr<VM> child(new VM(state_, evaluator_));
            return [child, fn, args = std::move(args)] {
                concurrency::forker = child->forker();
                concurrency::caller = child->caller();
                child->callValue(fn, args);
            };
        };
    }

    
    // VM state
    
    ValueStack                               stack_;
    std::vector<CallFrame>                   frames_;
    std::vector<TryFrame>                    tryStack_;
    std::shared_ptr<Globals>                 state_ = std::make_shared<Globals>();
    std::unordered_map<std::string, RhoValue>& globals_ = state_->values;
    std::vector<std::shared_ptr<RhoIterator>> iterStack_;
    std::vector<RhoValue>                    usings_;  ///< resources of the open `using` blocks
    std::vector<RhoValue>&                   graveyard_ = state_->graveyard;
    std::vector<RhoValue>                    argBuf_;  ///< reused arg vector for builtin calls
    std::shared_ptr<Evaluator>               evaluator_;
    size_t                                   returnDepth_ = 0;  ///< frame depth at which RETURN leaves execute()
    const std::string*                       pendingKw_ = nullptr;  ///< set by KW_NAMES for the next call

    
    // Stack helpers
    

    void push(RhoValue v) {
        stack_.push_back(std::move(v));
    }

    RhoValue pop() {
        if (stack_.empty()) {
            throw VMError("Stack underflow");
        }
        RhoValue v = std::move(stack_.back());
        stack_.pop_back();
        return v;
    }

    RhoValue& peek(int dist = 0) {
        if (static_cast<int>(stack_.size()) <= dist) {
            throw VMError("Stack peek out of bounds");
        }
        return stack_[stack_.size() - 1 - static_cast<size_t>(dist)];
    }

    
    // Frame helpers
    

    CallFrame& frame() {
        return frames_.back();
    }

    Chunk& chunk() {
        return *frames_.back().chunk;
    }

    /** Fetch the current instruction and advance ip. */
    Instruction fetch() {
        // shortcut: no bounds check; the Compiler terminates every chunk with
        // HALT / RETURN. Re-add the check if hand-built chunks are ever run.
        CallFrame& cf = frames_.back();
        return cf.code[cf.ip++];
    }

    
    // isTruthy
    

    /** push(copy) with a no-visit fast path for the two hot scalar types. */
    void pushCopy(const RhoValue& v) {
        if (const auto* i = std::get_if<int64_t>(&v))
            stack_.emplace_back(std::in_place_type<int64_t>, *i);
        else if (const auto* d = std::get_if<double>(&v))
            stack_.emplace_back(std::in_place_type<double>, *d);
        else
            stack_.push_back(v);
    }

    template <Opcode Op, class T>
    static bool compare(T x, T y) {
        if constexpr (Op == Opcode::EQ) return x == y;
        else if constexpr (Op == Opcode::NE) return x != y;
        else if constexpr (Op == Opcode::LT) return x <  y;
        else if constexpr (Op == Opcode::GT) return x >  y;
        else if constexpr (Op == Opcode::LE) return x <= y;
        else return x >= y;
    }

    /**
     * l = l Op r for int64/double operands. Returns false, leaving l untouched,
     * for the generic path: other types, and zero divisors so that the Evaluator
     * raises the error.
     */
    template <Opcode Op>
    static bool scalarOp(RhoValue& l, const RhoValue& r) {
        const auto* li = std::get_if<int64_t>(&l);
        const auto* ri = std::get_if<int64_t>(&r);
        if (li && ri) {
            const int64_t x = *li, y = *ri;
            if constexpr (Op == Opcode::ADD) setScalar<int64_t>(l, x + y);
            else if constexpr (Op == Opcode::SUB) setScalar<int64_t>(l, x - y);
            else if constexpr (Op == Opcode::MUL) setScalar<int64_t>(l, x * y);
            else if constexpr (Op == Opcode::DIV) {  // `/` is always float64
                if (y == 0) return false;
                setScalar<double>(l, static_cast<double>(x) / static_cast<double>(y));
            } else if constexpr (Op == Opcode::MOD) {  // y == -1 excluded: INT64_MIN % -1 overflows
                if (y == 0 || y == -1) return false;
                setScalar<int64_t>(l, x % y);
            } else {
                setScalar<bool>(l, compare<Op>(x, y));
            }
            return true;
        }
        if constexpr (Op == Opcode::MOD) {
            return false;
        } else {
            const auto* ld = std::get_if<double>(&l);
            const auto* rd = std::get_if<double>(&r);
            if (!((ld || li) && (rd || ri) && (ld || rd))) return false;
            const double x = ld ? *ld : static_cast<double>(*li);
            const double y = rd ? *rd : static_cast<double>(*ri);
            if constexpr (Op == Opcode::ADD) setScalar<double>(l, x + y);
            else if constexpr (Op == Opcode::SUB) setScalar<double>(l, x - y);
            else if constexpr (Op == Opcode::MUL) setScalar<double>(l, x * y);
            else if constexpr (Op == Opcode::DIV) {
                if (y == 0.0) return false;
                setScalar<double>(l, x / y);
            } else {
                setScalar<bool>(l, compare<Op>(x, y));
            }
            return true;
        }
    }

    /** holds = l Op r without building a value, for int64/double operands. */
    template <Opcode Op>
    static bool scalarCompare(const RhoValue& l, const RhoValue& r, bool& holds) {
        const auto* li = std::get_if<int64_t>(&l);
        const auto* ri = std::get_if<int64_t>(&r);
        if (li && ri) {
            holds = compare<Op>(*li, *ri);
            return true;
        }
        const auto* ld = std::get_if<double>(&l);
        const auto* rd = std::get_if<double>(&r);
        if (!((ld || li) && (rd || ri) && (ld || rd))) return false;
        holds = compare<Op>(ld ? *ld : static_cast<double>(*li),
                            rd ? *rd : static_cast<double>(*ri));
        return true;
    }

    /** x = x Op k without loading x, with the checks of the LOAD / Op / STORE it replaces. */
    template <Opcode Op>
    void updateInPlace(RhoValue& x, const RhoValue& k, RhoType want, int32_t nameIdx) {
        if (std::holds_alternative<int64_t>(k)) {
            if ((want == RhoType::Unknown || want == RhoType::Int) && std::holds_alternative<int64_t>(x)) {
                scalarOp<Op>(x, k);
                return;
            }
        }
        if ((want == RhoType::Unknown || want == RhoType::Float64) && std::holds_alternative<double>(x) &&
            scalarOp<Op>(x, k))
            return;
        RhoValue result = applyBinaryOp(Op, x, k);
        if (want != RhoType::Unknown)
            checkAssignType(want, result, chunk().names[static_cast<size_t>(nameIdx)]);
        retireFunction(x);
        x = std::move(result);
    }

    template <Opcode Op>
    void updateGlobal(int32_t operand, const RhoValue& k, int32_t nameIdx) {
        const size_t index = static_cast<size_t>(operand & 0xFFFFF);
        RhoValue* slot = globalSlot(chunk(), index, false);
        if (!slot) {
            const CallFrame& cf = frames_.back();  // ip is past the NOP, which has the variable's location
            throw RuntimeError::undefinedVariable(chunk().names[index], cf.chunk->locs[cf.ip - 1]);
        }
        updateInPlace<Op>(*slot, k, static_cast<RhoType>(operand >> 20), nameIdx);
    }

    /** Generic path of a binary operator on the two top stack values. */
    void slowBinary(Opcode op) {
        RhoValue right = pop();
        RhoValue left  = pop();
        push(applyBinaryOp(op, left, right));
    }

    /**
     * CALL_GLOBAL runs a global function without owning it, so an overwritten
     * function is parked here instead of freed (it may still be on the call stack).
     */
    void retireFunction(const RhoValue& old) {
        if (std::holds_alternative<std::shared_ptr<RhoFunction>>(old)) graveyard_.push_back(old);
    }

    /** Same rule as SymbolTable::assign: the new value's type must equal the declared one. */
    static void checkAssignType(RhoType want, const RhoValue& v, const std::string& name) {
        if (want == RhoType::Int     && std::holds_alternative<int64_t>(v)) return;
        if (want == RhoType::Float64 && std::holds_alternative<double>(v))  return;
        RhoType got = getValueType(v);
        if (got != want)
            throw TypeError::expectedType("Assignment to '" + name + "'", want, got);
    }

    /** *dst = pop(), with straight-line code for the hot scalar types. */
    void popInto(RhoValue& dst) {
        RhoValue& src = stack_.back();
        if (const auto* i = std::get_if<int64_t>(&src)) {
            if (auto* d = std::get_if<int64_t>(&dst)) *d = *i; else setScalar<int64_t>(dst, *i);
        } else if (const auto* x = std::get_if<double>(&src)) {
            if (auto* d = std::get_if<double>(&dst)) *d = *x; else setScalar<double>(dst, *x);
        } else {
            dst = std::move(src);
        }
        stack_.pop_back();
    }

    /** Pop the top value and return its truthiness (bool fast path). */
    bool popTruthy() {
        if (stack_.empty()) throw VMError("Stack underflow");
        const RhoValue& v = stack_.back();
        bool t = std::holds_alternative<bool>(v) ? std::get<bool>(v) : isTruthy(v);
        stack_.pop_back();
        return t;
    }

    /** Slot of a global in globals_, cached per chunk name index. nullptr if undefined. */
    RhoValue* globalSlot(Chunk& c, size_t nameIdx, bool create) {
        if (nameIdx >= c.names.size())
            throw VMError("global name index out of range");
        if (c.globalCache.size() != c.names.size())
            c.globalCache.assign(c.names.size(), nullptr);
        RhoValue*& slot = c.globalCache[nameIdx];
        if (!slot) {
            const std::string& name = c.names[nameIdx];
            if (create) {
                slot = &globals_[name];
            } else {
                auto it = globals_.find(name);
                if (it == globals_.end()) return nullptr;
                slot = &it->second;  // unordered_map nodes are address-stable
            }
        }
        return slot;
    }

    /** Variable addressed by an INDEX_*_VAR operand. */
    RhoValue& variableRef(int32_t operand) {
        const auto kind = static_cast<VarKind>(operand >> 28);
        const size_t index = static_cast<size_t>(operand & 0xFFFFFF);
        if (kind == VarKind::Local) {
            const size_t slot = frame().bp + index;
            if (slot >= stack_.size()) throw VMError("indexed local: slot out of range");
            return stack_[slot];
        }
        if (kind == VarKind::Upvalue) {
            if (!frame().closure) throw VMError("indexed upvalue: no active closure");
            auto* box = upvalueBoxRaw(*frame().closure);
            if (!box || index >= box->values.size())
                throw VMError("indexed upvalue: index out of range");
            return box->values[index];
        }
        RhoValue* slot = globalSlot(chunk(), index, false);
        if (!slot) throw RuntimeError::undefinedVariable(chunk().names[index], currentLoc());
        return *slot;
    }

    /** Element of a vec or mat for in-range integer indices, nullptr otherwise. */
    static double* elementPtr(RhoValue& target, const RhoValue* idx, size_t dims) {
        const auto* i = std::get_if<int64_t>(&idx[0]);
        if (!i || *i < 0) return nullptr;
        if (dims == 1) {
            auto* vec = rhoGetIf<Eigen::VectorXd>(&target);
            return vec && *i < vec->size() ? &(*vec)(*i) : nullptr;
        }
        const auto* j = std::get_if<int64_t>(&idx[1]);
        auto* mat = rhoGetIf<Eigen::MatrixXd>(&target);
        if (!j || *j < 0 || !mat || *i >= mat->rows() || *j >= mat->cols()) return nullptr;
        return &(*mat)(*i, *j);
    }

    void indexGetVar(int32_t operand) {
        const size_t dims = static_cast<size_t>((operand >> 24) & 0xF);
        if (stack_.size() < dims) throw VMError("Stack underflow");
        RhoValue& target = variableRef(operand);
        const RhoValue* idx = &stack_[stack_.size() - dims];

        if (const double* element = elementPtr(target, idx, dims)) {
            const double value = *element;
            if (dims == 2) stack_.pop_back();
            setScalar<double>(stack_.back(), value);  // reuses the slot of the index
            return;
        }
        // Maps, arrays, tuples and every error message.
        RhoValue result = evaluator().vmIndexGet(target, std::vector<RhoValue>(idx, idx + dims),
                                                 currentLoc());
        for (size_t k = 0; k < dims; ++k) stack_.pop_back();
        push(std::move(result));
    }

    void indexSetVar(int32_t operand) {
        const size_t dims = static_cast<size_t>((operand >> 24) & 0xF);
        if (stack_.size() < dims + 1) throw VMError("Stack underflow");
        RhoValue& target = variableRef(operand);
        const RhoValue* idx = &stack_[stack_.size() - dims - 1];
        const RhoValue& value = stack_.back();

        double* element = elementPtr(target, idx, dims);
        const auto* real = std::get_if<double>(&value);
        const auto* integer = std::get_if<int64_t>(&value);
        if (element && (real || integer)) {
            *element = real ? *real : static_cast<double>(*integer);
        } else {
            RhoValue updated = evaluator().vmIndexSet(
                target, std::vector<RhoValue>(idx, idx + dims), value, currentLoc());
            target = std::move(updated);
        }
        for (size_t k = 0; k <= dims; ++k) stack_.pop_back();
    }

    void appendVar(int32_t operand) {
        const size_t count = static_cast<size_t>((operand >> 24) & 0xF);
        if (stack_.size() < count) throw VMError("Stack underflow");
        RhoValue& target = variableRef(operand);
        const size_t first = stack_.size() - count;

        auto* text = rhoGetIf<std::string>(&target);
        bool allStrings = text != nullptr;
        for (size_t i = first; allStrings && i < stack_.size(); ++i)
            allStrings = rhoHolds<std::string>(stack_[i]);

        if (allStrings) {
            for (size_t i = first; i < stack_.size(); ++i) text->append(rhoGet<std::string>(stack_[i]));
        } else {  // string.concat raises its own error
            std::vector<RhoValue> args{target};
            for (size_t i = first; i < stack_.size(); ++i) args.push_back(stack_[i]);
            target = Builtins::instance().callModule("string", "concat", args, currentLoc());
        }
        stack_.resize(first);
    }

    /** Cached builtin (module == nullptr-name) or module-function pointer for a names[] index. */
    const BuiltinFunc* cachedCallable(Chunk& c, size_t nameIdx, bool isModule) {
        if (c.callCache.size() != c.names.size())
            c.callCache.assign(c.names.size(), nullptr);
        const void*& slot = c.callCache[nameIdx];
        if (!slot) {
            const std::string& full = c.names[nameIdx];
            const BuiltinFunc* fn = nullptr;
            if (isModule) {
                auto [modName, funcName] = splitDot(full);
                if (!funcName.empty())
                    fn = Builtins::instance().findModuleFunction(modName, funcName);
            } else {
                fn = Builtins::instance().findFunction(full);
            }
            slot = fn;  // stays null (and re-resolved) if not found, so the slow path reports the error
        }
        return static_cast<const BuiltinFunc*>(slot);
    }

    bool isTruthy(const RhoValue& value) const {
        return rhoVisit([](const auto& arg) -> bool {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, bool>)
                return arg;
            else if constexpr (std::is_same_v<T, int64_t>)
                return arg != int64_t(0);
            else if constexpr (std::is_same_v<T, int8_t>)
                return arg != int8_t(0);
            else if constexpr (std::is_same_v<T, int16_t>)
                return arg != int16_t(0);
            else if constexpr (std::is_same_v<T, int32_t>)
                return arg != int32_t(0);
            else if constexpr (std::is_same_v<T, uint8_t>)
                return arg != uint8_t(0);
            else if constexpr (std::is_same_v<T, uint16_t>)
                return arg != uint16_t(0);
            else if constexpr (std::is_same_v<T, uint32_t>)
                return arg != uint32_t(0);
            else if constexpr (std::is_same_v<T, uint64_t>)
                return arg != uint64_t(0);
            else if constexpr (std::is_same_v<T, double>)
                return arg != 0.0;
            else if constexpr (std::is_same_v<T, std::string>)
                return !arg.empty();
            else if constexpr (std::is_same_v<T, std::shared_ptr<RhoNull>>)
                return false;
            else
                return true; // vectors, matrices, collections, functions -> truthy
        }, value);
    }

    
    // applyBinaryOp
    

    RhoValue applyBinaryOp(Opcode op, const RhoValue& left, const RhoValue& right) {
        BinaryOp bop;
        switch (op) {
            case Opcode::ADD: bop = BinaryOp::Add; break;
            case Opcode::SUB: bop = BinaryOp::Sub; break;
            case Opcode::MUL: bop = BinaryOp::Mul; break;
            case Opcode::DIV: bop = BinaryOp::Div; break;
            case Opcode::MOD: bop = BinaryOp::Mod; break;
            case Opcode::EQ:  bop = BinaryOp::Eq;  break;
            case Opcode::NE:  bop = BinaryOp::Ne;  break;
            case Opcode::LT:  bop = BinaryOp::Lt;  break;
            case Opcode::GT:  bop = BinaryOp::Gt;  break;
            case Opcode::LE:  bop = BinaryOp::Le;  break;
            case Opcode::GE:  bop = BinaryOp::Ge;  break;
            case Opcode::BIT_AND: bop = BinaryOp::BitAnd; break;
            case Opcode::BIT_OR:  bop = BinaryOp::BitOr;  break;
            case Opcode::BIT_XOR: bop = BinaryOp::BitXor; break;
            case Opcode::SHL: bop = BinaryOp::Shl; break;
            case Opcode::SHR: bop = BinaryOp::Shr; break;
            default: throw VMError("Unknown binary opcode in applyBinaryOp");
        }
        return evaluator().vmBinaryOp(bop, left, right, currentLoc());
    }

    /**
     * Call a builtin / module function whose call site used keyword arguments.
     * `namesCsv` has one comma-separated entry per argument (empty = positional);
     * Builtins::resolveArgs does the name -> position mapping, so semantics match
     * the Evaluator exactly.
     */
    RhoValue callWithNames(const std::string& fullName, bool isModule,
                           const std::string& namesCsv, std::vector<RhoValue>& vals) {
        static const auto dummy = std::make_shared<NullLiteralNode>();
        std::vector<CallArg> callArgs;
        size_t start = 0;
        for (size_t i = 0; i <= namesCsv.size(); ++i) {
            if (i == namesCsv.size() || namesCsv[i] == ',') {
                callArgs.emplace_back(namesCsv.substr(start, i - start), dummy);
                start = i + 1;
            }
        }
        if (callArgs.size() != vals.size())
            throw VMError("keyword argument bookkeeping mismatch");
        size_t next = 0;
        ArgEvaluator evalArg = [&](ExprNode&) { return vals[next++]; };
        if (!isModule)
            return Builtins::instance().call(fullName, callArgs, evalArg);
        auto [modName, funcName] = splitDot(fullName);
        return Builtins::instance().callModule(modName, funcName, callArgs, evalArg);
    }

    /**
     * Call any function value from C++ (used by .map and similar), running a
     * nested dispatch loop for bytecode functions until that call returns.
     * Errors caught by a try outside the call leave it as C++ exceptions.
     */
    RhoValue callValue(const RhoValue& fn, const std::vector<RhoValue>& args) {
        size_t depth = frames_.size();
        push(fn);
        for (const auto& a : args) push(a);
        callFunction(stack_[stack_.size() - args.size() - 1], static_cast<int>(args.size()));
        if (frames_.size() == depth) return pop();  // native: result already pushed
        size_t saved = returnDepth_;
        returnDepth_ = depth;
        try {
            RhoValue r = execute();
            returnDepth_ = saved;
            return r;
        } catch (...) {
            returnDepth_ = saved;
            throw;
        }
    }

    /** arr/vec/mat .map(fn): apply fn to every element, as Evaluator::applyVecMap does. */
    RhoValue vecMap(const RhoValue& recv, const RhoValue& fn) {
        if (std::holds_alternative<std::shared_ptr<RhoArray>>(recv))
            return Builtins::instance().callModule("array", "map", std::vector<RhoValue>{recv, fn});
        if (const auto* v = rhoGetIf<Eigen::VectorXd>(&recv)) {
            Eigen::VectorXd out(v->size());
            for (Eigen::Index i = 0; i < v->size(); ++i)
                out(i) = toDouble(callValue(fn, {RhoValue{(*v)(i)}}));
            return out;
        }
        const auto& m = rhoGet<Eigen::MatrixXd>(recv);
        Eigen::MatrixXd out(m.rows(), m.cols());
        for (Eigen::Index i = 0; i < m.rows(); ++i)
            for (Eigen::Index j = 0; j < m.cols(); ++j)
                out(i, j) = toDouble(callValue(fn, {RhoValue{m(i, j)}}));
        return out;
    }

    /** Source position of the instruction being executed (for error messages). */
    SourceLocation currentLoc() const {
        const CallFrame& cf = frames_.back();
        size_t i = cf.ip > 0 ? cf.ip - 1 : 0;
        return i < cf.chunk->locs.size() ? cf.chunk->locs[i] : SourceLocation{};
    }

    /** Slow-path operator semantics live in the Evaluator; built on first use. */
    Evaluator& evaluator() {
        if (!evaluator_) evaluator_ = std::make_shared<Evaluator>();
        return *evaluator_;
    }

    
    // COERCE helper
    

    RhoValue coerceValue(const RhoValue& val, RhoType target) {
        RhoType src = getValueType(val);
        if (src == target) return val;

        const auto mismatch = [&] {
            return TypeError(typeToString(src) + " cannot be assigned to " + typeToString(target),
                             currentLoc());
        };
        // toInt / toDouble only take numbers; bool and string keep converting anything.
        const bool number = isScalar(val) && !std::holds_alternative<bool>(val);
        if (!number && target != RhoType::Bool && target != RhoType::String) throw mismatch();

        switch (target) {
        case RhoType::Int:     return static_cast<int64_t>(toInt(val));
        case RhoType::Int8:    return static_cast<int8_t>(toInt(val));
        case RhoType::Int16:   return static_cast<int16_t>(toInt(val));
        case RhoType::Int32:   return static_cast<int32_t>(toInt(val));
        case RhoType::UInt8:
        case RhoType::Byte:    return static_cast<uint8_t>(toInt(val));
        case RhoType::UInt16:  return static_cast<uint16_t>(toInt(val));
        case RhoType::UInt32:  return static_cast<uint32_t>(toInt(val));
        case RhoType::UInt64:  return static_cast<uint64_t>(toInt(val));
        case RhoType::Float64: return toDouble(val);
        case RhoType::Bool:    return isTruthy(val);
        case RhoType::String:  return valueToString(val);
        default:
            throw mismatch();
        }
    }

    
    // callFunction — set up a new CallFrame for a compiled RhoFunction
    

    /**
     * @brief Set up a new call frame.
     *
     * Before this is called the stack looks like:
     *   ... [callee] [arg0] [arg1] ... [argN-1]
     * where argc == N.
     *
     * After this call the stack looks like:
     *   ... [arg0] [arg1] ... [argN-1] [local_N] ... [local_numLocals-1]
     * and a new CallFrame has been pushed.  The return value will be pushed
     * on top of the stack by RETURN/RETURN_NULL after popping the frame.
     */
    void callFunction(const RhoValue& calleeVal, int argc) {
        const auto* fp = std::get_if<std::shared_ptr<RhoFunction>>(&calleeVal);
        if (!fp)
            throw VMError("Attempt to call a non-function value");
        RhoFunction* func = fp->get();
        if (!func)
            throw VMError("Null function value");

        //  Native function
        if (func->isNative()) {
            std::vector<RhoValue> args;
            args.reserve(static_cast<size_t>(argc));
            size_t base = stack_.size() - static_cast<size_t>(argc);
            for (int i = 0; i < argc; ++i)
                args.push_back(stack_[base + static_cast<size_t>(i)]);
            // Keep the callee alive while it runs: calleeVal may alias the slot
            // we are about to drop.
            std::shared_ptr<RhoFunction> keep = *fp;
            stack_.resize(base - 1); // removes callee too
            RhoValue result = keep->callNative(args);
            push(std::move(result));
            return;
        }

        //  Compiled function
        if (Chunk* chunk = chunkOf(func)) {
            callCompiled(func, chunk, argc);
            return;
        }

        // AST-based lambdas are built by the Evaluator; the VM cannot run them.
        throw VMError("VM cannot call AST-based lambda functions directly. "
                      "Only compiled (bytecode) or native functions are supported.");
    }

    static Chunk* chunkOf(RhoFunction* func) {
        Chunk* chunk = static_cast<Chunk*>(func->vmChunk);
        if (!chunk && isCompiledFunction(*func)) {
            chunk = static_cast<Chunk*>(func->body().get());
            func->vmChunk = chunk;
        }
        return chunk;
    }

    /** Push a frame for a compiled function; the callee value is already in slot (top - argc - 1). */
    void callCompiled(RhoFunction* func, Chunk* chunk, int argc) {
        {
            if (chunk->runtimeVariadic) {
                // The last parameter takes every remaining argument.
                int fixed = chunk->arity - 1;
                if (argc < fixed)
                    throw VMError("Arity mismatch: expected at least " + std::to_string(fixed) +
                                  " args, got " + std::to_string(argc));
                size_t count = static_cast<size_t>(argc - fixed);
                size_t first = stack_.size() - count;
                if (chunk->variadicIsVec) {
                    Eigen::VectorXd vec(static_cast<Eigen::Index>(count));
                    for (size_t i = 0; i < count; ++i) vec(static_cast<Eigen::Index>(i)) = toDouble(stack_[first + i]);
                    stack_.resize(first);
                    stack_.push_back(RhoValue{vec});
                } else {
                    auto arr = std::make_shared<RhoArray>();
                    for (size_t i = 0; i < count; ++i) arr->push(stack_[first + i]);
                    stack_.resize(first);
                    stack_.push_back(RhoValue{arr});
                }
                argc = chunk->arity;
            }
            int expected = chunk->arity;
            if (argc != expected)
                throw VMError("Arity mismatch: expected " + std::to_string(expected) +
                              " args, got " + std::to_string(argc));

            // The callee stays in its stack slot (it keeps the function alive);
            // bp is the index of arg0, just above it. RETURN drops bp-1 and up.
            size_t bp = stack_.size() - static_cast<size_t>(argc);

            int numLocals = chunk->numLocals;
            if (numLocals < argc)
                throw VMError("numLocals < argc — malformed chunk");
            size_t extraLocals = static_cast<size_t>(numLocals) - static_cast<size_t>(argc);
            for (size_t i = 0; i < extraLocals; ++i)
                stack_.emplace_back(std::in_place_type<int64_t>, 0);  // cheap placeholder, no refcount

            frames_.push_back(CallFrame{chunk, chunk->code.data(), 0, bp, func,
                                        iterStack_.size(), tryStack_.size(), usings_.size()});
        }
    }

    
    // callBuiltinByName
    

    RhoValue callBuiltinByName(const std::string& name, std::vector<RhoValue>& args) {
        return Builtins::instance().call(name, args);
    }

    
    // throwException — handle THROW with try-frame unwinding
    

    /**
     * @brief Handle a user-thrown exception.
     *
     * If there is an active try frame, unwind to its catch handler and push
     * the exception value.  Otherwise re-throw as a C++ exception.
     *
     * @return true if the exception was caught (ip updated, value on stack).
     */
    bool handleException(RhoValue exVal) {
        if (!hasHandler()) {
            // No handler — propagate as C++ exception.
            throw UserException(exVal, {});
        }

        TryFrame tf = tryStack_.back();
        tryStack_.pop_back();

        // Unwind call frames
        while (frames_.size() > tf.frameDepth) {
            frames_.pop_back();
        }
        // Loops left by the exception must not feed the ones around the handler
        iterStack_.resize(tf.iterDepth);
        closeUsings(tf.usingDepth);

        // Restore stack depth
        if (stack_.size() > tf.stackDepth) {
            stack_.resize(tf.stackDepth);
        }

        // Jump to catch handler
        frames_.back().ip = static_cast<size_t>(tf.catchTarget);

        // Push exception value for CATCH_BIND to consume
        push(std::move(exVal));
        return true;
    }

    
    /** A try opened by the current execute(), not by one further out. */
    bool hasHandler() const {
        return !tryStack_.empty() && tryStack_.back().frameDepth > returnDepth_;
    }

    /** Closes `using` resources, innermost first, down to `depth` of them. */
    void closeUsings(size_t depth) {
        while (usings_.size() > depth) {
            const RhoValue resource = std::move(usings_.back());
            usings_.pop_back();
            closeResource(resource);
        }
    }

    // leaveFrame: `return` may jump out of `for` and `try` blocks

    void leaveFrame() {
        const CallFrame& frame = frames_.back();
        if (iterStack_.size() > frame.iterDepth) iterStack_.resize(frame.iterDepth);
        if (tryStack_.size() > frame.tryDepth) tryStack_.resize(frame.tryDepth);
        closeUsings(frame.usingDepth);
        frames_.pop_back();
    }

    // splitDot — split "module.func" into {"module","func"}
    

    static std::pair<std::string, std::string> splitDot(const std::string& s) {
        auto pos = s.find('.');
        if (pos == std::string::npos)
            return {s, ""};
        return {s.substr(0, pos), s.substr(pos + 1)};
    }

    
    // MAKE_CLOSURE
    

    void doMakeClosure(int32_t constIdx) {
        // The constant at constIdx must be a RhoFunction with a compiledChunk.
        const RhoValue& cv = chunk().constants[static_cast<size_t>(constIdx)];
        if (!std::holds_alternative<std::shared_ptr<RhoFunction>>(cv))
            throw VMError("MAKE_CLOSURE: constant is not a RhoFunction");

        auto tmpl = std::get<std::shared_ptr<RhoFunction>>(cv);
        if (!tmpl || !isCompiledFunction(*tmpl))
            throw VMError("MAKE_CLOSURE: constant is not a compiled function");

        auto chunkPtr = compiledChunk(*tmpl);
        if (!chunkPtr)
            throw VMError("MAKE_CLOSURE: template function has no chunk");

        // Capture upvalues as described in the chunk's upvalueDescs.
        std::vector<RhoValue> upvals;
        upvals.reserve(chunkPtr->upvalueDescs.size());

        for (const auto& desc : chunkPtr->upvalueDescs) {
            if (desc.isLocal) {
                // Capture from the enclosing function's local slot.
                size_t slot = frame().bp + static_cast<size_t>(desc.index);
                if (slot >= stack_.size())
                    throw VMError("MAKE_CLOSURE: upvalue local slot out of range");
                upvals.push_back(stack_[slot]);
            } else {
                // Capture from the enclosing closure's upvalue vector.
                if (!frame().closure)
                    throw VMError("MAKE_CLOSURE: no enclosing closure for upvalue capture");
                auto box = upvalueBoxOf(*frame().closure);
                if (!box)
                    throw VMError("MAKE_CLOSURE: enclosing closure has no upvalue box");
                size_t idx = static_cast<size_t>(desc.index);
                if (idx >= box->values.size())
                    throw VMError("MAKE_CLOSURE: upvalue index out of range in enclosing closure");
                upvals.push_back(box->values[idx]);
            }
        }

        auto newFunc = makeCompiledFunction(chunkPtr, std::move(upvals));
        push(RhoValue{newFunc});
    }

    
    // Main dispatch loop
    

    RhoValue execute() {
        // The try block lives outside the dispatch loop (zero cost when nothing
        // throws); a caught exception re-enters the loop at the catch handler.
        while (true) {
            try {
                return dispatch();
            } catch (UserException& e) {
                if (!hasHandler()) throw;
                handleException(e.value());
            } catch (std::exception& e) {
                if (!hasHandler()) throw;
                handleException(RhoValue{std::string(e.what())});
            }
        }
    }

// Every handler is also a label, so that dispatch() can jump to it through a table.
// With one indirect jump per instruction, which the compiler builds from that
// table (see CMakeLists.txt), the CPU predicts far better than with a single switch.
#if defined(__GNUC__)
#define RHO_CASE(NAME) case Opcode::NAME: L_##NAME:
#else
#define RHO_CASE(NAME) case Opcode::NAME:
#endif

// A binary operator and its _CONST / _LOCAL forms.
#define RHO_BINARY(NAME)                                                      \
    RHO_CASE(NAME) {                                                      \
        const size_t n = stack_.size();                                       \
        if (n >= 2 && scalarOp<Opcode::NAME>(stack_[n - 2], stack_[n - 1]))   \
            stack_.pop_back();                                                \
        else                                                                  \
            slowBinary(Opcode::NAME);                                         \
        break;                                                                \
    }                                                                         \
    RHO_BINARY_FUSED(NAME, NAME##_CONST, constants[operand])                  \
    RHO_BINARY_FUSED(NAME, NAME##_LOCAL, stack_[bp + static_cast<size_t>(operand)])

#define RHO_BINARY_FUSED(NAME, FORM, RHS)                                     \
    RHO_CASE(FORM) {                                                      \
        const RhoValue& rhs = RHS;                                            \
        if (!scalarOp<Opcode::NAME>(stack_.back(), rhs))                      \
            stack_.back() = applyBinaryOp(Opcode::NAME, stack_.back(), rhs);  \
        break;                                                                \
    }

// LOAD_LOCAL followed by a _CONST / _LOCAL operator.
#define RHO_BINARY_LOCAL(NAME, FORM, RHS)                                     \
    RHO_CASE(FORM) {                                                          \
        pushCopy(stack_[bp + static_cast<size_t>(operand)]);                  \
        const RhoValue& rhs = RHS;                                            \
        if (!scalarOp<Opcode::NAME>(stack_.back(), rhs))                      \
            stack_.back() = applyBinaryOp(Opcode::NAME, stack_.back(), rhs);  \
        break;                                                                \
    }

// Fused compare + JUMP_IF_FALSE, with its _CONST / _LOCAL forms.
#define RHO_BRANCH(NAME)                                                      \
    RHO_CASE(JUMP_IF_NOT_##NAME) {                                        \
        const size_t n = stack_.size();                                       \
        bool holds = false;                                                   \
        if (n >= 2 && scalarCompare<Opcode::NAME>(stack_[n - 2], stack_[n - 1], holds)) { \
            stack_.pop_back();                                                \
            stack_.pop_back();                                                \
        } else {                                                              \
            slowBinary(Opcode::NAME);                                         \
            holds = popTruthy();                                              \
        }                                                                     \
        if (!holds) ip = static_cast<size_t>(operand);                        \
        break;                                                                \
    }                                                                         \
    RHO_BRANCH_FUSED(NAME, JUMP_IF_NOT_##NAME##_CONST, constants[instr.aux])  \
    RHO_BRANCH_FUSED(NAME, JUMP_IF_NOT_##NAME##_LOCAL, stack_[bp + instr.aux])

#define RHO_BRANCH_FUSED(NAME, FORM, RHS)                                     \
    RHO_CASE(FORM) {                                                      \
        const RhoValue& rhs = RHS;                                            \
        bool holds = false;                                                   \
        if (!scalarCompare<Opcode::NAME>(stack_.back(), rhs, holds))          \
            holds = isTruthy(applyBinaryOp(Opcode::NAME, stack_.back(), rhs)); \
        stack_.pop_back();                                                    \
        if (!holds) ip = static_cast<size_t>(operand);                        \
        break;                                                                \
    }

#define RHO_UPDATE(LOCAL, OP, GLOBAL)                                         \
    RHO_CASE(LOCAL) {                                                     \
        const int32_t nameIdx = code[ip++].operand; cf->ip = ip;              \
        updateInPlace<Opcode::OP>(stack_[bp + static_cast<size_t>(operand & 0xFFFFF)], \
                                  constants[instr.aux],                       \
                                  static_cast<RhoType>(operand >> 20), nameIdx); \
        break;                                                                \
    }                                                                         \
    RHO_CASE(GLOBAL) {                                                    \
        const int32_t nameIdx = code[ip++].operand; cf->ip = ip;              \
        updateGlobal<Opcode::OP>(operand, constants[instr.aux], nameIdx);     \
        break;                                                                \
    }

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"  // labels as values
#endif
    RhoValue dispatch() {
#if defined(__GNUC__)
#define RHO_LABEL(NAME) &&L_##NAME,
        static const void* const targets[] = { RHO_OPCODES(RHO_LABEL) };
#undef RHO_LABEL
#endif
        // ip/code/bp live in locals; the frame's ip is stored back once per
        // instruction (error locations and calls read it) and everything is
        // reloaded after anything that can push/pop frames.
        CallFrame* cf; const Instruction* code; const RhoValue* constants; size_t ip, bp;
        auto reload = [&]() {
            cf = &frames_.back(); code = cf->code; ip = cf->ip; bp = cf->bp;
            constants = cf->chunk->constants.data();
        };
        reload();
        while (true) {
            Instruction instr = code[ip++];
            cf->ip = ip;
            Opcode op = instr.op;
            int32_t operand = instr.operand;

            {
#if defined(__GNUC__)
                goto *targets[static_cast<size_t>(op)];
#endif
                switch (op) {

                // shortcut: constant and local slots are not range checked, like fetch();
                // the Compiler only emits indices it has allocated.
                RHO_CASE(LOAD_CONST)
                    pushCopy(constants[operand]);
                    break;
                RHO_CASE(LOAD_NULL)
                    push(nullValue());
                    break;
                RHO_CASE(LOAD_TRUE)
                    push(RhoValue{true});
                    break;
                RHO_CASE(LOAD_FALSE)
                    push(RhoValue{false});
                    break;

                RHO_CASE(LOAD_LOCAL)
                    pushCopy(stack_[bp + static_cast<size_t>(operand)]);
                    break;
                RHO_CASE(STORE_LOCAL)
                    popInto(stack_[bp + static_cast<size_t>(operand)]);
                    break;

                RHO_CASE(STORE_LOCAL_T) {
                    RhoType want = static_cast<RhoType>(operand >> 20);
                    size_t slot = bp + static_cast<size_t>(operand & 0xFFFFF);
                    int32_t nameIdx = code[ip++].operand; cf->ip = ip;   // the NOP that carries the name
                    checkAssignType(want, stack_.back(), chunk().names[static_cast<size_t>(nameIdx)]);
                    popInto(stack_[slot]);
                    break;
                }
                RHO_CASE(STORE_GLOBAL_T) {
                    RhoType want = static_cast<RhoType>(operand >> 20);
                    size_t nameIdx = static_cast<size_t>(operand & 0xFFFFF);
                    if (nameIdx >= chunk().names.size())
                        throw VMError("STORE_GLOBAL_T: name index out of range");
                    if (stack_.empty()) throw VMError("Stack underflow");
                    checkAssignType(want, stack_.back(), chunk().names[nameIdx]);
                    RhoValue* slot = globalSlot(chunk(), nameIdx, true);
                    retireFunction(*slot);
                    popInto(*slot);
                    break;
                }

                RHO_UPDATE(INC_LOCAL, ADD, INC_GLOBAL)
                RHO_UPDATE(DEC_LOCAL, SUB, DEC_GLOBAL)

                RHO_CASE(LOAD_UPVALUE) {
                    if (!frame().closure)
                        throw VMError("LOAD_UPVALUE: no active closure");
                    auto* box = upvalueBoxRaw(*frame().closure);
                    if (!box)
                        throw VMError("LOAD_UPVALUE: closure has no upvalue box");
                    size_t idx = static_cast<size_t>(operand);
                    if (idx >= box->values.size())
                        throw VMError("LOAD_UPVALUE: index out of range");
                    pushCopy(box->values[idx]);
                    break;
                }
                RHO_CASE(STORE_UPVALUE) {
                    if (!frame().closure)
                        throw VMError("STORE_UPVALUE: no active closure");
                    auto* box = upvalueBoxRaw(*frame().closure);
                    if (!box)
                        throw VMError("STORE_UPVALUE: closure has no upvalue box");
                    size_t idx = static_cast<size_t>(operand);
                    if (idx >= box->values.size())
                        throw VMError("STORE_UPVALUE: index out of range");
                    box->values[idx] = pop();
                    break;
                }

                RHO_CASE(LOAD_FUNC)
                RHO_CASE(LOAD_GLOBAL) {
                    size_t nameIdx = static_cast<size_t>(operand);
                    RhoValue* slot = globalSlot(chunk(), nameIdx, false);
                    if (!slot) {
                        const std::string& missing = chunk().names[nameIdx];
                        throw (op == Opcode::LOAD_FUNC)
                            ? RuntimeError::undefinedFunction(missing, currentLoc())
                            : RuntimeError::undefinedVariable(missing, currentLoc());
                    }
                    pushCopy(*slot);
                    break;
                }
                RHO_CASE(PUSH_SLOT)
                    stack_.emplace_back(std::in_place_type<int64_t>, 0);
                    break;
                RHO_CASE(CALL_GLOBAL) {
                    int argc = operand & 0xFF;
                    size_t nameIdx = static_cast<size_t>(operand >> 8);
                    RhoValue* g = globalSlot(chunk(), nameIdx, false);
                    if (!g) throw RuntimeError::undefinedFunction(chunk().names[nameIdx], currentLoc());
                    if (stack_.size() < static_cast<size_t>(argc) + 1) throw VMError("Stack underflow");
                    const auto* fp = std::get_if<std::shared_ptr<RhoFunction>>(g);
                    RhoFunction* f = fp ? fp->get() : nullptr;
                    Chunk* c = (f && !f->isNative()) ? chunkOf(f) : nullptr;
                    if (c) {
                        callCompiled(f, c, argc);   // callee slot keeps its placeholder; globals retire functions, never free them
                    } else {
                        RhoValue& slot = stack_[stack_.size() - static_cast<size_t>(argc) - 1];
                        slot = *g;
                        callFunction(slot, argc);
                    }
                    reload();
                    break;
                }
                RHO_CASE(STORE_GLOBAL) {
                    size_t nameIdx = static_cast<size_t>(operand);
                    if (nameIdx >= chunk().names.size())
                        throw VMError("STORE_GLOBAL: name index out of range");
                    RhoValue* slot = globalSlot(chunk(), nameIdx, true);
                    if (stack_.empty()) throw VMError("Stack underflow");
                    retireFunction(*slot);
                    popInto(*slot);
                    break;
                }

                RHO_CASE(POP)
                    pop();
                    break;
                RHO_CASE(DUP)
                    push(peek(0));
                    break;

                RHO_BINARY(ADD)
                RHO_BINARY(SUB)
                RHO_BINARY(MUL)
                RHO_BINARY(DIV)
                RHO_BINARY(MOD)
                RHO_BINARY_LOCAL(ADD, ADD_LOCAL_CONST, constants[instr.aux])
                RHO_BINARY_LOCAL(SUB, SUB_LOCAL_CONST, constants[instr.aux])
                RHO_BINARY_LOCAL(ADD, ADD_LOCAL_LOCAL, stack_[bp + instr.aux])
                RHO_BINARY_LOCAL(SUB, SUB_LOCAL_LOCAL, stack_[bp + instr.aux])
                RHO_CASE(NEGATE) {
                    RhoValue v = pop();
                    push(evaluator().vmUnaryOp(UnaryOp::Neg, v, currentLoc()));
                    break;
                }
                RHO_CASE(BIT_NOT) {
                    RhoValue v = pop();
                    push(evaluator().vmUnaryOp(UnaryOp::BitNot, v, currentLoc()));
                    break;
                }
                RHO_CASE(BIT_AND)
                RHO_CASE(BIT_OR)
                RHO_CASE(BIT_XOR)
                RHO_CASE(SHL)
                RHO_CASE(SHR) {
                    RhoValue right = pop();
                    RhoValue left  = pop();
                    push(applyBinaryOp(op, left, right));
                    break;
                }

                RHO_BINARY(EQ)
                RHO_BINARY(NE)
                RHO_BINARY(LT)
                RHO_BINARY(GT)
                RHO_BINARY(LE)
                RHO_BINARY(GE)

                RHO_CASE(NOT) {
                    RhoValue v = pop();
                    push(RhoValue{!isTruthy(v)});
                    break;
                }

                RHO_CASE(JUMP)
                    ip = static_cast<size_t>(operand);
                    break;

                RHO_CASE(JUMP_IF_FALSE)
                    if (!popTruthy())
                        ip = static_cast<size_t>(operand);
                    break;
                RHO_CASE(JUMP_IF_TRUE)
                    if (popTruthy())
                        ip = static_cast<size_t>(operand);
                    break;
                RHO_BRANCH(EQ)
                RHO_BRANCH(NE)
                RHO_BRANCH(LT)
                RHO_BRANCH(GT)
                RHO_BRANCH(LE)
                RHO_BRANCH(GE)
                RHO_CASE(JUMP_IF_FALSE_PEEK)
                    if (!isTruthy(peek(0)))
                        ip = static_cast<size_t>(operand);
                    break;
                RHO_CASE(JUMP_IF_TRUE_PEEK)
                    if (isTruthy(peek(0)))
                        ip = static_cast<size_t>(operand);
                    break;

                RHO_CASE(CALL) {
                    int argc = operand;
                    if (stack_.size() < static_cast<size_t>(argc) + 1)
                        throw VMError("Stack underflow");
                    callFunction(stack_[stack_.size() - static_cast<size_t>(argc) - 1], argc);
                    reload();
                    // If callFunction pushed a result (native) we continue;
                    // for compiled functions the new frame will run on next iteration.
                    break;
                }

                RHO_CASE(CALL_BUILTIN) {
                    // Encoding: (name_idx << 8) | argc
                    int argc    = operand & 0xFF;
                    int nameIdx = (operand >> 8) & 0xFFFFFF;
                    if (nameIdx >= static_cast<int>(chunk().names.size()))
                        throw VMError("CALL_BUILTIN: name index out of range");
                    const std::string& name = chunk().names[static_cast<size_t>(nameIdx)];

                    if (stack_.size() < static_cast<size_t>(argc))
                        throw VMError("Stack underflow");
                    const BuiltinFunc* fn = cachedCallable(chunk(), static_cast<size_t>(nameIdx), false);
                    size_t base = stack_.size() - static_cast<size_t>(argc);
                    argBuf_.assign(std::make_move_iterator(stack_.begin() + static_cast<ptrdiff_t>(base)),
                                   std::make_move_iterator(stack_.end()));
                    stack_.resize(base);
                    RhoValue result;
                    if (pendingKw_) {
                        const std::string* names = pendingKw_;
                        pendingKw_ = nullptr;
                        result = callWithNames(name, false, *names, argBuf_);
                    } else {
                        result = fn ? (*fn)(argBuf_, currentLoc())
                                    : Builtins::instance().call(name, argBuf_, currentLoc());
                    }
                    argBuf_.clear();
                    push(std::move(result));
                    reload();
                    break;
                }

                RHO_CASE(CALL_MODULE) {
                    // operand = name_idx.  The next instruction encodes argc.
                    int nameIdx = operand;
                    if (nameIdx >= static_cast<int>(chunk().names.size()))
                        throw VMError("CALL_MODULE: name index out of range");
                    const std::string& fullName = chunk().names[static_cast<size_t>(nameIdx)];

                    // Read the immediately following instruction for argc.
                    Instruction argcInstr = code[ip++]; cf->ip = ip;
                    int argc = argcInstr.operand;

                    const BuiltinFunc* fn = cachedCallable(chunk(), static_cast<size_t>(nameIdx), true);
                    if (stack_.size() < static_cast<size_t>(argc))
                        throw VMError("Stack underflow");
                    size_t base = stack_.size() - static_cast<size_t>(argc);
                    argBuf_.assign(std::make_move_iterator(stack_.begin() + static_cast<ptrdiff_t>(base)),
                                   std::make_move_iterator(stack_.end()));
                    stack_.resize(base);
                    RhoValue result;
                    if (pendingKw_) {
                        const std::string* names = pendingKw_;
                        pendingKw_ = nullptr;
                        result = callWithNames(fullName, true, *names, argBuf_);
                    } else if (fn) {
                        result = (*fn)(argBuf_, currentLoc());
                    } else {
                        auto [modName, funcName] = splitDot(fullName);
                        if (funcName.empty())
                            throw VMError("CALL_MODULE: name '" + fullName + "' has no '.'");
                        result = Builtins::instance().callModule(modName, funcName, argBuf_, currentLoc());
                    }
                    argBuf_.clear();
                    push(std::move(result));
                    reload();
                    break;
                }

                RHO_CASE(LOAD_MODULE_CONST) {
                    int nameIdx = operand;
                    if (nameIdx >= static_cast<int>(chunk().names.size()))
                        throw VMError("LOAD_MODULE_CONST: name index out of range");
                    const std::string& fullName = chunk().names[static_cast<size_t>(nameIdx)];
                    auto [modName, member] = splitDot(fullName);
                    if (member.empty())
                        throw VMError("LOAD_MODULE_CONST: name has no '.'");
                    RhoValue val = Builtins::instance().getModuleConstant(modName, member);
                    push(std::move(val));
                    break;
                }

                RHO_CASE(RETURN) {
                    size_t prevBp = bp;
                    leaveFrame();

                    if (frames_.size() == returnDepth_) {
                        // Top-level return, or the end of a nested callValue().
                        RhoValue retVal = pop();
                        if (prevBp > 0) stack_.resize(prevBp - 1);
                        return retVal;
                    }
                    // callFunction left the callee at bp-1 and the call's args, locals
                    // and temporaries at [bp..]. Put the result in the callee's slot
                    // and drop everything above it.
                    RhoValue& top = stack_.back();
                    RhoValue& dst = stack_[prevBp - 1];
                    if (const auto* i = std::get_if<int64_t>(&top)) setScalar<int64_t>(dst, *i);
                    else if (const auto* d = std::get_if<double>(&top)) setScalar<double>(dst, *d);
                    else dst = std::move(top);
                    stack_.resize(prevBp);
                    reload();
                    break;
                }

                RHO_CASE(RETURN_NULL) {
                    size_t prevBp = bp;
                    leaveFrame();

                    if (frames_.size() == returnDepth_) {
                        if (prevBp > 0) stack_.resize(prevBp - 1);
                        return nullValue();
                    }
                    stack_.resize(prevBp);
                    stack_.back() = nullValue();
                    reload();
                    break;
                }

                RHO_CASE(MAKE_CLOSURE)
                    doMakeClosure(operand);
                    break;

                RHO_CASE(BUILD_VEC) {
                    int count = operand;
                    Eigen::VectorXd vec(count);
                    for (int i = count - 1; i >= 0; --i) {
                        vec(i) = toDouble(pop());
                    }
                    push(RhoValue{vec});
                    break;
                }
                RHO_CASE(BUILD_MAT) {
                    int rows = (operand >> 16) & 0xFFFF;
                    int cols =  operand        & 0xFFFF;
                    Eigen::MatrixXd mat(rows, cols);
                    // Stack has elements in row-major order: first pushed = (0,0).
                    // We pop in reverse so last element (rows-1, cols-1) comes first.
                    for (int r = rows - 1; r >= 0; --r) {
                        for (int c = cols - 1; c >= 0; --c) {
                            mat(r, c) = toDouble(pop());
                        }
                    }
                    push(RhoValue{mat});
                    break;
                }
                RHO_CASE(BUILD_SET) {
                    int count = operand;
                    auto set = std::make_shared<RhoSet>();
                    std::vector<RhoValue> elems(static_cast<size_t>(count));
                    for (int i = count - 1; i >= 0; --i)
                        elems[static_cast<size_t>(i)] = pop();
                    for (auto& e : elems)
                        set->add(e);
                    push(RhoValue{set});
                    break;
                }
                RHO_CASE(BUILD_TUPLE) {
                    int count = operand;
                    std::vector<RhoValue> elems(static_cast<size_t>(count));
                    for (int i = count - 1; i >= 0; --i)
                        elems[static_cast<size_t>(i)] = pop();
                    push(RhoValue{std::make_shared<RhoTuple>(std::move(elems))});
                    break;
                }
                RHO_CASE(BUILD_RECORD) {
                    // operand = number of key/value pairs
                    int count = operand;
                    auto rec = std::make_shared<RhoRecord>();
                    // Stack layout (bottom to top): key0, val0, key1, val1, ...
                    // Pop in reverse: last pair first.
                    struct KV { std::string key; RhoValue val; };
                    std::vector<KV> pairs(static_cast<size_t>(count));
                    for (int i = count - 1; i >= 0; --i) {
                        pairs[static_cast<size_t>(i)].val = pop();
                        RhoValue keyVal = pop();
                        if (!rhoHolds<std::string>(keyVal))
                            throw VMError("BUILD_RECORD: key must be a string");
                        pairs[static_cast<size_t>(i)].key = rhoGet<std::string>(keyVal);
                    }
                    for (auto& kv : pairs)
                        rec->setField(kv.key, kv.val);
                    push(RhoValue{rec});
                    break;
                }
                RHO_CASE(BUILD_ARR) {
                    int count = operand;
                    auto arr = std::make_shared<RhoArray>();
                    std::vector<RhoValue> elems(static_cast<size_t>(count));
                    for (int i = count - 1; i >= 0; --i)
                        elems[static_cast<size_t>(i)] = pop();
                    for (auto& e : elems)
                        arr->push(e);
                    push(RhoValue{arr});
                    break;
                }
                RHO_CASE(BUILD_MAP) {
                    // The count of pairs was pushed as an integer constant before BUILD_MAP.
                    // Pop it from the stack.
                    RhoValue countVal = pop();
                    int count = static_cast<int>(toInt(countVal));
                    auto map = std::make_shared<RhoMap>();
                    struct KV { std::string key; RhoValue val; };
                    std::vector<KV> pairs(static_cast<size_t>(count));
                    for (int i = count - 1; i >= 0; --i) {
                        pairs[static_cast<size_t>(i)].val = pop();
                        RhoValue keyVal = pop();
                        if (!rhoHolds<std::string>(keyVal))
                            throw VMError("BUILD_MAP: key must be a string");
                        pairs[static_cast<size_t>(i)].key = rhoGet<std::string>(keyVal);
                    }
                    for (auto& kv : pairs)
                        map->set(kv.key, kv.val);
                    push(RhoValue{map});
                    break;
                }

                RHO_CASE(INDEX_GET) {
                    RhoValue idx       = pop();
                    RhoValue container = pop();
                    const auto* vec = rhoGetIf<Eigen::VectorXd>(&container);
                    const auto* i   = std::get_if<int64_t>(&idx);
                    if (vec && i && *i >= 0 && *i < vec->size()) {
                        push(RhoValue{(*vec)(*i)});   // hot path: vec[i]
                    } else {
                        push(evaluator().vmIndexGet(container, {idx}, currentLoc()));
                    }
                    break;
                }
                RHO_CASE(INDEX_GET_VAR)
                    indexGetVar(operand);
                    break;
                RHO_CASE(INDEX_SET_VAR)
                    indexSetVar(operand);
                    break;
                RHO_CASE(APPEND_VAR)
                    appendVar(operand);
                    break;
                RHO_CASE(INDEX_GET_2D) {
                    RhoValue idx2      = pop();
                    RhoValue idx1      = pop();
                    RhoValue container = pop();
                    push(evaluator().vmIndexGet(container, {idx1, idx2}, currentLoc()));
                    break;
                }
                RHO_CASE(INDEX_SET) {
                    RhoValue val       = pop();
                    RhoValue idx       = pop();
                    RhoValue container = pop();
                    push(evaluator().vmIndexSet(container, {idx}, val, currentLoc()));  // compiler stores it back
                    break;
                }
                RHO_CASE(INDEX_SET_2D) {
                    RhoValue val       = pop();
                    RhoValue idx2      = pop();
                    RhoValue idx1      = pop();
                    RhoValue container = pop();
                    push(evaluator().vmIndexSet(container, {idx1, idx2}, val, currentLoc()));
                    break;
                }
                RHO_CASE(MEMBER_GET) {
                    size_t nameIdx = static_cast<size_t>(operand);
                    if (nameIdx >= chunk().names.size())
                        throw VMError("MEMBER_GET: name index out of range");
                    const std::string& fieldName = chunk().names[nameIdx];
                    RhoValue obj = pop();
                    if (std::holds_alternative<std::shared_ptr<RhoRecord>>(obj)) {
                        auto rec = std::get<std::shared_ptr<RhoRecord>>(obj);
                        if (!rec) throw VMError("MEMBER_GET: null record");
                        push(rec->getField(fieldName));
                    } else {
                        throw VMError("MEMBER_GET: value of type '" +
                                      typeToString(getValueType(obj)) + "' has no member '" +
                                      fieldName + "'");
                    }
                    break;
                }
                RHO_CASE(SLICE_ND) {
                    size_t n = static_cast<size_t>(operand) * 2;
                    if (stack_.size() < n + 1) throw VMError("Stack underflow");
                    std::vector<RhoValue> bounds(std::make_move_iterator(stack_.end() - static_cast<ptrdiff_t>(n)),
                                                 std::make_move_iterator(stack_.end()));
                    stack_.resize(stack_.size() - n);
                    RhoValue container = pop();
                    push(evaluator().vmSlice(container, bounds, currentLoc()));
                    break;
                }

                RHO_CASE(COERCE) {
                    RhoType target = static_cast<RhoType>(operand);
                    const RhoValue& top = peek(0);
                    if ((target == RhoType::Float64 && std::holds_alternative<double>(top)) ||
                        (target == RhoType::Int && std::holds_alternative<int64_t>(top)))
                        break;
                    RhoValue v = pop();
                    push(coerceValue(v, target));
                    break;
                }

                RHO_CASE(THROW) {
                    RhoValue exVal = pop();
                    // Convert to string if not already, for display.
                    // We keep the original value for the catch handler.
                    handleException(std::move(exVal));
                    reload();
                    break;
                }
                RHO_CASE(SETUP_TRY) {
                    TryFrame tf;
                    tf.catchTarget = operand;
                    tf.stackDepth  = stack_.size();
                    tf.frameDepth  = frames_.size();
                    tf.iterDepth   = iterStack_.size();
                    tf.usingDepth  = usings_.size();
                    tryStack_.push_back(tf);
                    break;
                }
                RHO_CASE(TEAR_DOWN_TRY)
                    if (!tryStack_.empty())
                        tryStack_.pop_back();
                    break;
                RHO_CASE(CATCH_BIND) {
                    // TOS is the exception value pushed by handleException.
                    size_t slot = bp + static_cast<size_t>(operand);
                    if (slot >= stack_.size())
                        throw VMError("CATCH_BIND: slot out of range");
                    stack_[slot] = pop();
                    break;
                }

                RHO_CASE(MAKE_ITER) {
                    RhoValue iterable = pop();
                    iterStack_.push_back(std::make_shared<RhoIterator>(iterable));
                    break;
                }
                RHO_CASE(ITER_NEXT) {
                    if (iterStack_.empty())
                        throw VMError("ITER_NEXT: iterator stack is empty");
                    auto& iter = iterStack_.back();
                    int64_t value = 0;
                    if (iter->nextFromRange(value)) {
                        stack_.emplace_back(std::in_place_type<int64_t>, value);
                    } else if (!iter->hasNext()) {
                        ip = static_cast<size_t>(operand);
                    } else {
                        push(iter->next());
                    }
                    break;
                }
                RHO_CASE(ITER_POP)
                    if (!iterStack_.empty())
                        iterStack_.pop_back();
                    break;

                RHO_CASE(MATCH_EQ) {
                    RhoValue b = pop();
                    RhoValue a = pop();
                    push(RhoValue{evaluator().vmValuesEqual(a, b)});
                    break;
                }
                RHO_CASE(COERCE_LOCAL) {
                    RhoValue& v = stack_[bp + static_cast<size_t>(operand >> 1)];
                    if (operand & 1) {
                        if (const auto* i = std::get_if<int64_t>(&v)) setScalar<double>(v, static_cast<double>(*i));
                    } else {
                        if (const auto* d = std::get_if<double>(&v)) setScalar<int64_t>(v, static_cast<int64_t>(*d));
                    }
                    break;
                }
                RHO_CASE(CALL_METHOD) {
                    int argc = code[ip++].operand; cf->ip = ip;
                    size_t objIdx = stack_.size() - static_cast<size_t>(argc) - 1;
                    const std::string& member = chunk().names[static_cast<size_t>(operand)];
                    RhoValue& obj = stack_[objIdx];
                    if (member == "map" && argc == 1 &&
                        (std::holds_alternative<std::shared_ptr<RhoArray>>(obj) ||
                         rhoHolds<Eigen::VectorXd>(obj) ||
                         rhoHolds<Eigen::MatrixXd>(obj))) {
                        RhoValue fn = pop();
                        RhoValue recv = pop();
                        push(vecMap(recv, fn));
                        reload();
                        break;
                    }
                    const auto* rec = std::get_if<std::shared_ptr<RhoRecord>>(&obj);
                    if (!rec || !*rec)
                        throw VMError("value of type '" + typeToString(getValueType(obj)) +
                                      "' has no member '" + member + "'");
                    RhoValue field = (*rec)->getField(member);
                    stack_[objIdx] = std::move(field);   // callee slot; args are above it
                    callFunction(stack_[objIdx], argc);
                    reload();
                    break;
                }
                RHO_CASE(USING_ENTER)
                    usings_.push_back(pop());
                    break;
                RHO_CASE(USING_EXIT)
                    closeUsings(usings_.size() - 1);
                    break;

                RHO_CASE(KW_NAMES) {
                    const auto* names = rhoGetIf<std::string>(&chunk().constants[static_cast<size_t>(operand)]);
                    if (!names) throw VMError("KW_NAMES: constant is not a string");
                    pendingKw_ = names;
                    break;
                }

                RHO_CASE(NOP)
                    break;

                RHO_CASE(HALT) {
                    if (!stack_.empty())
                        return pop();
                    return RhoValue{int64_t(0)};
                }

                default:
                    throw VMError("Unknown opcode: " +
                                  std::to_string(static_cast<int>(op)));
                } // end switch
            }
        } // end while(true)
    } // end dispatch()
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#undef RHO_CASE
#undef RHO_UPDATE
#undef RHO_BINARY
#undef RHO_BINARY_FUSED
#undef RHO_BINARY_LOCAL
#undef RHO_BRANCH
#undef RHO_BRANCH_FUSED

}; // class VM

} // namespace Rhodesia

#endif // RHODESIA_VM_HPP
