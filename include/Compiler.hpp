/**
 * @file Compiler.hpp
 * @brief Bytecode compiler for the Rhodesia language.
 *
 * The Compiler walks an AST (via ASTVisitor) and emits bytecode into
 * Chunk objects.  Top-level code uses LOAD_GLOBAL / STORE_GLOBAL; function
 * bodies use LOAD_LOCAL / STORE_LOCAL; closures capture upvalues.
 */

#pragma once
#ifndef RHODESIA_COMPILER_HPP
#define RHODESIA_COMPILER_HPP

#include "AST.hpp"
#include "Bytecode.hpp"
#include "Builtins.hpp"
#include "ModuleLoader.hpp"

#include <cassert>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Rhodesia {


// CompilerError


class CompilerError : public std::runtime_error {
public:
    explicit CompilerError(const std::string& msg)
        : std::runtime_error("CompilerError: " + msg) {}
};


// Compiler


class Compiler : public ASTVisitor {
public:
    
    // Supporting types
    

    struct Local {
        std::string name;
        RhoType     type;
        int         depth; ///< Scope depth at which the local was declared
    };

    struct UpvalueInfo {
        bool        isLocal; ///< true  -> from enclosing function's local slot
                             ///< false -> from enclosing function's upvalue
        int         index;   ///< Slot / upvalue index in the enclosing function
        std::string name;
    };

    
    // Per-function compiler state
    

    struct CompilerState {
        std::shared_ptr<Chunk>      chunk;
        std::vector<Local>          locals;
        std::vector<UpvalueInfo>    upvalues;
        int                         scopeDepth  = 0;
        CompilerState*              enclosing   = nullptr;
        bool                        isTopLevel  = false;

        // Loop control
        std::vector<int>            breakJumps;
        std::vector<int>            continueJumps;
        int                         loopStart   = -1;
        int                         openTries   = 0;  ///< try blocks around the current statement
        int                         loopTries   = 0;  ///< openTries when the innermost loop began
        int                         openUsings  = 0;  ///< `using` blocks around the current statement
        int                         loopUsings  = 0;  ///< openUsings when the innermost loop began

        explicit CompilerState(std::string chunkName, bool topLevel = false)
            : chunk(std::make_shared<Chunk>()), isTopLevel(topLevel)
        {
            chunk->name = std::move(chunkName);
        }
    };

    
    // Public API
    

    /**
     * @param loader Resolves `include` statements; without one, `include` is rejected.
     */
    explicit Compiler(std::shared_ptr<ModuleLoader> loader = nullptr)
        : loader_(std::move(loader)) {}

    /**
     * @brief Compile a full program into the "main" chunk.
     * @return Shared pointer to the main Chunk (ready for the VM).
     */
    /** True if the program's last statement is a bare expression (see keepResult). */
    static bool endsWithExpression(const ProgramNode& program) {
        return !program.statements.empty() &&
               dynamic_cast<ExprStmtNode*>(program.statements.back().get()) != nullptr;
    }

    /**
     * @param keepResult When the last statement is an expression, leave its value
     *        on the stack so HALT returns it (used by `-e`).
     */
    std::shared_ptr<Chunk> compile(ProgramNode& program, bool keepResult = false) {
        pushState("<main>", /*isTopLevel=*/true);
        prescan(program);
        if (keepResult && endsWithExpression(program)) {
            for (size_t i = 0; i + 1 < program.statements.size(); ++i)
                program.statements[i]->accept(*this);
            static_cast<ExprStmtNode&>(*program.statements.back()).expression->accept(*this);
        } else {
            program.accept(*this);
        }
        chunk().emit(Opcode::HALT);
        return stateStack_.back()->chunk;
    }

    
    // ASTVisitor – Expressions
    

    void visit(IntLiteralNode& node) override {
        int idx = chunk().addConstant(RhoValue{node.value});
        chunk().emit(Opcode::LOAD_CONST, idx);
    }

    void visit(FloatLiteralNode& node) override {
        int idx = chunk().addConstant(RhoValue{node.value});
        chunk().emit(Opcode::LOAD_CONST, idx);
    }

    void visit(BoolLiteralNode& node) override {
        chunk().emit(node.value ? Opcode::LOAD_TRUE : Opcode::LOAD_FALSE);
    }

    void visit(StringLiteralNode& node) override {
        int idx = chunk().addConstant(RhoValue{node.value});
        chunk().emit(Opcode::LOAD_CONST, idx);
    }

    void visit(NullLiteralNode& /*node*/) override {
        chunk().emit(Opcode::LOAD_NULL);
    }

    void visit(VectorLiteralNode& node) override {
        for (auto& elem : node.elements) {
            elem->accept(*this);
        }
        chunk().emit(Opcode::BUILD_VEC, static_cast<int32_t>(node.elements.size()));
    }

    void visit(MatrixLiteralNode& node) override {
        int rows = static_cast<int>(node.rows.size());
        int cols = rows > 0 ? static_cast<int>(node.rows[0].size()) : 0;
        for (auto& row : node.rows) {
            for (auto& elem : row) {
                elem->accept(*this);
            }
        }
        int32_t operand = static_cast<int32_t>((rows << 16) | cols);
        chunk().emit(Opcode::BUILD_MAT, operand);
    }

    void visit(SetLiteralNode& node) override {
        for (auto& elem : node.elements) {
            elem->accept(*this);
        }
        chunk().emit(Opcode::BUILD_SET, static_cast<int32_t>(node.elements.size()));
    }

    void visit(TupleLiteralNode& node) override {
        for (auto& elem : node.elements) {
            elem->accept(*this);
        }
        chunk().emit(Opcode::BUILD_TUPLE, static_cast<int32_t>(node.elements.size()));
    }

    void visit(RecordLiteralNode& node) override {
        for (auto& [fieldName, fieldVal] : node.fields) {
            int nameIdx = chunk().addConstant(RhoValue{fieldName});
            chunk().emit(Opcode::LOAD_CONST, nameIdx);
            fieldVal->accept(*this);
        }
        chunk().emit(Opcode::BUILD_RECORD, static_cast<int32_t>(node.fields.size()));
    }

    void visit(IdentifierNode& node) override {
        // 1. Try local
        int localIdx = resolveLocal(current_, node.name);
        if (localIdx != -1) {
            chunk().emit(Opcode::LOAD_LOCAL, localIdx);
            return;
        }
        // 2. Try upvalue
        int upvalIdx = resolveUpvalue(current_, node.name);
        if (upvalIdx != -1) {
            chunk().emit(Opcode::LOAD_UPVALUE, upvalIdx);
            return;
        }
        // 3. Global
        int nameIdx = chunk().addName(node.name);
        chunk().curLoc = node.location;
        chunk().emit(Opcode::LOAD_GLOBAL, nameIdx);
    }

    void visit(BinaryOpNode& node) override {
        if (node.op == BinaryOp::And) {
            // Short-circuit AND
            node.left->accept(*this);
            int jumpFalse = chunk().emitJump(Opcode::JUMP_IF_FALSE_PEEK);
            chunk().emit(Opcode::POP);
            node.right->accept(*this);
            chunk().patchJump(jumpFalse);
            return;
        }
        if (node.op == BinaryOp::Or) {
            // Short-circuit OR
            node.left->accept(*this);
            int jumpTrue = chunk().emitJump(Opcode::JUMP_IF_TRUE_PEEK);
            chunk().emit(Opcode::POP);
            node.right->accept(*this);
            chunk().patchJump(jumpTrue);
            return;
        }

        node.left->accept(*this);
        node.right->accept(*this);

        chunk().curLoc = node.location;
        switch (node.op) {
            case BinaryOp::Add: emitBinary(Opcode::ADD); break;
            case BinaryOp::Sub: emitBinary(Opcode::SUB); break;
            case BinaryOp::Mul: emitBinary(Opcode::MUL); break;
            case BinaryOp::Div: emitBinary(Opcode::DIV); break;
            case BinaryOp::Mod: emitBinary(Opcode::MOD); break;
            case BinaryOp::Eq:  emitBinary(Opcode::EQ);  break;
            case BinaryOp::Ne:  emitBinary(Opcode::NE);  break;
            case BinaryOp::Lt:  emitBinary(Opcode::LT);  break;
            case BinaryOp::Gt:  emitBinary(Opcode::GT);  break;
            case BinaryOp::Le:  emitBinary(Opcode::LE);  break;
            case BinaryOp::Ge:  emitBinary(Opcode::GE);  break;
            case BinaryOp::BitAnd: chunk().emit(Opcode::BIT_AND); break;
            case BinaryOp::BitOr:  chunk().emit(Opcode::BIT_OR);  break;
            case BinaryOp::BitXor: chunk().emit(Opcode::BIT_XOR); break;
            case BinaryOp::Shl:    chunk().emit(Opcode::SHL);     break;
            case BinaryOp::Shr:    chunk().emit(Opcode::SHR);     break;
            default:
                throw CompilerError("Unexpected binary operator");
        }
    }

    void visit(UnaryOpNode& node) override {
        node.operand->accept(*this);
        chunk().curLoc = node.location;
        switch (node.op) {
            case UnaryOp::Neg: chunk().emit(Opcode::NEGATE); break;
            case UnaryOp::Not: chunk().emit(Opcode::NOT);    break;
            case UnaryOp::BitNot: chunk().emit(Opcode::BIT_NOT); break;
        }
    }

    /** True if the last instruction can be merged into the next one: no jump lands after it. */
    static bool canFuse(const Chunk& c) {
        return !c.code.empty() && c.labelPos != static_cast<int>(c.code.size());
    }

    static Opcode shifted(Opcode op, Opcode from, Opcode to) {
        return static_cast<Opcode>(static_cast<int>(to) + static_cast<int>(op) - static_cast<int>(from));
    }

    /** Emits a binary operator, absorbing a right operand just loaded from a constant or a local. */
    void emitBinary(Opcode op) {
        Chunk& c = chunk();
        if (canFuse(c)) {
            Instruction& last = c.code.back();
            const bool isConst = last.op == Opcode::LOAD_CONST;
            if ((isConst || last.op == Opcode::LOAD_LOCAL) && last.operand <= UINT16_MAX) {
                const Opcode first = isConst ? Opcode::ADD_CONST : Opcode::ADD_LOCAL;
                const int index = op <= Opcode::MOD
                    ? static_cast<int>(op) - static_cast<int>(Opcode::ADD)
                    : static_cast<int>(op) - static_cast<int>(Opcode::EQ)
                      + static_cast<int>(Opcode::MOD) - static_cast<int>(Opcode::ADD) + 1;
                last.op = static_cast<Opcode>(static_cast<int>(first) + index);
                c.locs.back() = c.curLoc;
                if (op == Opcode::ADD || op == Opcode::SUB) fuseLeftLocal(c);
                return;
            }
        }
        c.emit(op);
    }

    /** Merges a LOAD_LOCAL into the fused ADD / SUB that follows it. */
    static void fuseLeftLocal(Chunk& c) {
        const size_t size = c.code.size();
        if (size < 2 || c.labelPos == static_cast<int>(size) - 1) return;
        const Instruction left = c.code[size - 2];
        const Instruction op = c.code[size - 1];
        if (left.op != Opcode::LOAD_LOCAL) return;

        const bool isConst = op.op == Opcode::ADD_CONST || op.op == Opcode::SUB_CONST;
        const bool isAdd = op.op == Opcode::ADD_CONST || op.op == Opcode::ADD_LOCAL;
        Instruction fused(isConst ? (isAdd ? Opcode::ADD_LOCAL_CONST : Opcode::SUB_LOCAL_CONST)
                                  : (isAdd ? Opcode::ADD_LOCAL_LOCAL : Opcode::SUB_LOCAL_LOCAL),
                          left.operand);
        fused.aux = static_cast<uint16_t>(op.operand);
        c.code[size - 2] = fused;
        c.locs[size - 2] = c.locs[size - 1];
        c.code.pop_back();
        c.locs.pop_back();
    }

    /** JUMP_IF_FALSE, fused with a just-emitted comparison. */
    int emitJumpIfFalse() {
        Chunk& c = chunk();
        if (canFuse(c)) {
            const Instruction last = c.code.back();
            const auto within = [&](Opcode from, Opcode to) { return last.op >= from && last.op <= to; };
            Opcode branch = Opcode::NOP;
            if (within(Opcode::EQ, Opcode::GE))
                branch = shifted(last.op, Opcode::EQ, Opcode::JUMP_IF_NOT_EQ);
            else if (within(Opcode::EQ_CONST, Opcode::GE_CONST))
                branch = shifted(last.op, Opcode::EQ_CONST, Opcode::JUMP_IF_NOT_EQ_CONST);
            else if (within(Opcode::EQ_LOCAL, Opcode::GE_LOCAL))
                branch = shifted(last.op, Opcode::EQ_LOCAL, Opcode::JUMP_IF_NOT_EQ_LOCAL);
            if (branch != Opcode::NOP) {
                c.code.pop_back();
                c.locs.pop_back();
                const int jump = c.emitJump(branch);
                c.code[jump].aux = static_cast<uint16_t>(last.operand);
                return jump;
            }
        }
        return c.emitJump(Opcode::JUMP_IF_FALSE);
    }

    void visit(TernaryOpNode& node) override {
        node.condition->accept(*this);
        int jumpFalse = emitJumpIfFalse();
        node.trueExpr->accept(*this);
        int jumpEnd = chunk().emitJump(Opcode::JUMP);
        chunk().patchJump(jumpFalse);
        node.falseExpr->accept(*this);
        chunk().patchJump(jumpEnd);
    }

    void visit(FunctionCallNode& node) override {
        if (Builtins::instance().isBuiltin(node.name)) {
            for (auto& arg : node.arguments) {
                arg.value->accept(*this);
            }
            chunk().curLoc = node.location;
            emitKwNames(node.arguments);
            int nameIdx = chunk().addName(node.name);
            int argc    = static_cast<int>(node.arguments.size());
            // Encoding: (name_idx << 8) | argc  — matches Bytecode.hpp comment
            int32_t operand = static_cast<int32_t>((nameIdx << 8) | argc);
            chunk().emit(Opcode::CALL_BUILTIN, operand);
            return;
        }

        // Bare name imported from a builtin module (`include datetime{now}`)
        if (moduleImports_.count(node.name) &&
            resolveLocal(current_, node.name) == -1 && resolveUpvalue(current_, node.name) == -1) {
            for (auto& arg : node.arguments) arg.value->accept(*this);
            chunk().curLoc = node.location;
            emitKwNames(node.arguments);
            chunk().emit(Opcode::CALL_MODULE, chunk().addName(moduleImports_[node.name]));
            chunk().emit(Opcode::NOP, static_cast<int32_t>(node.arguments.size()));
            return;
        }

        // Load the callee
        bool isVariable = true;
        int gIdx = -1;
        int nameIdx = resolveLocal(current_, node.name);
        if (nameIdx != -1) {
            chunk().emit(Opcode::LOAD_LOCAL, nameIdx);
        } else {
            int upvalIdx = resolveUpvalue(current_, node.name);
            if (upvalIdx != -1) {
                chunk().emit(Opcode::LOAD_UPVALUE, upvalIdx);
            } else {
                gIdx = chunk().addName(node.name);
                isVariable = false;
            }
        }

        // A statically known `fun` gets keyword / default / variadic binding.
        const FunctionDeclNode* decl = nullptr;
        if (!isVariable) {
            auto it = funcDecls_.find(node.name);
            if (it != funcDecls_.end()) decl = it->second;
        }
        bool bound = decl && needsBinding(*decl, node.arguments);
        size_t argc = bound ? decl->params.size() : node.arguments.size();

        // Global callee: reserve the callee slot with a placeholder and let
        // CALL_GLOBAL fetch the function (no refcount traffic per call).
        bool fused = !isVariable && argc < 256 && gIdx < (1 << 22);
        if (!isVariable) {
            chunk().curLoc = node.location;
            chunk().emit(fused ? Opcode::PUSH_SLOT : Opcode::LOAD_FUNC, fused ? 0 : gIdx);
        }

        if (bound) emitBoundArgs(*decl, node.arguments);
        else for (auto& arg : node.arguments) arg.value->accept(*this);

        chunk().curLoc = node.location;
        if (fused) chunk().emit(Opcode::CALL_GLOBAL, static_cast<int32_t>((gIdx << 8) | static_cast<int>(argc)));
        else       chunk().emit(Opcode::CALL, static_cast<int32_t>(argc));
    }

    void visit(MemberAccessNode& node) override {
        std::string fullName = node.object + "." + node.member;
        bool isModule = Builtins::instance().isModule(node.object);

        if (isModule && !node.isCalled) {
            int nameIdx = chunk().addName(fullName);
            chunk().emit(Opcode::LOAD_MODULE_CONST, nameIdx);
        } else if (isModule) {
            // Module function call: object.member(args...)
            for (auto& arg : node.arguments) {
                arg.value->accept(*this);
            }
            chunk().curLoc = node.location;
            emitKwNames(node.arguments);
            int nameIdx = chunk().addName(fullName);
            int argc    = static_cast<int>(node.arguments.size());
            // CALL_MODULE: operand = name_idx; argc follows as next instruction operand
            chunk().emit(Opcode::CALL_MODULE, nameIdx);
            chunk().emit(Opcode::NOP, argc); // argc encoded as operand of NOP sentinel
        } else {
            // Record field access / method call: load the variable, get the field
            emitLoad(node.object);
            if (node.isCalled) {
                for (auto& arg : node.arguments) {
                    arg.value->accept(*this);
                }
                chunk().curLoc = node.location;
                chunk().emit(Opcode::CALL_METHOD, chunk().addName(node.member));
                chunk().emit(Opcode::NOP, static_cast<int32_t>(node.arguments.size()));
            } else {
                chunk().emit(Opcode::MEMBER_GET, chunk().addName(node.member));
            }
        }
    }

    void visit(ChainedMemberAccessNode& node) override {
        node.object->accept(*this);               // push record onto stack
        int nameIdx = chunk().addName(node.field);
        if (node.isCalled) {
            for (auto& arg : node.arguments) {
                arg.value->accept(*this);
            }
            chunk().emit(Opcode::CALL_METHOD, nameIdx);
            chunk().emit(Opcode::NOP, static_cast<int32_t>(node.arguments.size()));
        } else {
            chunk().emit(Opcode::MEMBER_GET, nameIdx); // pop + push field value
        }
    }

    void visit(IndexAccessNode& node) override {
        if (const auto* id = dynamic_cast<const IdentifierNode*>(node.target.get());
            id && (node.indices.size() == 1 || node.indices.size() == 2)) {
            bool emitted = tryInPlace(Opcode::INDEX_GET_VAR, id->name, node.indices.size(),
                                      node.location, [&] {
                for (auto& index : node.indices) index->accept(*this);
            });
            if (emitted) return;
        }
        node.target->accept(*this);
        if (node.indices.size() == 1) {
            node.indices[0]->accept(*this);
            chunk().curLoc = node.location;
            chunk().emit(Opcode::INDEX_GET);
        } else if (node.indices.size() == 2) {
            node.indices[0]->accept(*this);
            node.indices[1]->accept(*this);
            chunk().curLoc = node.location;
            chunk().emit(Opcode::INDEX_GET_2D);
        } else {
            throw CompilerError("IndexAccessNode: unsupported index count " +
                                std::to_string(node.indices.size()));
        }
    }

    void visit(SliceNode& node) override {
        if (node.slices.empty()) {
            throw CompilerError("SliceNode: no slice specifications");
        }
        node.target->accept(*this);
        for (const SliceSpec& spec : node.slices) {
            if (spec.start.has_value()) (*spec.start)->accept(*this); else chunk().emit(Opcode::LOAD_NULL);
            if (spec.end.has_value())   (*spec.end)->accept(*this);   else chunk().emit(Opcode::LOAD_NULL);
        }
        chunk().curLoc = node.location;
        chunk().emit(Opcode::SLICE_ND, static_cast<int32_t>(node.slices.size()));
    }

    void visit(LambdaNode& node) override {
        // Create a new CompilerState for the lambda body
        pushState("<lambda>", /*isTopLevel=*/false);
        CompilerState* lambdaState = current_;
        lambdaState->chunk->arity = static_cast<int>(node.params.size());
        if (!node.params.empty() && node.params.back().isVariadic) {
            lambdaState->chunk->runtimeVariadic = true;
            lambdaState->chunk->variadicIsVec = node.params.back().type.value_or(RhoType::Unknown) == RhoType::Vec;
        }

        // Parameters become the first locals
        for (auto& param : node.params) {
            RhoType paramType = param.type.value_or(RhoType::Unknown);
            int slot = addLocal(param.name, paramType);
            if (!param.isVariadic) emitParamCoerce(slot, paramType);
        }
        lambdaState->chunk->numLocals = static_cast<int>(lambdaState->locals.size());

        // Compile body
        if (node.isExpression) {
            node.body->accept(*this);
            chunk().emit(Opcode::RETURN);
        } else {
            // body is a BlockNode wrapped as ExprNode — accept it directly
            node.body->accept(*this);
            chunk().emit(Opcode::RETURN_NULL);
        }

        // Capture upvalue descriptors into the chunk
        for (auto& uv : lambdaState->upvalues) {
            lambdaState->chunk->upvalueDescs.push_back({uv.isLocal, uv.index});
        }
        // numLocals is the high-water mark from addLocal(); do NOT reset to
        // locals.size() which may be smaller after endScope() calls.

        std::shared_ptr<Chunk> innerChunk = lambdaState->chunk;
        popState();

        // Store the inner chunk as a RhoFunction constant in the outer chunk.
        // The "__compiled__" marker lets the VM detect this as bytecode.
        std::unordered_map<std::string, RhoValue> compiledMarker;
        compiledMarker["__compiled__"] = int64_t(1);
        compiledMarker["__upvalue_id__"] = int64_t(0); // placeholder; real ID assigned by MAKE_CLOSURE
        auto fn = std::make_shared<RhoFunction>(
            std::vector<std::string>{},  // params by name not needed in bytecode path
            std::static_pointer_cast<void>(innerChunk),
            node.isExpression,
            compiledMarker
        );
        int constIdx = chunk().addConstant(RhoValue{fn});
        chunk().emit(Opcode::MAKE_CLOSURE, constIdx);
    }

    
    // ASTVisitor – Statements
    

    void visit(VarDeclNode& node) override {
        // Compile initializer
        if (node.initializer) {
            node.initializer->accept(*this);
        } else {
            chunk().emit(Opcode::LOAD_NULL);
        }

        // Optional type coercion
        if (node.type != RhoType::Unknown && node.type != RhoType::Null) {
            chunk().emit(Opcode::COERCE, static_cast<int32_t>(node.type));
        }

        if (isGlobalScope()) {
            int nameIdx = chunk().addName(node.name);
            chunk().emit(Opcode::STORE_GLOBAL, nameIdx);
            globalTypes_[node.name] = node.type;
        } else {
            int localIdx = addLocal(node.name, node.type);
            chunk().emit(Opcode::STORE_LOCAL, localIdx);
        }
    }

    void visit(AssignmentNode& node) override {
        if (node.indices.empty()) {
            // Simple variable assignment
            if (tryAppend(node)) return;
            node.value->accept(*this);
            emitStore(node.name, /*typed=*/true);
        } else if (node.indices.size() <= 2 &&
                   tryInPlace(Opcode::INDEX_SET_VAR, node.name, node.indices.size(),
                              node.location, [&] {
                       for (auto& index : node.indices) index->accept(*this);
                       node.value->accept(*this);
                   })) {
            return;
        } else if (node.indices.size() == 1) {
            // v[i] = value
            emitLoad(node.name);
            node.indices[0]->accept(*this);
            node.value->accept(*this);
            chunk().curLoc = node.location;
            chunk().emit(Opcode::INDEX_SET);
            emitStore(node.name);   // value types: store the updated container back
        } else if (node.indices.size() == 2) {
            // m[i, j] = value
            emitLoad(node.name);
            node.indices[0]->accept(*this);
            node.indices[1]->accept(*this);
            node.value->accept(*this);
            chunk().curLoc = node.location;
            chunk().emit(Opcode::INDEX_SET_2D);
            emitStore(node.name);
        } else {
            throw CompilerError("AssignmentNode: unsupported index count");
        }
    }

    void visit(TupleDestructureNode& node) override {
        // rhs stays on the stack; each target reads rhs[i], coerces and stores.
        // shortcut: no size-mismatch check (the Evaluator raises one), add a
        // TUPLE_LEN check opcode if scripts depend on that error.
        node.rhs->accept(*this);
        for (size_t i = 0; i < node.targets.size(); ++i) {
            const auto& t = node.targets[i];
            chunk().emit(Opcode::DUP);
            chunk().emit(Opcode::LOAD_CONST, chunk().addConstant(RhoValue{static_cast<int64_t>(i)}));
            chunk().emit(Opcode::INDEX_GET);
            if (t.type != RhoType::Unknown && t.type != RhoType::Null)
                chunk().emit(Opcode::COERCE, static_cast<int32_t>(t.type));
            if (isGlobalScope()) {
                chunk().emit(Opcode::STORE_GLOBAL, chunk().addName(t.name));
                globalTypes_[t.name] = t.type;
            } else {
                chunk().emit(Opcode::STORE_LOCAL, addLocal(t.name, t.type));
            }
        }
        chunk().emit(Opcode::POP);
    }

    void visit(ExprStmtNode& node) override {
        node.expression->accept(*this);
        chunk().emit(Opcode::POP);
    }

    void visit(ReturnNode& node) override {
        if (node.value) {
            node.value->accept(*this);
            chunk().emit(Opcode::RETURN);
        } else {
            chunk().emit(Opcode::RETURN_NULL);
        }
    }

    void visit(BlockNode& node) override {
        beginScope();
        for (auto& stmt : node.statements) {
            stmt->accept(*this);
        }
        endScope();
    }

    void visit(FunctionDeclNode& node) override {
        // Compile function body into a new chunk
        pushState(node.name, /*isTopLevel=*/false);
        CompilerState* fnState = current_;
        fnState->chunk->arity = static_cast<int>(node.params.size());

        // Parameters become the first locals in the function chunk
        for (auto& param : node.params) {
            int slot = addLocal(param.name, param.type);
            if (!param.isVariadic) emitParamCoerce(slot, param.type);
        }
        fnState->chunk->numLocals = static_cast<int>(fnState->locals.size());

        // Compile body statements without an extra scope (params already in scope)
        for (auto& stmt : node.body->statements) {
            stmt->accept(*this);
        }
        // Implicit return null at end of function
        chunk().emit(Opcode::RETURN_NULL);

        // Capture upvalue descriptors
        for (auto& uv : fnState->upvalues) {
            fnState->chunk->upvalueDescs.push_back({uv.isLocal, uv.index});
        }
        // numLocals is already the high-water mark tracked by addLocal(); do NOT
        // overwrite it with the (shrunken) locals.size() after endScope() calls.

        // Store param types
        for (auto& param : node.params) {
            fnState->chunk->paramTypes.push_back(param.type);
        }

        std::shared_ptr<Chunk> innerChunk = fnState->chunk;
        popState();

        // Create the RhoFunction constant with "__compiled__" marker.
        std::unordered_map<std::string, RhoValue> compiledMarker;
        compiledMarker["__compiled__"] = int64_t(1);
        compiledMarker["__upvalue_id__"] = int64_t(0);
        auto fn = std::make_shared<RhoFunction>(
            std::vector<std::string>{},
            std::static_pointer_cast<void>(innerChunk),
            /*isExpr=*/false,
            compiledMarker
        );
        int constIdx = chunk().addConstant(RhoValue{fn});
        chunk().emit(Opcode::MAKE_CLOSURE, constIdx);

        // Bind the function to the global (functions are always globals)
        int nameIdx = chunk().addName(node.name);
        chunk().emit(Opcode::STORE_GLOBAL, nameIdx);
    }

    void visit(IfStmtNode& node) override {
        node.condition->accept(*this);

        int jumpFalse = emitJumpIfFalse();

        // Then branch
        for (auto& stmt : node.thenBranch->statements) {
            stmt->accept(*this);
        }

        if (node.elseBranch) {
            int jumpEnd = chunk().emitJump(Opcode::JUMP);
            chunk().patchJump(jumpFalse);
            for (auto& stmt : node.elseBranch->statements) {
                stmt->accept(*this);
            }
            chunk().patchJump(jumpEnd);
        } else {
            chunk().patchJump(jumpFalse);
        }
    }

    void visit(WhileLoopNode& node) override {
        // Save outer loop context
        int savedLoopStart             = current_->loopStart;
        std::vector<int> savedBreaks   = std::move(current_->breakJumps);
        std::vector<int> savedContinues = std::move(current_->continueJumps);
        current_->breakJumps.clear();
        current_->continueJumps.clear();
        const int savedLoopTries = std::exchange(current_->loopTries, current_->openTries);
        const int savedLoopUsings = std::exchange(current_->loopUsings, current_->openUsings);

        int loopStart = chunk().currentPos();
        current_->loopStart = loopStart;

        node.condition->accept(*this);
        int jumpExit = emitJumpIfFalse();

        // Body
        beginScope();
        for (auto& stmt : node.body->statements) {
            stmt->accept(*this);
        }
        endScope();

        chunk().emit(Opcode::JUMP, loopStart);

        int exitPos = chunk().currentPos();
        chunk().patchJump(jumpExit);

        // Patch break jumps to exit
        for (int idx : current_->breakJumps) {
            chunk().patchJumpTo(idx, exitPos);
        }
        // Patch continue jumps to loop start
        for (int idx : current_->continueJumps) {
            chunk().patchJumpTo(idx, loopStart);
        }

        // Restore outer loop context
        current_->loopStart     = savedLoopStart;
        current_->breakJumps    = std::move(savedBreaks);
        current_->continueJumps = std::move(savedContinues);
        current_->loopTries     = savedLoopTries;
        current_->loopUsings    = savedLoopUsings;
    }

    void visit(ForLoopNode& node) override {
        // Save outer loop context
        int savedLoopStart              = current_->loopStart;
        std::vector<int> savedBreaks    = std::move(current_->breakJumps);
        std::vector<int> savedContinues = std::move(current_->continueJumps);
        current_->breakJumps.clear();
        current_->continueJumps.clear();
        const int savedLoopTries = std::exchange(current_->loopTries, current_->openTries);
        const int savedLoopUsings = std::exchange(current_->loopUsings, current_->openUsings);

        // Compile iterable and create the iterator
        node.iterable->accept(*this);
        chunk().emit(Opcode::MAKE_ITER);

        // Loop header
        int loopStart = chunk().currentPos();
        current_->loopStart = loopStart;

        // ITER_NEXT: if exhausted, jump to exit (operand patched below)
        int iterNextIdx = chunk().emit(Opcode::ITER_NEXT, 0 /*placeholder*/);

        // Iterator variable lives inside the loop scope
        beginScope();
        int iterVarIdx = addLocal(node.iterVar, RhoType::Unknown);
        chunk().emit(Opcode::STORE_LOCAL, iterVarIdx);

        // Compile loop body statements
        for (auto& stmt : node.body->statements) {
            stmt->accept(*this);
        }

        endScope();  // pops iterVar local

        // Jump back to loop header
        chunk().emit(Opcode::JUMP, loopStart);

        // Patch ITER_NEXT exit to current position
        int exitPos = chunk().currentPos();
        chunk().patchJumpTo(iterNextIdx, exitPos);

        // Pop the iterator off the stack
        chunk().emit(Opcode::ITER_POP);

        int afterIterPop = chunk().currentPos();

        // Patch break jumps to after ITER_POP
        for (int idx : current_->breakJumps) {
            chunk().patchJumpTo(idx, afterIterPop);
        }
        // Patch continue jumps to loop header (re-check iterator)
        for (int idx : current_->continueJumps) {
            chunk().patchJumpTo(idx, loopStart);
        }

        // Restore outer loop context
        current_->loopStart     = savedLoopStart;
        current_->breakJumps    = std::move(savedBreaks);
        current_->continueJumps = std::move(savedContinues);
        current_->loopTries     = savedLoopTries;
        current_->loopUsings    = savedLoopUsings;
    }

    /** break/continue jump past the end of every try and using inside the loop. */
    void leaveLoopBlocks() {
        for (int i = current_->loopUsings; i < current_->openUsings; ++i)
            chunk().emit(Opcode::USING_EXIT);
        for (int i = current_->loopTries; i < current_->openTries; ++i)
            chunk().emit(Opcode::TEAR_DOWN_TRY);
    }

    void visit(BreakNode& /*node*/) override {
        leaveLoopBlocks();
        int jumpIdx = chunk().emitJump(Opcode::JUMP);
        current_->breakJumps.push_back(jumpIdx);
    }

    void visit(ContinueNode& /*node*/) override {
        leaveLoopBlocks();
        if (current_->loopStart >= 0) {
            // Jump directly to loop start if already known
            chunk().emit(Opcode::JUMP, current_->loopStart);
        } else {
            // Will be patched later
            int jumpIdx = chunk().emitJump(Opcode::JUMP);
            current_->continueJumps.push_back(jumpIdx);
        }
    }

    void visit(ThrowNode& node) override {
        node.expression->accept(*this);
        chunk().emit(Opcode::THROW);
    }

    void visit(TryCatchNode& node) override {
        // SETUP_TRY(catch_target) — patched after try body
        int setupTryIdx = chunk().emit(Opcode::SETUP_TRY, 0 /*placeholder*/);

        // Compile try body
        ++current_->openTries;
        node.tryBody->accept(*this);
        --current_->openTries;

        // Tear down the try frame if no exception
        chunk().emit(Opcode::TEAR_DOWN_TRY);

        // Jump over the catch block
        int jumpEnd = chunk().emitJump(Opcode::JUMP);

        // Patch SETUP_TRY to point here (catch block start)
        chunk().patchJump(setupTryIdx);

        // Catch block
        beginScope();
        int catchVarIdx = addLocal(node.catchClause.exceptionVar, RhoType::Unknown);
        chunk().emit(Opcode::CATCH_BIND, catchVarIdx);

        node.catchClause.body->accept(*this);

        endScope();

        // Patch end jump
        chunk().patchJump(jumpEnd);
    }

    void visit(MatchStmtNode& node) override {
        // Compile scrutinee; it stays on stack as comparison base
        node.scrutinee->accept(*this);

        std::vector<int> endJumps;

        for (auto& matchCase : node.cases) {
            if (matchCase.pattern) {
                // DUP scrutinee, compile pattern, compare
                chunk().emit(Opcode::DUP);
                matchCase.pattern->accept(*this);
                chunk().emit(Opcode::MATCH_EQ);
                int jumpNextCase = chunk().emitJump(Opcode::JUMP_IF_FALSE);

                // Pattern matched — compile body
                matchCase.body->accept(*this);

                // Jump to end
                int jumpEnd = chunk().emitJump(Opcode::JUMP);
                endJumps.push_back(jumpEnd);

                // Patch "skip this case" jump
                chunk().patchJump(jumpNextCase);
            } else {
                // Wildcard: always matches
                matchCase.body->accept(*this);

                int jumpEnd = chunk().emitJump(Opcode::JUMP);
                endJumps.push_back(jumpEnd);
            }
        }

        // Every path (matched, wildcard, no match) leaves the scrutinee on the stack
        for (int idx : endJumps) {
            chunk().patchJump(idx);
        }
        chunk().emit(Opcode::POP);
    }

    void visit(UsingNode& node) override {
        // Compile resource expression
        node.resourceExpr->accept(*this);

        // Bind resource to a local (or global)
        if (isGlobalScope()) {
            int nameIdx = chunk().addName(node.varName);
            chunk().emit(Opcode::STORE_GLOBAL, nameIdx);
        } else {
            int localIdx = addLocal(node.varName, RhoType::Unknown);
            chunk().emit(Opcode::STORE_LOCAL, localIdx);
        }

        // The VM keeps the resource, so reassigning the variable does not change what gets closed
        emitLoad(node.varName);
        chunk().emit(Opcode::USING_ENTER);

        ++current_->openUsings;
        node.body->accept(*this);
        --current_->openUsings;

        chunk().emit(Opcode::USING_EXIT);
    }

    void visit(IncludeNode& node) override {
        // Builtin module with no .rho file: bind each requested function to a
        // wrapper so bare calls (`now()`) keep working.
        if (node.moduleName == "datetime") {
            auto& builtins = Builtins::instance();
            for (const auto& spec : node.symbols) {
                const std::string imported = spec.getImportedName();
                if (builtins.isModuleConstant("datetime", spec.symbolName)) {
                    chunk().emit(Opcode::LOAD_MODULE_CONST, chunk().addName("datetime." + spec.symbolName));
                    chunk().emit(Opcode::STORE_GLOBAL, chunk().addName(imported));
                } else {
                    moduleImports_[imported] = "datetime." + spec.symbolName;
                }
            }
            chunk().emit(Opcode::NOP);
            return;
        }
        if (node.moduleName == "sqlite") {
            sqlite::include(node.symbols, node.location);
            chunk().emit(Opcode::NOP);
            return;
        }
        if (!loader_)
            throw CompilerError("include '" + node.moduleName + "' needs a module loader");
        if (!isGlobalScope())
            throw CompilerError("include is only supported at top level in the VM");

        // Inline the module's code once; its functions/variables become globals.
        // shortcut: no namespacing, so private helpers of two modules with the
        // same name collide; upgrade to per-module name prefixes if that bites.
        if (includedModules_.insert(node.moduleName).second) {
            ProgramNode* module = loader_->loadModule(node.moduleName, node.location);
            prescan(*module);
            module->accept(*this);
        }
        for (const auto& spec : node.symbols) {
            if (spec.alias.empty() || spec.alias == spec.symbolName) continue;
            chunk().emit(Opcode::LOAD_GLOBAL, chunk().addName(spec.symbolName));
            chunk().emit(Opcode::STORE_GLOBAL, chunk().addName(spec.alias));
            auto it = funcDecls_.find(spec.symbolName);
            if (it != funcDecls_.end()) funcDecls_[spec.alias] = it->second;
        }
    }

    void visit(ProgramNode& node) override {
        for (auto& stmt : node.statements) {
            stmt->accept(*this);
        }
    }

private:

    // Includes, call binding

    std::shared_ptr<ModuleLoader>                         loader_;
    std::unordered_map<std::string, const FunctionDeclNode*> funcDecls_;
    std::unordered_set<std::string>                       includedModules_;
    std::unordered_map<std::string, std::string>          moduleImports_;  ///< bare name -> "module.func" (builtin-module includes)

    /** Record top-level `fun` declarations so calls can be bound before the definition. */
    void prescan(ProgramNode& program) {
        for (auto& stmt : program.statements) {
            if (auto* fn = dynamic_cast<FunctionDeclNode*>(stmt.get()))
                funcDecls_[fn->name] = fn;
        }
    }

    /** Emit KW_NAMES before a builtin/module call when any argument is named. */
    void emitKwNames(const std::vector<CallArg>& args) {
        bool any = false;
        std::string names;
        for (size_t i = 0; i < args.size(); ++i) {
            if (i) names += ',';
            names += args[i].name;
            any = any || !args[i].name.empty();
        }
        if (any)
            chunk().emit(Opcode::KW_NAMES, chunk().addConstant(RhoValue{names}));
    }

    static bool needsBinding(const FunctionDeclNode& decl, const std::vector<CallArg>& args) {
        if (args.size() != decl.params.size()) return true;
        for (const auto& a : args) if (!a.name.empty()) return true;
        for (const auto& p : decl.params) if (p.isVariadic) return true;
        return false;
    }

    /** Declared int / float64 params convert the other numeric type at call time (as the Evaluator does). */
    void emitParamCoerce(int slot, RhoType type) {
        if (type == RhoType::Int)
            chunk().emit(Opcode::COERCE_LOCAL, slot << 1);
        else if (type == RhoType::Float64)
            chunk().emit(Opcode::COERCE_LOCAL, (slot << 1) | 1);
    }

    /** Emit a runtime ArgumentError (kept lazy, like the Evaluator, so dead code never fails). */
    void emitArgError(const std::string& fn, const std::string& msg) {
        chunk().emit(Opcode::LOAD_CONST, chunk().addConstant(RhoValue{fn + ": " + msg}));
        chunk().emit(Opcode::THROW);
    }

    /**
     * Push one value per parameter of `decl`, in parameter order, binding
     * keyword args, positional args, variadic packs and defaults like
     * Evaluator::bindArguments. shortcut: arguments are evaluated in
     * parameter order, not keyword-first as in the Evaluator; only matters
     * for argument expressions with side effects.
     */
    void emitBoundArgs(const FunctionDeclNode& decl, std::vector<CallArg>& args) {
        const auto& params = decl.params;
        std::vector<CallArg*> bound(params.size(), nullptr);
        std::vector<bool> used(args.size(), false);

        for (size_t ai = 0; ai < args.size(); ++ai) {
            if (args[ai].name.empty()) continue;
            size_t pi = 0;
            while (pi < params.size() && params[pi].name != args[ai].name) ++pi;
            if (pi == params.size()) {
                emitArgError(decl.name, "unknown keyword argument '" + args[ai].name + "'");
                return;
            }
            if (bound[pi]) {
                emitArgError(decl.name, "argument '" + args[ai].name + "' given multiple values");
                return;
            }
            bound[pi] = &args[ai];
            used[ai] = true;
        }

        std::vector<CallArg*> positional;
        for (size_t ai = 0; ai < args.size(); ++ai)
            if (args[ai].name.empty() && !used[ai]) positional.push_back(&args[ai]);

        size_t cursor = 0;
        bool sawVariadic = false;
        std::vector<std::vector<CallArg*>> variadicArgs(params.size());
        for (size_t pi = 0; pi < params.size(); ++pi) {
            if (bound[pi]) continue;
            if (params[pi].isVariadic) {
                while (cursor < positional.size()) variadicArgs[pi].push_back(positional[cursor++]);
                sawVariadic = true;
                continue;
            }
            if (cursor < positional.size()) bound[pi] = positional[cursor++];
            else break;
        }
        if (!sawVariadic && cursor < positional.size()) {
            emitArgError(decl.name, "too many positional arguments (got " +
                         std::to_string(positional.size()) + ", function has " +
                         std::to_string(params.size()) + " parameter(s))");
            return;
        }

        for (size_t pi = 0; pi < params.size(); ++pi) {
            if (params[pi].isVariadic && !bound[pi]) {
                for (auto* a : variadicArgs[pi]) a->value->accept(*this);
                int n = static_cast<int>(variadicArgs[pi].size());
                chunk().emit(params[pi].type == RhoType::Vec ? Opcode::BUILD_VEC : Opcode::BUILD_ARR, n);
            } else if (bound[pi]) {
                bound[pi]->value->accept(*this);
            } else if (params[pi].defaultValue) {
                params[pi].defaultValue->accept(*this);
            } else {
                emitArgError(decl.name, "missing required argument '" + params[pi].name + "'");
                return;
            }
        }
    }

    
    // State management
    

    CompilerState*                              current_ = nullptr;
    std::vector<std::unique_ptr<CompilerState>> stateStack_;

    void pushState(const std::string& name, bool isTopLevel) {
        auto state = std::make_unique<CompilerState>(name, isTopLevel);
        state->enclosing = current_;
        current_ = state.get();
        stateStack_.push_back(std::move(state));
    }

    void popState() {
        assert(!stateStack_.empty());
        stateStack_.pop_back();
        current_ = stateStack_.empty() ? nullptr : stateStack_.back().get();
    }

    
    // Chunk accessor
    

    Chunk& chunk() {
        assert(current_ != nullptr);
        return *current_->chunk;
    }

    bool isGlobalScope() const {
        return current_->isTopLevel && current_->scopeDepth == 0;
    }

    
    // Scope helpers
    

    void beginScope() {
        ++current_->scopeDepth;
    }

    void endScope() {
        assert(current_->scopeDepth > 0);

        // Locals live at pre-allocated stack slots (bp + index) and must NOT be
        // POPped when their scope exits — the slot simply becomes dead and the
        // compiler stops generating references to it.  The frame is cleaned up as
        // a whole on RETURN / HALT.  Slot indices are reused automatically because
        // addLocal() assigns idx = current locals.size(), and we shrink the list
        // here without emitting any POP instructions.
        int depth = current_->scopeDepth;
        while (!current_->locals.empty() &&
               current_->locals.back().depth == depth) {
            current_->locals.pop_back();
        }

        --current_->scopeDepth;
    }

    
    // Local / upvalue resolution
    

    /**
     * @brief Add a local variable to the current scope.
     * @return Index of the new local slot.
     */
    int addLocal(const std::string& name, RhoType type) {
        current_->locals.push_back({name, type, current_->scopeDepth});
        int idx = static_cast<int>(current_->locals.size()) - 1;
        if (idx + 1 > current_->chunk->numLocals) {
            current_->chunk->numLocals = idx + 1;
        }
        return idx;
    }

    /**
     * @brief Search for a local by name in the given state.
     * @return Slot index or -1 if not found.
     */
    static int resolveLocal(CompilerState* state, const std::string& name) {
        for (int i = static_cast<int>(state->locals.size()) - 1; i >= 0; --i) {
            if (state->locals[i].name == name) {
                return i;
            }
        }
        return -1;
    }

    /**
     * @brief Add an upvalue record to the given state.
     * @return Upvalue index.
     */
    static int addUpvalue(CompilerState* state, bool isLocal, int index,
                          const std::string& name) {
        // Check if already captured
        for (int i = 0; i < static_cast<int>(state->upvalues.size()); ++i) {
            auto& uv = state->upvalues[i];
            if (uv.isLocal == isLocal && uv.index == index) {
                return i;
            }
        }
        state->upvalues.push_back({isLocal, index, name});
        return static_cast<int>(state->upvalues.size()) - 1;
    }

    /**
     * @brief Recursively resolve an upvalue, walking up the enclosing chain.
     * @return Upvalue index in the current function's upvalue table, or -1.
     */
    static int resolveUpvalue(CompilerState* state, const std::string& name) {
        if (state->enclosing == nullptr) {
            return -1; // reached the top without finding the variable
        }

        // Is it a local in the immediately enclosing function?
        int localIdx = resolveLocal(state->enclosing, name);
        if (localIdx != -1) {
            return addUpvalue(state, /*isLocal=*/true, localIdx, name);
        }

        // Recurse upward
        int upvalIdx = resolveUpvalue(state->enclosing, name);
        if (upvalIdx != -1) {
            return addUpvalue(state, /*isLocal=*/false, upvalIdx, name);
        }

        return -1;
    }

    
    // Emit load / store for a named variable (handles local/upvalue/global)
    

    /**
     * Compiles the operands and accesses the variable in place. The other path
     * snapshots the variable before evaluating them, so it is kept when they can
     * run user code that may reassign it. Returns false with nothing emitted.
     */
    template <class CompileOperands>
    bool tryInPlace(Opcode op, const std::string& name, size_t dims, SourceLocation loc,
                    CompileOperands&& compileOperands) {
        const size_t mark = chunk().code.size();
        const int label = chunk().labelPos;
        compileOperands();

        VarKind kind = VarKind::Local;
        int index = resolveLocal(current_, name);
        if (index == -1) {
            kind = VarKind::Upvalue;
            index = resolveUpvalue(current_, name);
        }
        if (index == -1) {
            kind = VarKind::Global;
            index = chunk().addName(name);
        }

        Chunk& c = chunk();
        if (kind != VarKind::Local && callsUserCode(c, mark)) {
            c.code.erase(c.code.begin() + mark, c.code.end());
            c.locs.erase(c.locs.begin() + mark, c.locs.end());
            c.labelPos = label;
            return false;
        }
        c.curLoc = loc;
        c.emit(op, (static_cast<int32_t>(kind) << 28) |
                   (static_cast<int32_t>(dims) << 24) | index);
        return true;
    }

    /** `x = string.concat(x, a, ...)` appends to x, so building a string in a loop stays linear. */
    bool tryAppend(AssignmentNode& node) {
        constexpr size_t maxPieces = 15;  // the dims field of the operand has 4 bits
        const auto* call = dynamic_cast<const MemberAccessNode*>(node.value.get());
        if (!call || !call->isCalled || call->object != "string" || call->member != "concat")
            return false;
        const auto& args = call->arguments;
        if (args.size() < 2 || args.size() - 1 > maxPieces) return false;
        for (const auto& arg : args)
            if (!arg.name.empty()) return false;
        const auto* head = dynamic_cast<const IdentifierNode*>(args.front().value.get());
        if (!head || head->name != node.name) return false;

        return tryInPlace(Opcode::APPEND_VAR, node.name, args.size() - 1, call->location, [&] {
            for (size_t i = 1; i < args.size(); ++i) args[i].value->accept(*this);
        });
    }

    static bool callsUserCode(const Chunk& c, size_t from) {
        for (size_t i = from; i < c.code.size(); ++i) {
            const Opcode op = c.code[i].op;
            if (op == Opcode::CALL || op == Opcode::CALL_GLOBAL || op == Opcode::CALL_METHOD)
                return true;
            if (op == Opcode::CALL_MODULE) {
                const std::string& name = c.names[static_cast<size_t>(c.code[i].operand)];
                if (name == "array.sort" || name == "array.map" ||
                    name == "array.filter" || name == "array.reduce")
                    return true;
            }
        }
        return false;
    }

    void emitLoad(const std::string& name) {
        int localIdx = resolveLocal(current_, name);
        if (localIdx != -1) {
            chunk().emit(Opcode::LOAD_LOCAL, localIdx);
            return;
        }
        int upvalIdx = resolveUpvalue(current_, name);
        if (upvalIdx != -1) {
            chunk().emit(Opcode::LOAD_UPVALUE, upvalIdx);
            return;
        }
        int nameIdx = chunk().addName(name);
        chunk().emit(Opcode::LOAD_GLOBAL, nameIdx);
    }

    static bool isCheckedType(RhoType t) { return t != RhoType::Unknown && t != RhoType::Null; }

    /**
     * @param typed Plain assignment `x = v`: check v against the declared type like
     *        SymbolTable::assign does. shortcut: upvalue (captured) targets and
     *        globals declared after the function that assigns them are unchecked.
     */
    void emitStore(const std::string& name, bool typed = false) {
        int localIdx = resolveLocal(current_, name);
        if (localIdx != -1) {
            RhoType t = current_->locals[localIdx].type;
            if (fuseUpdate(name, Opcode::LOAD_LOCAL, localIdx, typed ? t : RhoType::Unknown)) return;
            if (typed && isCheckedType(t)) {
                chunk().emit(Opcode::STORE_LOCAL_T, (static_cast<int32_t>(t) << 20) | localIdx);
                chunk().emit(Opcode::NOP, chunk().addName(name));
            } else {
                chunk().emit(Opcode::STORE_LOCAL, localIdx);
            }
            return;
        }
        int upvalIdx = resolveUpvalue(current_, name);
        if (upvalIdx != -1) {
            chunk().emit(Opcode::STORE_UPVALUE, upvalIdx);
            return;
        }
        int nameIdx = chunk().addName(name);
        auto gt = globalTypes_.find(name);
        const RhoType want = typed && gt != globalTypes_.end() ? gt->second : RhoType::Unknown;
        if (fuseUpdate(name, Opcode::LOAD_GLOBAL, nameIdx, want)) return;
        if (typed && gt != globalTypes_.end() && isCheckedType(gt->second))
            chunk().emit(Opcode::STORE_GLOBAL_T, (static_cast<int32_t>(gt->second) << 20) | nameIdx);
        else
            chunk().emit(Opcode::STORE_GLOBAL, nameIdx);
    }

    /** Rewrites `LOAD x; ADD_CONST/SUB_CONST k` + the pending store of x into one instruction. */
    bool fuseUpdate(const std::string& name, Opcode load, int index, RhoType want) {
        Chunk& c = chunk();
        const size_t size = c.code.size();
        if (size < 1 || !canFuse(c) || index > 0xFFFFF) return false;
        const Instruction op = c.code[size - 1];
        bool add = false;
        size_t start = size - 1;  // first instruction being replaced
        if (load == Opcode::LOAD_LOCAL) {  // already a single LOAD_LOCAL + constant
            if ((op.op != Opcode::ADD_LOCAL_CONST && op.op != Opcode::SUB_LOCAL_CONST) ||
                op.operand != index)
                return false;
            add = op.op == Opcode::ADD_LOCAL_CONST;
        } else {
            if (size < 2 || c.labelPos == static_cast<int>(size) - 1) return false;
            const Instruction source = c.code[size - 2];
            if ((op.op != Opcode::ADD_CONST && op.op != Opcode::SUB_CONST) ||
                source.op != load || source.operand != index)
                return false;
            add = op.op == Opcode::ADD_CONST;
            start = size - 2;
        }

        const Opcode fused = load == Opcode::LOAD_LOCAL
            ? (add ? Opcode::INC_LOCAL : Opcode::DEC_LOCAL)
            : (add ? Opcode::INC_GLOBAL : Opcode::DEC_GLOBAL);
        const RhoType checked = isCheckedType(want) ? want : RhoType::Unknown;
        const SourceLocation variableLoc = c.locs[start];
        const SourceLocation operatorLoc = c.locs[size - 1];
        const int constant = load == Opcode::LOAD_LOCAL ? op.aux : op.operand;
        c.code.resize(start);
        c.locs.resize(start);
        c.curLoc = operatorLoc;
        const int at = c.emit(fused, (static_cast<int32_t>(checked) << 20) | index);
        c.code[at].aux = static_cast<uint16_t>(constant);
        c.curLoc = variableLoc;
        c.emit(Opcode::NOP, c.addName(name));
        c.curLoc = operatorLoc;
        return true;
    }

    std::unordered_map<std::string, RhoType> globalTypes_;  ///< declared type of top-level variables
};

} // namespace Rhodesia

#endif // RHODESIA_COMPILER_HPP
