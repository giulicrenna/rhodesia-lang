/**
 * @file Evaluator.hpp
 * @brief AST Interpreter for Rhodesia language
 *
 * Implements the Visitor pattern to evaluate AST nodes.
 * Uses Eigen for all matrix/vector operations.
 */

#ifndef RHODESIA_EVALUATOR_HPP
#define RHODESIA_EVALUATOR_HPP

#include "AST.hpp"
#include "RhoValue.hpp"
#include "SymbolTable.hpp"
#include "Builtins.hpp"
#include "Error.hpp"
#include "ModuleLoader.hpp"
#include <iostream>
#include <unordered_set>

namespace Rhodesia {

/**
 * @brief Control flow exception for return statements
 */
class ReturnValue : public std::exception {
public:
    explicit ReturnValue(RhoValue val) : value_(std::move(val)) {}
    RhoValue value_;
};

/**
 * @brief Interpreter that evaluates Rhodesia AST
 */
class Evaluator : public ASTVisitor {
public:
    Evaluator() : result_(int64_t(0)), moduleLoader_(std::make_shared<ModuleLoader>()) {}

    // build a child Evaluator that shares the parent's module cache.
    // This keeps sub-module ASTs alive after the child is destroyed, so the
    // raw `const FunctionDeclNode*` pointers stored in functions_ remain valid.
    explicit Evaluator(std::shared_ptr<ModuleLoader> sharedLoader)
        : result_(int64_t(0)), moduleLoader_(std::move(sharedLoader)) {}

    /**
     * @brief Evaluate a program
     * @return Final result value
     */
    RhoValue evaluate(ProgramNode& program) {
        return concurrency::runProgram(forker(), caller(), [&] {
            program.accept(*this);
            return result_;
        });
    }

    /** @brief Call a function value with already evaluated positional arguments. */
    RhoValue callWithValues(const std::shared_ptr<RhoFunction>& func,
                            const std::vector<RhoValue>& values, SourceLocation loc = {}) {
        if (func->isNative()) return func->callNative(values);
        const std::vector<ParamDescriptor> descriptors = descriptorsOf(*func);
        if (values.size() != descriptors.size())
            throw RuntimeError("expected " + std::to_string(descriptors.size()) + " arguments, got "
                               + std::to_string(values.size()), loc);
        return runFunction(*func, descriptors, values, loc);
    }

    /**
     * @brief Access to symbol table for debugging/introspection
     */
    SymbolTable& symbols() { return symbols_; }

    /**
     * @brief Access to module loader
     */
    ModuleLoader& moduleLoader() { return *moduleLoader_; }
    std::shared_ptr<ModuleLoader> moduleLoaderPtr() const { return moduleLoader_; }

    void visit(IntLiteralNode& node) override {
        result_ = node.value;
    }

    void visit(FloatLiteralNode& node) override {
        result_ = node.value;
    }

    void visit(BoolLiteralNode& node) override {
        result_ = node.value;
    }

    void visit(StringLiteralNode& node) override {
        result_ = node.value;
    }

    void visit(NullLiteralNode& node) override {
        result_ = std::make_shared<RhoNull>();
    }

    void visit(VectorLiteralNode& node) override {
        Eigen::VectorXd vec(node.elements.size());
        for (size_t i = 0; i < node.elements.size(); ++i) {
            node.elements[i]->accept(*this);
            // Convert both int and float64 to double for vector storage
            vec(i) = toDouble(result_);
        }
        result_ = vec;
    }

    void visit(MatrixLiteralNode& node) override {
        if (node.rows.empty()) {
            result_ = Eigen::MatrixXd(0, 0);
            return;
        }

        size_t rows = node.rows.size();
        size_t cols = node.rows[0].size();

        Eigen::MatrixXd mat(rows, cols);
        for (size_t i = 0; i < rows; ++i) {
            if (node.rows[i].size() != cols) {
                throw RuntimeError("Matrix rows must have consistent length", node.location);
            }
            for (size_t j = 0; j < cols; ++j) {
                node.rows[i][j]->accept(*this);
                mat(i, j) = toDouble(result_);
            }
        }
        result_ = mat;
    }

    void visit(IdentifierNode& node) override {
        result_ = symbols_.lookup(node.name, node.location);
    }

    void visit(BinaryOpNode& node) override {
        node.left->accept(*this);
        RhoValue left = result_;

        node.right->accept(*this);
        RhoValue right = result_;

        result_ = applyBinaryOp(node.op, left, right, node.location);
    }

    void visit(UnaryOpNode& node) override {
        node.operand->accept(*this);
        RhoValue operand = result_;

        if (node.op == UnaryOp::Neg) {
            result_ = applyNegation(operand, node.location);
        } else if (node.op == UnaryOp::Not) {
            result_ = !isTruthy(operand);
        } else if (node.op == UnaryOp::BitNot) {
            result_ = applyBitNot(operand, node.location);
        }
    }

    void visit(TernaryOpNode& node) override {
        // Evaluate condition
        node.condition->accept(*this);
        bool conditionValue = isTruthy(result_);

        // Only evaluate the corresponding branch (lazy evaluation)
        if (conditionValue) {
            node.trueExpr->accept(*this);
        } else {
            node.falseExpr->accept(*this);
        }
        // result_ is already set by the evaluated branch
    }

    void visit(FunctionCallNode& node) override {
        // Check for built-in functions first
        if (Builtins::instance().isBuiltin(node.name)) {
            ArgEvaluator evalArg = [this](ExprNode& e) {
                e.accept(*this);
                return result_;
            };
            result_ = Builtins::instance().call(node.name, node.arguments,
                                                evalArg, node.location);
            return;
        }

        // Check if it's a variable holding a function (lambda or function value)
        if (symbols_.exists(node.name)) {
            RhoValue maybeFunc = symbols_.lookup(node.name, node.location);
            if (std::holds_alternative<std::shared_ptr<RhoFunction>>(maybeFunc)) {
                auto func = std::get<std::shared_ptr<RhoFunction>>(maybeFunc);
                result_ = callLambda(func, node.arguments, node.location);
                return;
            }
        }

        // Check for user-defined functions
        const auto* funcSig = symbols_.lookupFunction(node.name);
        if (!funcSig) {
            throw RuntimeError::undefinedFunction(node.name, node.location);
        }

        // Build ParamDescriptor list from the declaration's params (which
        // include defaultValue, isVariadic, etc.).
        std::vector<ParamDescriptor> descriptors;
        descriptors.reserve(funcSig->params.size());
        for (const auto& p : funcSig->params) {
            ParamDescriptor d;
            d.name = p.name;
            d.type = p.type;
            d.isVariadic = p.isVariadic;
            d.defaultValue = p.defaultValue;  // shared ownership with the AST
            descriptors.push_back(std::move(d));
        }

        std::vector<RhoValue> bound = bindArguments(descriptors, node.arguments,
                                                   node.name, node.location);

        // Create function scope
        ScopeGuard funcGuard(symbols_);

        // Bind parameters
        for (size_t i = 0; i < descriptors.size(); ++i) {
            symbols_.declare(descriptors[i].name, descriptors[i].type, bound[i], node.location);
        }

        // Execute function body
        try {
            funcSig->declaration->body->accept(*this);
            // If no return statement, return void (0)
            result_ = int64_t(0);
        } catch (const ReturnValue& ret) {
            result_ = ret.value_;
        }
    }

    void visit(MemberAccessNode& node) override {
        // Check if it's a record field access or method call (variable.field / variable.fn())
        if (symbols_.exists(node.object)) {
            RhoValue obj = symbols_.lookup(node.object, node.location);

            // arr/vec/mat .map(fn) — element-wise mapping (always available, no include)
            if (node.member == "map") {
                RhoType rt = getValueType(obj);
                if (rt == RhoType::Arr || rt == RhoType::Vec || rt == RhoType::Mat) {
                    if (!node.isCalled) {
                        throw RuntimeError(".map() requires parentheses and a function argument",
                                           node.location);
                    }
                    if (node.arguments.size() != 1) {
                        throw RuntimeError(".map() expects exactly 1 argument (a function), got "
                                           + std::to_string(node.arguments.size()),
                                           node.location);
                    }
                    if (!node.arguments[0].name.empty()) {
                        throw RuntimeError(".map() does not accept keyword arguments",
                                           node.location);
                    }
                    node.arguments[0].value->accept(*this);
                    if (!std::holds_alternative<std::shared_ptr<RhoFunction>>(result_)) {
                        throw TypeError(".map() argument must be a function (got "
                                        + typeToString(getValueType(result_)) + ")",
                                        node.location);
                    }
                    auto fn = std::get<std::shared_ptr<RhoFunction>>(result_);
                    result_ = applyVecMap(obj, fn, node.location);
                    return;
                }
                // not a vec/mat — fall through to record/module dispatch
            }

            if (std::holds_alternative<std::shared_ptr<RhoRecord>>(obj)) {
                auto rec = std::get<std::shared_ptr<RhoRecord>>(obj);
                RhoValue fieldVal;
                try {
                    fieldVal = rec->getField(node.member);
                } catch (const std::runtime_error& e) {
                    throw RuntimeError(e.what(), node.location);
                }
                // If called with () and the field is a function, invoke it
                if (node.isCalled && std::holds_alternative<std::shared_ptr<RhoFunction>>(fieldVal)) {
                    auto func = std::get<std::shared_ptr<RhoFunction>>(fieldVal);
                    result_ = callLambda(func, node.arguments, node.location);
                } else {
                    result_ = fieldVal;
                }
                return;
            }
        }

        // Check if it's a module constant (e.g., math.PI without arguments)
        if (!node.isCalled && Builtins::instance().isModuleConstant(node.object, node.member)) {
            result_ = Builtins::instance().getModuleConstant(node.object, node.member, node.location);
            return;
        }

        // Handle module.function() calls (e.g., math.zeros(5))
        if (Builtins::instance().isModuleFunction(node.object, node.member)) {
            ArgEvaluator evalArg = [this](ExprNode& e) {
                e.accept(*this);
                return result_;
            };
            result_ = Builtins::instance().callModule(node.object, node.member,
                                                      node.arguments, evalArg, node.location);
            return;
        }

        throw RuntimeError("Unknown module or member: " + node.object + "." + node.member, node.location);
    }

    void visit(ChainedMemberAccessNode& node) override {
        node.object->accept(*this);
        RhoValue obj = result_;

        // arr/vec/mat .map(fn) — element-wise mapping (always available, no include)
        if (node.field == "map") {
            RhoType rt = getValueType(obj);
            if (rt == RhoType::Arr || rt == RhoType::Vec || rt == RhoType::Mat) {
                if (!node.isCalled) {
                    throw RuntimeError(".map() requires parentheses and a function argument",
                                       node.location);
                }
                if (node.arguments.size() != 1) {
                    throw RuntimeError(".map() expects exactly 1 argument (a function), got "
                                       + std::to_string(node.arguments.size()),
                                       node.location);
                }
                if (!node.arguments[0].name.empty()) {
                    throw RuntimeError(".map() does not accept keyword arguments",
                                       node.location);
                }
                node.arguments[0].value->accept(*this);
                if (!std::holds_alternative<std::shared_ptr<RhoFunction>>(result_)) {
                    throw TypeError(".map() argument must be a function (got "
                                    + typeToString(getValueType(result_)) + ")",
                                    node.location);
                }
                auto fn = std::get<std::shared_ptr<RhoFunction>>(result_);
                result_ = applyVecMap(obj, fn, node.location);
                return;
            }
            // not a vec/mat — fall through to record dispatch
        }

        if (!std::holds_alternative<std::shared_ptr<RhoRecord>>(obj)) {
            throw RuntimeError("Chained member access '." + node.field +
                               "' applied to non-record value (type: " +
                               typeToString(getValueType(obj)) + ")", node.location);
        }
        auto rec = std::get<std::shared_ptr<RhoRecord>>(obj);
        RhoValue fieldVal;
        try {
            fieldVal = rec->getField(node.field);
        } catch (const std::runtime_error& e) {
            throw RuntimeError(e.what(), node.location);
        }
        // If called with () and the field is a function, invoke it
        if (node.isCalled && std::holds_alternative<std::shared_ptr<RhoFunction>>(fieldVal)) {
            auto func = std::get<std::shared_ptr<RhoFunction>>(fieldVal);
            result_ = callLambda(func, node.arguments, node.location);
        } else {
            result_ = fieldVal;
        }
    }

    void visit(IndexAccessNode& node) override {
        node.target->accept(*this);
        RhoValue target = result_;

        // Check if this is map access with string key
        if (std::holds_alternative<std::shared_ptr<RhoMap>>(target) && node.indices.size() == 1) {
            node.indices[0]->accept(*this);
            if (rhoHolds<std::string>(result_)) {
                auto map = std::get<std::shared_ptr<RhoMap>>(target);
                result_ = map->get(rhoGet<std::string>(result_));
                return;
            }
        }

        // Check if this is tuple access
        if (std::holds_alternative<std::shared_ptr<RhoTuple>>(target) && node.indices.size() == 1) {
            node.indices[0]->accept(*this);
            size_t idx = toIndex(result_, node.location);
            auto tup = std::get<std::shared_ptr<RhoTuple>>(target);
            try {
                result_ = tup->get(idx);
            } catch (const std::out_of_range& e) {
                throw RuntimeError(e.what(), node.location);
            }
            return;
        }

        // Check if this is array access
        if (std::holds_alternative<std::shared_ptr<RhoArray>>(target) && node.indices.size() == 1) {
            node.indices[0]->accept(*this);
            size_t idx = toIndex(result_, node.location);
            auto arr = std::get<std::shared_ptr<RhoArray>>(target);
            try {
                result_ = arr->get(idx);
            } catch (const std::out_of_range& e) {
                throw RuntimeError(e.what(), node.location);
            }
            return;
        }

        // Otherwise, use numeric indexing (vectors/matrices)
        std::vector<size_t> indices;
        for (auto& idx : node.indices) {
            idx->accept(*this);
            indices.push_back(toIndex(result_, node.location));
        }

        result_ = applyIndexing(target, indices, node.location);
    }

    void visit(SliceNode& node) override {
        node.target->accept(*this);
        RhoValue target = result_;

        // Evaluate slice specifications - now supporting negative indices
        std::vector<EvaluatedSlice> evalSlices;
        for (auto& slice : node.slices) {
            EvaluatedSlice evalSlice;

            if (slice.start.has_value()) {
                slice.start.value()->accept(*this);
                evalSlice.start = toSignedIndex(result_, node.location);  // Keep as int64_t to support negatives
            }

            if (slice.end.has_value()) {
                slice.end.value()->accept(*this);
                evalSlice.end = toSignedIndex(result_, node.location);  // Keep as int64_t to support negatives
            }

            evalSlices.push_back(evalSlice);
        }

        result_ = applySlicing(target, evalSlices, node.location);
    }

    void visit(LambdaNode& node) override {
        // Create a closure by capturing the current environment
        std::unordered_map<std::string, RhoValue> closure;

        // Capture variables from current scope, but avoid circular references
        // by NOT capturing other functions (which may themselves have closures)
        auto allSymbols = symbols_.getAllCurrentScopeSymbols();
        for (const auto& [name, symbol] : allSymbols) {
            // Only capture non-function values to avoid circular references
            // Functions will be resolved at call time via the symbol table
            if (getValueType(symbol.value) != RhoType::Function) {
                closure[name] = symbol.value;
            }
        }

        // Extract parameter names and rich descriptors (for keyword/default/variadic binding)
        std::vector<std::string> paramNames;
        std::vector<ParamDescriptor> descriptors;
        std::vector<RhoType> paramTypes;
        descriptors.reserve(node.params.size());
        for (const auto& param : node.params) {
            paramNames.push_back(param.name);
            ParamDescriptor d;
            d.name = param.name;
            d.type = param.type.value_or(RhoType::Unknown);
            d.isVariadic = param.isVariadic;
            d.defaultValue = param.defaultValue;  // shared ownership with the AST
            descriptors.push_back(std::move(d));
            if (param.type.has_value()) paramTypes.push_back(param.type.value());
        }

        // Create a non-owning shared_ptr to the lambda body
        // The AST node is owned by the parent ProgramNode and lives for the entire execution
        // Using a custom deleter that does nothing to avoid double-free
        std::shared_ptr<void> bodyPtr(node.body.get(), [](void*){});

        // Create RhoFunction with closure
        auto func = std::make_shared<RhoFunction>(
            std::move(paramNames),
            bodyPtr,
            node.isExpression,
            std::move(closure),
            std::move(paramTypes)
        );
        func->setParamDescriptors(std::move(descriptors));

        result_ = func;
    }

    void visit(SetLiteralNode& node) override {
        auto set = std::make_shared<RhoSet>();
        for (auto& elem : node.elements) {
            elem->accept(*this);
            set->add(result_);
        }
        result_ = set;
    }

    void visit(TupleLiteralNode& node) override {
        std::vector<RhoValue> elements;
        elements.reserve(node.elements.size());
        for (auto& elem : node.elements) {
            elem->accept(*this);
            elements.push_back(result_);
        }
        result_ = std::make_shared<RhoTuple>(std::move(elements));
    }

    void visit(RecordLiteralNode& node) override {
        auto record = std::make_shared<RhoRecord>();
        for (auto& [key, valueExpr] : node.fields) {
            valueExpr->accept(*this);
            record->setField(key, result_);
        }
        result_ = record;
    }

    void visit(VarDeclNode& node) override {
        node.initializer->accept(*this);
        // Type check and convert if needed
        RhoType initType = getValueType(result_);

        // Convert value to declared type if compatible
        try {
            result_ = convertToType(result_, node.type, initType, node.location);
        } catch (const TypeError& e) {
            throw TypeError("In declaration of '" + node.name + "': " +
                            typeToString(initType) + " cannot be assigned to " +
                            typeToString(node.type) + getTypeConversionHint(node.type, initType),
                            node.location);
        }

        symbols_.declare(node.name, node.type, result_, node.location);
    }

    void visit(AssignmentNode& node) override {
        if (node.indices.empty()) {
            // Simple assignment
            node.value->accept(*this);
            symbols_.assign(node.name, result_, node.location);
        } else {
            // Indexed assignment
            // First get the current value
            RhoValue current = symbols_.lookup(node.name, node.location);

            // Evaluate the value to assign
            node.value->accept(*this);
            RhoValue newValue = result_;

            // Check if this is map assignment with string key
            if (std::holds_alternative<std::shared_ptr<RhoMap>>(current) && node.indices.size() == 1) {
                node.indices[0]->accept(*this);
                if (rhoHolds<std::string>(result_)) {
                    auto map = std::get<std::shared_ptr<RhoMap>>(current);
                    map->set(rhoGet<std::string>(result_), newValue);
                    // No need to reassign, map is modified in place
                    return;
                }
            }

            // Check if this is array assignment
            if (std::holds_alternative<std::shared_ptr<RhoArray>>(current) && node.indices.size() == 1) {
                node.indices[0]->accept(*this);
                size_t idx = toIndex(result_, node.location);
                auto arr = std::get<std::shared_ptr<RhoArray>>(current);
                try {
                    arr->set(idx, newValue);
                } catch (const std::out_of_range& e) {
                    throw RuntimeError(e.what(), node.location);
                }
                // No need to reassign, array is modified in place
                return;
            }

            // Otherwise, use numeric indexing (vectors/matrices)
            // Evaluate indices
            std::vector<size_t> indices;
            for (auto& idx : node.indices) {
                idx->accept(*this);
                indices.push_back(toIndex(result_, node.location));
            }

            // Apply indexed assignment
            result_ = applyIndexedAssignment(current, indices, newValue, node.location);
            symbols_.assign(node.name, result_, node.location);
        }
    }

    void visit(TupleDestructureNode& node) override {
        node.rhs->accept(*this);
        RhoValue rhs = result_;

        // Unpack tuple
        if (std::holds_alternative<std::shared_ptr<RhoTuple>>(rhs)) {
            auto tup = std::get<std::shared_ptr<RhoTuple>>(rhs);
            if (tup->size() != node.targets.size()) {
                throw RuntimeError("Tuple size mismatch in destructuring: expected " +
                    std::to_string(node.targets.size()) + " but got " +
                    std::to_string(tup->size()), node.location);
            }
            for (size_t i = 0; i < node.targets.size(); i++) {
                RhoValue val = convertToType(tup->get(i), node.targets[i].type,
                    getValueType(tup->get(i)), node.location);
                symbols_.declare(node.targets[i].name, node.targets[i].type, val, node.location);
            }
        }
        // Unpack vector (for functions returning vec)
        else if (rhoHolds<Eigen::VectorXd>(rhs)) {
            const auto& vec = rhoGet<Eigen::VectorXd>(rhs);
            if (static_cast<size_t>(vec.size()) != node.targets.size()) {
                throw RuntimeError("Vector size mismatch in destructuring: expected " +
                    std::to_string(node.targets.size()) + " but got " +
                    std::to_string(vec.size()), node.location);
            }
            for (size_t i = 0; i < node.targets.size(); i++) {
                RhoValue elem = vec(static_cast<Eigen::Index>(i));
                RhoValue val = convertToType(elem, node.targets[i].type,
                    getValueType(elem), node.location);
                symbols_.declare(node.targets[i].name, node.targets[i].type, val, node.location);
            }
        }
        else {
            throw RuntimeError("Cannot destructure non-tuple value", node.location);
        }
    }

    void visit(ExprStmtNode& node) override {
        node.expression->accept(*this);
    }

    void visit(ReturnNode& node) override {
        if (node.value) {
            node.value->accept(*this);
            throw ReturnValue(result_);
        } else {
            throw ReturnValue(int64_t(0));
        }
    }

    void visit(BlockNode& node) override {
        ScopeGuard blockGuard(symbols_);
        for (auto& stmt : node.statements) {
            stmt->accept(*this);
        }
    }

    void visit(FunctionDeclNode& node) override {
        symbols_.declareFunction(node.name, &node);
        // Also expose as a first-class function value so it can be stored in records,
        // passed as arguments, or referenced by name.
        std::vector<std::string> paramNames;
        std::vector<RhoType> paramTypes;
        std::vector<ParamDescriptor> descriptors;
        descriptors.reserve(node.params.size());
        for (const auto& param : node.params) {
            paramNames.push_back(param.name);
            paramTypes.push_back(param.type);
            ParamDescriptor d;
            d.name = param.name;
            d.type = param.type;
            d.isVariadic = param.isVariadic;
            d.defaultValue = param.defaultValue;  // shared ownership with the AST
            descriptors.push_back(std::move(d));
        }
        std::shared_ptr<void> bodyPtr(node.body.get(), [](void*){});
        auto funcVal = std::make_shared<RhoFunction>(
            std::move(paramNames), bodyPtr, /*isExpression=*/false,
            /*closure=*/std::unordered_map<std::string, RhoValue>{},
            std::move(paramTypes));
        funcVal->setParamDescriptors(std::move(descriptors));
        // Declare as a variable value; skip silently if already declared in this scope
        // (e.g., re-include or redeclaration) since functions_ already tracks it.
        if (!symbols_.existsInCurrentScope(node.name)) {
            symbols_.declare(node.name, RhoType::Function, funcVal, node.location);
        }
    }

    void visit(ForLoopNode& node) override {
        node.iterable->accept(*this);
        RhoValue iterable = result_;

        // Tuples iterate like arrays, as in the VM
        if (const auto* tuple = std::get_if<std::shared_ptr<RhoTuple>>(&iterable)) {
            auto items = std::make_shared<RhoArray>();
            for (const auto& item : **tuple) items->push(item);
            iterable = items;
        }

        if (std::holds_alternative<std::shared_ptr<RangeGenerator>>(iterable)) {
            // Handle RangeGenerator (lazy evaluation)
            auto rangeGen = std::get<std::shared_ptr<RangeGenerator>>(iterable);
            rangeGen->reset(); // Reset to start

            // Create scope once outside the loop
            ScopeGuard iterGuard(symbols_);
            // Declare the iterator variable once
            symbols_.declare(node.iterVar, RhoType::Float64, 0.0, node.location);

            while (rangeGen->hasNext()) {
                // Fast unchecked assignment for performance (type is guaranteed to be float64)
                symbols_.assignUnchecked(node.iterVar, rangeGen->next());

                try {
                    node.body->accept(*this);
                } catch (const BreakException&) {
                    break;
                } catch (const ContinueException&) {
                    continue;
                }
            }
        }
        else if (rhoHolds<Eigen::VectorXd>(iterable)) {
            // Handle regular vector (backward compatibility)
            const Eigen::VectorXd& vec = rhoGet<Eigen::VectorXd>(iterable);

            // Create scope once outside the loop
            ScopeGuard iterGuard(symbols_);
            // Declare the iterator variable once (with initial value from vec if non-empty)
            double initialVal = vec.size() > 0 ? vec(0) : 0.0;
            symbols_.declare(node.iterVar, RhoType::Float64, initialVal, node.location);

            for (Eigen::Index i = 0; i < vec.size(); ++i) {
                // Fast unchecked assignment for performance (type is guaranteed to be float64)
                symbols_.assignUnchecked(node.iterVar, vec(i));

                try {
                    node.body->accept(*this);
                } catch (const BreakException&) {
                    break;
                } catch (const ContinueException&) {
                    continue;
                }
            }
        }
        else if (std::holds_alternative<std::shared_ptr<RhoArray>>(iterable)) {
            // Handle heterogeneous array (used by *args variadic params)
            auto arr = std::get<std::shared_ptr<RhoArray>>(iterable);

            ScopeGuard iterGuard(symbols_);
            symbols_.declare(node.iterVar, RhoType::Unknown, RhoValue{}, node.location);

            for (size_t i = 0; i < arr->size(); ++i) {
                symbols_.assignUnchecked(node.iterVar, arr->get(i));

                try {
                    node.body->accept(*this);
                } catch (const BreakException&) {
                    break;
                } catch (const ContinueException&) {
                    continue;
                }
            }
        }
        else {
            throw RuntimeError::invalidForLoopIterable(typeToString(getValueType(iterable)), node.location);
        }
    }

    void visit(WhileLoopNode& node) override {
        while (true) {
            node.condition->accept(*this);
            if (!isTruthy(result_)) break;

            ScopeGuard iterGuard(symbols_);

            try {
                node.body->accept(*this);
            } catch (const BreakException&) {
                break;
            } catch (const ContinueException&) {
                continue;
            }
        }
    }

    void visit(IfStmtNode& node) override {
        node.condition->accept(*this);

        if (isTruthy(result_)) {
            node.thenBranch->accept(*this);
        } else if (node.elseBranch) {
            node.elseBranch->accept(*this);
        }
    }

    void visit(BreakNode& node) override {
        throw BreakException();
    }

    void visit(ContinueNode& node) override {
        throw ContinueException();
    }

    void visit(UsingNode& node) override {
        // Evaluate the resource expression (e.g., io.open(...))
        node.resourceExpr->accept(*this);
        RhoValue resource = result_;

        // Declare the variable in current scope
        symbols_.declare(node.varName, getValueType(resource), resource, node.location);

        // Execute the body
        try {
            node.body->accept(*this);
        } catch (...) {
            // Even if there's an exception, we need to close the resource
            // Close the file or socket
            closeResource(resource);
            throw; // Re-throw the exception
        }

        // Normally close the resource after execution
        closeResource(resource);
    }

    void visit(ThrowNode& node) override {
        // Evaluate the expression to throw
        node.expression->accept(*this);
        RhoValue exceptionValue = result_;

        // Throw a UserException with the evaluated value
        throw UserException(exceptionValue, node.location);
    }

    void visit(TryCatchNode& node) override {
        try {
            // Execute the try block
            node.tryBody->accept(*this);
        } catch (const UserException& e) {
            // User-thrown exception - bind to catch variable
            ScopeGuard catchGuard(symbols_);

            // Determine the type and value to bind
            RhoValue exceptionValue;
            RhoType exceptionType;

            if (e.hasValue()) {
                exceptionValue = e.value();
                exceptionType = getValueType(exceptionValue);
            } else {
                // If no value, create a string with the error message
                exceptionValue = std::string(e.what());
                exceptionType = RhoType::String;
            }

            // Declare the exception variable in the catch scope
            symbols_.declare(node.catchClause.exceptionVar, exceptionType, exceptionValue, node.location);

            // Execute the catch block
            node.catchClause.body->accept(*this);
        } catch (const ReturnValue&) {
            throw;
        } catch (const BreakException&) {
            throw;
        } catch (const ContinueException&) {
            throw;
        } catch (const std::exception& e) {
            // Any other error - convert to string and bind to catch variable
            ScopeGuard catchGuard(symbols_);

            // Bind the error message as a string
            std::string errorMsg = e.what();
            symbols_.declare(node.catchClause.exceptionVar, RhoType::String, errorMsg, node.location);

            // Execute the catch block
            node.catchClause.body->accept(*this);
        }
    }

    void visit(MatchStmtNode& node) override {
        node.scrutinee->accept(*this);
        RhoValue scrutinee = result_;

        for (auto& matchCase : node.cases) {
            if (!matchCase.pattern) {
                // Wildcard: always matches
                matchCase.body->accept(*this);
                return;
            }

            matchCase.pattern->accept(*this);
            if (rhoValuesEqual(scrutinee, result_)) {
                matchCase.body->accept(*this);
                return;
            }
        }
        // No case matched — no-op (exhaustive check is user's responsibility)
    }

    void visit(IncludeNode& node) override {
        // Check for built-in modules that don't have .rho files
        if (node.moduleName == "datetime") {
            importBuiltinModule("datetime", node.symbols, node.location);
            return;
        }
        if (node.moduleName == "sqlite") {
            sqlite::include(node.symbols, node.location);
            return;
        }

        // Load the module
        ProgramNode* moduleAst = moduleLoader_->loadModule(node.moduleName, node.location);

        // Create a temporary evaluator that shares THIS evaluator's module
        // cache. Without sharing, sub-modules loaded by `moduleEvaluator` (e.g.
        // `core/core` from inside `math/index.rho`) live in
        // `moduleEvaluator.moduleLoader_.moduleCache_` and get destroyed when
        // `moduleEvaluator` goes out of scope, leaving dangling
        // `const FunctionDeclNode*` pointers in our `functions_` table.
        Evaluator moduleEvaluator(moduleLoader_);
        moduleAst->accept(moduleEvaluator);

        // Import symbols from the module's symbol table
        if (node.symbols.empty()) {
            // Import all symbols
            importAllSymbols(moduleEvaluator.symbols_, node.location);
        } else {
            // Import only specified symbols (with optional aliases)
            for (const auto& importSpec : node.symbols) {
                importSymbol(moduleEvaluator.symbols_, importSpec.symbolName,
                           importSpec.getImportedName(), node.location);
            }
        }
    }

    void visit(ProgramNode& node) override {
        for (auto& stmt : node.statements) {
            stmt->accept(*this);
        }
    }

    /**
     * @brief Operator entry points for the bytecode VM, so both back ends
     *        share one implementation of the language's operator semantics.
     */
    RhoValue vmBinaryOp(BinaryOp op, const RhoValue& left, const RhoValue& right,
                        SourceLocation loc = {}) {
        return applyBinaryOp(op, left, right, loc);
    }
    bool vmValuesEqual(const RhoValue& a, const RhoValue& b) const { return rhoValuesEqual(a, b); }
    /** container[idx...] with already-evaluated indices (mirrors visit(IndexAccessNode)). */
    RhoValue vmIndexGet(const RhoValue& target, const std::vector<RhoValue>& idx,
                        SourceLocation loc = {}) {
        if (idx.size() == 1) {
            if (const auto* map = std::get_if<std::shared_ptr<RhoMap>>(&target)) {
                if (const auto* key = rhoGetIf<std::string>(&idx[0])) return (*map)->get(*key);
            }
            if (const auto* tup = std::get_if<std::shared_ptr<RhoTuple>>(&target)) {
                try {
                    return (*tup)->get(toIndex(idx[0], loc));
                } catch (const std::out_of_range& e) {
                    throw RuntimeError(e.what(), loc);
                }
            }
            if (const auto* arr = std::get_if<std::shared_ptr<RhoArray>>(&target)) {
                try {
                    return (*arr)->get(toIndex(idx[0], loc));
                } catch (const std::out_of_range& e) {
                    throw RuntimeError(e.what(), loc);
                }
            }
        }
        std::vector<size_t> indices;
        for (const auto& i : idx) indices.push_back(toIndex(i, loc));
        return applyIndexing(target, indices, loc);
    }

    /**
     * container[idx...] = value (mirrors visit(AssignmentNode)). Returns the
     * container to store back into the variable (same object for maps/arrays).
     */
    RhoValue vmIndexSet(const RhoValue& current, const std::vector<RhoValue>& idx,
                        const RhoValue& value, SourceLocation loc = {}) {
        if (idx.size() == 1) {
            if (const auto* map = std::get_if<std::shared_ptr<RhoMap>>(&current)) {
                if (const auto* key = rhoGetIf<std::string>(&idx[0])) {
                    (*map)->set(*key, value);
                    return current;
                }
            }
            if (const auto* arr = std::get_if<std::shared_ptr<RhoArray>>(&current)) {
                try {
                    (*arr)->set(toIndex(idx[0], loc), value);
                } catch (const std::out_of_range& e) {
                    throw RuntimeError(e.what(), loc);
                }
                return current;
            }
        }
        std::vector<size_t> indices;
        for (const auto& i : idx) indices.push_back(toIndex(i, loc));
        return applyIndexedAssignment(current, indices, value, loc);
    }

    /** target<start:end, ...>; a null bound means open-ended. */
    RhoValue vmSlice(const RhoValue& target, const std::vector<RhoValue>& bounds,
                     SourceLocation loc = {}) {
        std::vector<EvaluatedSlice> slices;
        auto isNull = [](const RhoValue& v) { return std::holds_alternative<std::shared_ptr<RhoNull>>(v); };
        for (size_t i = 0; i + 1 < bounds.size(); i += 2) {
            EvaluatedSlice sl;
            if (!isNull(bounds[i]))     sl.start = toSignedIndex(bounds[i], loc);
            if (!isNull(bounds[i + 1])) sl.end   = toSignedIndex(bounds[i + 1], loc);
            slices.push_back(sl);
        }
        return applySlicing(target, slices, loc);
    }
    RhoValue vmUnaryOp(UnaryOp op, const RhoValue& operand, SourceLocation loc = {}) {
        if (op == UnaryOp::Neg) return applyNegation(operand, loc);
        if (op == UnaryOp::BitNot) return applyBitNot(operand, loc);
        return RhoValue(!isTruthy(operand));
    }

private:
    SymbolTable symbols_;
    RhoValue result_;
    std::shared_ptr<ModuleLoader> moduleLoader_;

    concurrency::Caller caller() {
        return [this](const RhoValue& fn, const std::vector<RhoValue>& args) {
            return callWithValues(std::get<std::shared_ptr<RhoFunction>>(fn), args);
        };
    }

    concurrency::Forker forker() {
        return [this](const RhoValue& fn, std::vector<RhoValue> args) -> concurrency::Task {
            auto child = std::make_shared<Evaluator>(moduleLoader_);
            child->symbols_ = symbols_.fork();
            auto func = std::get<std::shared_ptr<RhoFunction>>(fn);
            return [child, func, args = std::move(args)] {
                concurrency::forker = child->forker();
                concurrency::caller = child->caller();
                child->callWithValues(func, args);
            };
        };
    }

    /**
     * @brief Import a specific symbol from a module's symbol table with optional alias
     * @param moduleSymbols Symbol table of the module
     * @param symbolName Original name in the module
     * @param importedName Name to use in the importing scope (can be an alias)
     * @param location Source location for error reporting
     */
    void importSymbol(SymbolTable& moduleSymbols, const std::string& symbolName,
                     const std::string& importedName, const SourceLocation& location) {
        // Try to import variable
        try {
            RhoValue value = moduleSymbols.lookup(symbolName, location);
            RhoType type = getValueType(value);
            symbols_.declare(importedName, type, value, location);
            return;
        } catch (const RuntimeError&) {
            // Not a variable, try function
        }

        // Try to import function
        const auto* funcSig = moduleSymbols.lookupFunction(symbolName);
        if (funcSig) {
            symbols_.declareFunction(importedName, funcSig->declaration);
            return;
        }

        // Symbol not found
        throw RuntimeError("Symbol '" + symbolName + "' not found in module", location);
    }

    /**
     * @brief Import all symbols from a module's symbol table
     */
    void importAllSymbols(SymbolTable& moduleSymbols, const SourceLocation& location) {
        // Import all global variables
        auto globalSymbols = moduleSymbols.getAllGlobalSymbols();
        for (const auto& [name, symbol] : globalSymbols) {
            symbols_.declare(name, symbol.type, symbol.value, location);
        }

        // Import all functions
        auto allFunctions = moduleSymbols.getAllFunctions();
        for (const auto& [name, funcSig] : allFunctions) {
            symbols_.declareFunction(name, funcSig.declaration);
        }
    }

    /**
     * @brief Import a built-in module's functions as first-class RhoFunction values
     */
    void importBuiltinModule(const std::string& moduleName,
                             const std::vector<ImportSpec>& symbols,
                             const SourceLocation& loc) {
        auto& builtins = Builtins::instance();

        auto importOne = [&](const std::string& funcName, const std::string& importedName) {
            if (!builtins.isModuleFunction(moduleName, funcName) &&
                !builtins.isModuleConstant(moduleName, funcName)) {
                throw RuntimeError("Symbol '" + funcName + "' not found in module '" + moduleName + "'", loc);
            }
            if (builtins.isModuleConstant(moduleName, funcName)) {
                RhoValue val = builtins.getModuleConstant(moduleName, funcName, loc);
                symbols_.declare(importedName, getValueType(val), val, loc);
                return;
            }
            // Wrap built-in module function as a native RhoFunction
            auto native = std::make_shared<RhoFunction>(
                [moduleName, funcName](const std::vector<RhoValue>& args) -> RhoValue {
                    return Builtins::instance().callModule(moduleName, funcName, args, {});
                }
            );
            symbols_.declare(importedName, RhoType::Function,
                             std::shared_ptr<RhoFunction>(native), loc);
        };

        if (symbols.empty()) {
            throw RuntimeError(
                "include " + moduleName + ": selective import required (e.g. include " +
                moduleName + "{now, today})", loc);
        }

        for (const auto& spec : symbols) {
            importOne(spec.symbolName, spec.getImportedName());
        }
    }

    /**
     * @brief Evaluated slice specification with concrete indices
     * Uses int64_t to support negative indices (Python-style)
     */
    struct EvaluatedSlice {
        std::optional<int64_t> start;
        std::optional<int64_t> end;
    };

    static std::string getTypeConversionHint(RhoType target, RhoType source) {
        if (target == RhoType::Int && source == RhoType::Float64) {
            return " (use int(...) to truncate explicitly)";
        }
        if (target == RhoType::Float64 && source == RhoType::Int) {
            return " (use float64(...) to convert explicitly)";
        }
        return "";
    }

    /**
     * @brief Convert value to target type
     */
    RhoValue convertToType(const RhoValue& value, RhoType targetType, RhoType sourceType, SourceLocation loc) {
        // Same type, no conversion needed
        if (sourceType == targetType) {
            return value;
        }

        // Allow Int (default) to accept all integer types
        if (targetType == RhoType::Int && (
            sourceType == RhoType::Int8 || sourceType == RhoType::Int16 ||
            sourceType == RhoType::Int32 || sourceType == RhoType::UInt8 ||
            sourceType == RhoType::UInt16 || sourceType == RhoType::UInt32 ||
            sourceType == RhoType::UInt64 || sourceType == RhoType::Byte)) {
            // Convert to int64_t
            return static_cast<int64_t>(toInt(value));
        }

        // Convert integer literals to specific integer types
        if (sourceType == RhoType::Int) {
            int64_t intVal = std::get<int64_t>(value);

            switch (targetType) {
                case RhoType::Int8:
                    if (intVal < INT8_MIN || intVal > INT8_MAX)
                        throw TypeError("Value out of range for int8", loc);
                    return static_cast<int8_t>(intVal);
                case RhoType::Int16:
                    if (intVal < INT16_MIN || intVal > INT16_MAX)
                        throw TypeError("Value out of range for int16", loc);
                    return static_cast<int16_t>(intVal);
                case RhoType::Int32:
                    if (intVal < INT32_MIN || intVal > INT32_MAX)
                        throw TypeError("Value out of range for int32", loc);
                    return static_cast<int32_t>(intVal);
                case RhoType::UInt8:
                case RhoType::Byte:
                    if (intVal < 0 || intVal > UINT8_MAX)
                        throw TypeError("Value out of range for uint8/byte", loc);
                    return static_cast<uint8_t>(intVal);
                case RhoType::UInt16:
                    if (intVal < 0 || intVal > UINT16_MAX)
                        throw TypeError("Value out of range for uint16", loc);
                    return static_cast<uint16_t>(intVal);
                case RhoType::UInt32:
                    if (intVal < 0 || intVal > UINT32_MAX)
                        throw TypeError("Value out of range for uint32", loc);
                    return static_cast<uint32_t>(intVal);
                case RhoType::UInt64:
                    if (intVal < 0)
                        throw TypeError("Value out of range for uint64", loc);
                    return static_cast<uint64_t>(intVal);
                default:
                    break;
            }
        }

        // If no conversion found, check type compatibility
        if (sourceType != targetType) {
            std::string hint;
            // Suggest explicit cast for common numeric mismatches
            if (targetType == RhoType::Int && sourceType == RhoType::Float64) {
                hint = " (use int(...) to truncate explicitly)";
            } else if (targetType == RhoType::Float64 && sourceType == RhoType::Int) {
                hint = " (use float64(...) to convert explicitly)";
            }
            throw TypeError("Cannot assign " + typeToString(sourceType) +
                            " to " + typeToString(targetType) + " variable" + hint, loc);
        }

        return value;
    }

    /**
     * @brief Structural equality between two RhoValues (used by match)
     */
    bool rhoValuesEqual(const RhoValue& a, const RhoValue& b) const {
        // Allow int/float cross-type comparison
        if (std::holds_alternative<int64_t>(a) && std::holds_alternative<double>(b)) {
            return static_cast<double>(std::get<int64_t>(a)) == std::get<double>(b);
        }
        if (std::holds_alternative<double>(a) && std::holds_alternative<int64_t>(b)) {
            return std::get<double>(a) == static_cast<double>(std::get<int64_t>(b));
        }
        if (a.index() != b.index()) return false;

        return rhoVisit([&b](const auto& arg_a) -> bool {
            using T = std::decay_t<decltype(arg_a)>;
            if constexpr (std::is_same_v<T, int64_t>  || std::is_same_v<T, int8_t>   ||
                          std::is_same_v<T, int16_t>  || std::is_same_v<T, int32_t>  ||
                          std::is_same_v<T, uint8_t>  || std::is_same_v<T, uint16_t> ||
                          std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t> ||
                          std::is_same_v<T, double>   || std::is_same_v<T, bool>     ||
                          std::is_same_v<T, std::string>) {
                return arg_a == rhoGet<T>(b);
            } else if constexpr (std::is_same_v<T, std::shared_ptr<RhoNull>>) {
                return true;  // null == null
            }
            return false;
        }, a);
    }

    /**
     * @brief Check if a value is "truthy"
     */
    bool isTruthy(const RhoValue& value) const {
        return rhoVisit([](const auto& arg) -> bool {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, int64_t>) {
                return arg != 0;
            } else if constexpr (std::is_same_v<T, double>) {
                return arg != 0.0;
            } else if constexpr (std::is_same_v<T, bool>) {
                return arg;
            } else {
                return true;  // vectors/matrices/strings are always truthy
            }
        }, value);
    }

    /**
     * @brief Apply negation operator
     */
    RhoValue applyNegation(const RhoValue& value, SourceLocation loc) {
        return rhoVisit([&loc](const auto& arg) -> RhoValue {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, int64_t>) {
                return -arg;
            } else if constexpr (std::is_same_v<T, double>) {
                return -arg;
            } else if constexpr (std::is_same_v<T, Eigen::VectorXd>) {
                return Eigen::VectorXd(-arg);
            } else if constexpr (std::is_same_v<T, Eigen::MatrixXd>) {
                return Eigen::MatrixXd(-arg);
            } else {
                throw TypeError::incompatibleUnaryOp("-", getValueType(arg));
            }
        }, value);
    }

    /**
     * @brief Apply bitwise NOT operator (~)
     */
    RhoValue applyBitNot(const RhoValue& value, SourceLocation loc) {
        return rhoVisit([&loc](const auto& arg) -> RhoValue {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, int64_t>)  return ~arg;
            if constexpr (std::is_same_v<T, int8_t>)   return static_cast<int8_t>(~arg);
            if constexpr (std::is_same_v<T, int16_t>)  return static_cast<int16_t>(~arg);
            if constexpr (std::is_same_v<T, int32_t>)  return static_cast<int32_t>(~arg);
            if constexpr (std::is_same_v<T, uint8_t>)  return static_cast<uint8_t>(~arg);
            if constexpr (std::is_same_v<T, uint16_t>) return static_cast<uint16_t>(~arg);
            if constexpr (std::is_same_v<T, uint32_t>) return static_cast<uint32_t>(~arg);
            if constexpr (std::is_same_v<T, uint64_t>) return ~arg;
            if constexpr (std::is_same_v<T, bool>)     return !arg;
            throw TypeError::incompatibleUnaryOp("~", getValueType(arg));
        }, value);
    }

    /**
     * @brief Apply bitwise binary operator
     */
    RhoValue applyBitwise(BinaryOp op, const RhoValue& left, const RhoValue& right, SourceLocation loc) {
        auto toIntVal = [](const RhoValue& v) -> int64_t {
            return rhoVisit([](const auto& arg) -> int64_t {
                using T = std::decay_t<decltype(arg)>;
                if constexpr (std::is_same_v<T, bool>) return arg ? 1 : 0;
                if constexpr (std::is_integral_v<T>)   return static_cast<int64_t>(arg);
                return 0;
            }, v);
        };

        RhoType lt = getValueType(left);
        RhoType rt = getValueType(right);

        auto isIntegral = [](RhoType t) {
            return t == RhoType::Int   || t == RhoType::Int8  || t == RhoType::Int16  ||
                   t == RhoType::Int32 || t == RhoType::UInt8 || t == RhoType::UInt16 ||
                   t == RhoType::UInt32 || t == RhoType::UInt64 || t == RhoType::Byte ||
                   t == RhoType::Bool;
        };

        if (!isIntegral(lt) || !isIntegral(rt)) {
            throw TypeError::incompatibleBinaryOp(binaryOpToString(op), lt, rt);
        }

        int64_t l = toIntVal(left);
        int64_t r = toIntVal(right);
        int64_t result;

        switch (op) {
            case BinaryOp::BitAnd: result = l & r; break;
            case BinaryOp::BitOr:  result = l | r; break;
            case BinaryOp::BitXor: result = l ^ r; break;
            case BinaryOp::Shl:
                if (r < 0 || r >= 64) throw RuntimeError("Shift amount out of range", loc);
                result = l << r; break;
            case BinaryOp::Shr:
                if (r < 0 || r >= 64) throw RuntimeError("Shift amount out of range", loc);
                result = l >> r; break;
            default: result = 0;
        }

        // Preserve original type if both sides are the same type
        if (lt == rt) {
            return rhoVisit([&](const auto& arg) -> RhoValue {
                using T = std::decay_t<decltype(arg)>;
                if constexpr (std::is_same_v<T, bool>)     return result != 0;
                if constexpr (std::is_same_v<T, int8_t>)   return static_cast<int8_t>(result);
                if constexpr (std::is_same_v<T, int16_t>)  return static_cast<int16_t>(result);
                if constexpr (std::is_same_v<T, int32_t>)  return static_cast<int32_t>(result);
                if constexpr (std::is_same_v<T, uint8_t>)  return static_cast<uint8_t>(result);
                if constexpr (std::is_same_v<T, uint16_t>) return static_cast<uint16_t>(result);
                if constexpr (std::is_same_v<T, uint32_t>) return static_cast<uint32_t>(result);
                if constexpr (std::is_same_v<T, uint64_t>) return static_cast<uint64_t>(result);
                return result; // int64_t
            }, left);
        }
        return result; // default: int64_t
    }

    /**
     * @brief Apply binary operation
     */
    RhoValue applyBinaryOp(BinaryOp op, const RhoValue& left, const RhoValue& right,
                           SourceLocation loc) {
        RhoType leftType = getValueType(left);
        RhoType rightType = getValueType(right);

        // Comparison operators
        if (op >= BinaryOp::Eq && op <= BinaryOp::Ge) {
            return applyComparison(op, left, right, loc);
        }

        // Arithmetic operators
        switch (op) {
            case BinaryOp::Add:
                return applyAdd(left, right, loc);
            case BinaryOp::Sub:
                return applySub(left, right, loc);
            case BinaryOp::Mul:
                return applyMul(left, right, loc);
            case BinaryOp::Div:
                return applyDiv(left, right, loc);
            case BinaryOp::Mod:
                return applyMod(left, right, loc);
            case BinaryOp::And:
                return isTruthy(left) && isTruthy(right);
            case BinaryOp::Or:
                return isTruthy(left) || isTruthy(right);
            case BinaryOp::BitAnd:
                return applyBitwise(op, left, right, loc);
            case BinaryOp::BitOr:
                return applyBitwise(op, left, right, loc);
            case BinaryOp::BitXor:
                return applyBitwise(op, left, right, loc);
            case BinaryOp::Shl:
                return applyBitwise(op, left, right, loc);
            case BinaryOp::Shr:
                return applyBitwise(op, left, right, loc);
            default:
                throw TypeError::incompatibleBinaryOp(binaryOpToString(op), leftType, rightType);
        }
    }

    static int64_t toSignedIndex(const RhoValue& value, SourceLocation loc) {
        if (!isScalar(value) || std::holds_alternative<bool>(value))
            throw TypeError("Index must be a number, got " + typeToString(getValueType(value)), loc);
        return toInt(value);
    }

    /** Element index: negative values are only meaningful in slices. */
    static size_t toIndex(const RhoValue& value, SourceLocation loc) {
        const int64_t index = toSignedIndex(value, loc);
        if (index < 0)
            throw RuntimeError("Negative index " + std::to_string(index) +
                               ". Indices start at 0; to count from the end use a slice such as v<-1:>", loc);
        return static_cast<size_t>(index);
    }

    static std::string notIndexable(const RhoValue& target) {
        std::string msg = "Cannot index a value of type " + typeToString(getValueType(target)) +
                          "; [] works on vec, mat, arr, tuple and map";
        if (rhoHolds<std::string>(target)) msg += ". For a character use string.at(s, i)";
        return msg;
    }

    /**
     * @brief Apply indexing operation
     */
    RhoValue applyIndexing(const RhoValue& target, const std::vector<size_t>& indices, SourceLocation loc) {
        return rhoVisit([&](const auto& arg) -> RhoValue {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, Eigen::VectorXd>) {
                if (indices.size() != 1) {
                    throw RuntimeError("Vector indexing requires 1 index, got " + std::to_string(indices.size()), loc);
                }
                size_t idx = indices[0];
                if (idx >= static_cast<size_t>(arg.size())) {
                    throw RuntimeError::indexOutOfBounds(idx, arg.size(), loc);
                }
                return arg(idx);
            } else if constexpr (std::is_same_v<T, Eigen::MatrixXd>) {
                if (indices.size() != 2) {
                    throw RuntimeError("Matrix indexing requires 2 indices: m[row, col]", loc);
                }
                size_t row = indices[0], col = indices[1];
                if (row >= static_cast<size_t>(arg.rows()) || col >= static_cast<size_t>(arg.cols())) {
                    throw RuntimeError::invalidMatrixIndex(row, col, arg.rows(), arg.cols(), loc);
                }
                return arg(row, col);
            } else {
                throw RuntimeError(notIndexable(target), loc);
            }
        }, target);
    }

    /**
     * @brief Apply indexed assignment
     */
    RhoValue applyIndexedAssignment(const RhoValue& target, const std::vector<size_t>& indices,
                                   const RhoValue& newValue, SourceLocation loc) {
        return rhoVisit([&](const auto& arg) -> RhoValue {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, Eigen::VectorXd>) {
                if (indices.size() != 1) {
                    throw RuntimeError("Vector indexing requires 1 index, got " + std::to_string(indices.size()), loc);
                }
                size_t idx = indices[0];
                if (idx >= static_cast<size_t>(arg.size())) {
                    throw RuntimeError::indexOutOfBounds(idx, arg.size(), loc);
                }
                Eigen::VectorXd result = arg;
                result(idx) = toDouble(newValue);
                return result;
            } else if constexpr (std::is_same_v<T, Eigen::MatrixXd>) {
                if (indices.size() != 2) {
                    throw RuntimeError("Matrix indexing requires 2 indices: m[row, col]", loc);
                }
                size_t row = indices[0], col = indices[1];
                if (row >= static_cast<size_t>(arg.rows()) || col >= static_cast<size_t>(arg.cols())) {
                    throw RuntimeError::invalidMatrixIndex(row, col, arg.rows(), arg.cols(), loc);
                }
                Eigen::MatrixXd result = arg;
                result(row, col) = toDouble(newValue);
                return result;
            } else {
                throw RuntimeError(notIndexable(target), loc);
            }
        }, target);
    }

    /**
     * @brief Normalize a slice index (handle negative indices Python-style)
     * @param idx The index (can be negative)
     * @param size The size of the dimension
     * @return Normalized non-negative index
     */
    size_t normalizeSliceIndex(int64_t idx, size_t size, SourceLocation loc) {
        if (idx < 0) {
            // Negative index: count from end
            int64_t normalized = static_cast<int64_t>(size) + idx;
            if (normalized < 0) {
                throw RuntimeError("Negative slice index " + std::to_string(idx) +
                                 " out of bounds for size " + std::to_string(size), loc);
            }
            return static_cast<size_t>(normalized);
        } else {
            return static_cast<size_t>(idx);
        }
    }

    /**
     * @brief Apply slicing operation with support for negative indices
     */
    RhoValue applySlicing(const RhoValue& target, const std::vector<EvaluatedSlice>& slices, SourceLocation loc) {
        return rhoVisit([&](const auto& arg) -> RhoValue {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, Eigen::VectorXd>) {
                if (slices.size() != 1) {
                    throw RuntimeError("Vector slicing requires 1 slice specification", loc);
                }

                const auto& slice = slices[0];
                size_t vecSize = static_cast<size_t>(arg.size());

                // Determine actual start and end indices (handle negatives)
                size_t start = slice.start.has_value()
                    ? normalizeSliceIndex(slice.start.value(), vecSize, loc)
                    : 0;
                size_t end = slice.end.has_value()
                    ? normalizeSliceIndex(slice.end.value(), vecSize, loc)
                    : vecSize;

                // Validate bounds
                if (start >= vecSize) {
                    throw RuntimeError("Slice start index " + std::to_string(start) +
                                     " out of bounds for vector of size " + std::to_string(vecSize), loc);
                }
                if (end > vecSize) {
                    throw RuntimeError("Slice end index " + std::to_string(end) +
                                     " out of bounds for vector of size " + std::to_string(vecSize), loc);
                }
                if (start >= end) {
                    throw RuntimeError("Slice start index must be less than end index", loc);
                }

                // Extract slice using Eigen's segment
                size_t sliceSize = end - start;
                return Eigen::VectorXd(arg.segment(start, sliceSize));

            } else if constexpr (std::is_same_v<T, Eigen::MatrixXd>) {
                if (slices.size() != 2) {
                    throw RuntimeError("Matrix slicing requires 2 slice specifications (row, col)", loc);
                }

                const auto& rowSlice = slices[0];
                const auto& colSlice = slices[1];

                size_t numRows = static_cast<size_t>(arg.rows());
                size_t numCols = static_cast<size_t>(arg.cols());

                // Determine actual start and end indices for rows (handle negatives)
                size_t rowStart = rowSlice.start.has_value()
                    ? normalizeSliceIndex(rowSlice.start.value(), numRows, loc)
                    : 0;
                size_t rowEnd = rowSlice.end.has_value()
                    ? normalizeSliceIndex(rowSlice.end.value(), numRows, loc)
                    : numRows;

                // Determine actual start and end indices for columns (handle negatives)
                size_t colStart = colSlice.start.has_value()
                    ? normalizeSliceIndex(colSlice.start.value(), numCols, loc)
                    : 0;
                size_t colEnd = colSlice.end.has_value()
                    ? normalizeSliceIndex(colSlice.end.value(), numCols, loc)
                    : numCols;

                // Validate bounds
                if (rowStart >= numRows) {
                    throw RuntimeError("Row slice start index " + std::to_string(rowStart) +
                                     " out of bounds for matrix with " + std::to_string(numRows) + " rows", loc);
                }
                if (rowEnd > numRows) {
                    throw RuntimeError("Row slice end index " + std::to_string(rowEnd) +
                                     " out of bounds for matrix with " + std::to_string(numRows) + " rows", loc);
                }
                if (colStart >= numCols) {
                    throw RuntimeError("Column slice start index " + std::to_string(colStart) +
                                     " out of bounds for matrix with " + std::to_string(numCols) + " columns", loc);
                }
                if (colEnd > numCols) {
                    throw RuntimeError("Column slice end index " + std::to_string(colEnd) +
                                     " out of bounds for matrix with " + std::to_string(numCols) + " columns", loc);
                }
                if (rowStart >= rowEnd) {
                    throw RuntimeError("Row slice start index must be less than end index", loc);
                }
                if (colStart >= colEnd) {
                    throw RuntimeError("Column slice start index must be less than end index", loc);
                }

                // Extract slice using Eigen's block
                size_t rowCount = rowEnd - rowStart;
                size_t colCount = colEnd - colStart;
                return Eigen::MatrixXd(arg.block(rowStart, colStart, rowCount, colCount));

            } else {
                throw RuntimeError("Slicing only supported for vectors and matrices", loc);
            }
        }, target);
    }

    RhoValue applyAdd(const RhoValue& left, const RhoValue& right, SourceLocation loc) {
        return rhoVisit([&loc](const auto& l, const auto& r) -> RhoValue {
            using L = std::decay_t<decltype(l)>;
            using R = std::decay_t<decltype(r)>;

            // Scalar + Scalar
            if constexpr (std::is_same_v<L, int64_t> && std::is_same_v<R, int64_t>) {
                return l + r;
            }
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return static_cast<double>(l) + static_cast<double>(r);
            }
            // Vector + Vector
            else if constexpr (std::is_same_v<L, Eigen::VectorXd> && std::is_same_v<R, Eigen::VectorXd>) {
                if (l.size() != r.size()) {
                    throw RuntimeError::dimensionMismatch("+",
                        std::to_string(l.size()), std::to_string(r.size()), loc);
                }
                return Eigen::VectorXd(l + r);
            }
            // Scalar + Vector / Vector + Scalar (broadcasting)
            else if constexpr (std::is_same_v<L, Eigen::VectorXd> &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return Eigen::VectorXd(l.array() + static_cast<double>(r));
            }
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              std::is_same_v<R, Eigen::VectorXd>) {
                return Eigen::VectorXd(static_cast<double>(l) + r.array());
            }
            // Matrix + Matrix
            else if constexpr (std::is_same_v<L, Eigen::MatrixXd> && std::is_same_v<R, Eigen::MatrixXd>) {
                if (l.rows() != r.rows() || l.cols() != r.cols()) {
                    throw RuntimeError::dimensionMismatch("+",
                        std::to_string(l.rows()) + "x" + std::to_string(l.cols()),
                        std::to_string(r.rows()) + "x" + std::to_string(r.cols()), loc);
                }
                return Eigen::MatrixXd(l + r);
            }
            // Scalar + Matrix / Matrix + Scalar (broadcasting)
            else if constexpr (std::is_same_v<L, Eigen::MatrixXd> &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return Eigen::MatrixXd(l.array() + static_cast<double>(r));
            }
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              std::is_same_v<R, Eigen::MatrixXd>) {
                return Eigen::MatrixXd(static_cast<double>(l) + r.array());
            }
            else {
                throw TypeError::incompatibleBinaryOp("+",
                    getValueType(RhoValue(l)), getValueType(RhoValue(r)));
            }
        }, left, right);
    }

    RhoValue applySub(const RhoValue& left, const RhoValue& right, SourceLocation loc) {
        return rhoVisit([&loc](const auto& l, const auto& r) -> RhoValue {
            using L = std::decay_t<decltype(l)>;
            using R = std::decay_t<decltype(r)>;

            if constexpr (std::is_same_v<L, int64_t> && std::is_same_v<R, int64_t>) {
                return l - r;
            }
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return static_cast<double>(l) - static_cast<double>(r);
            }
            else if constexpr (std::is_same_v<L, Eigen::VectorXd> && std::is_same_v<R, Eigen::VectorXd>) {
                if (l.size() != r.size()) {
                    throw RuntimeError::dimensionMismatch("-",
                        std::to_string(l.size()), std::to_string(r.size()), loc);
                }
                return Eigen::VectorXd(l - r);
            }
            else if constexpr (std::is_same_v<L, Eigen::VectorXd> &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return Eigen::VectorXd(l.array() - static_cast<double>(r));
            }
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              std::is_same_v<R, Eigen::VectorXd>) {
                return Eigen::VectorXd(static_cast<double>(l) - r.array());
            }
            else if constexpr (std::is_same_v<L, Eigen::MatrixXd> && std::is_same_v<R, Eigen::MatrixXd>) {
                if (l.rows() != r.rows() || l.cols() != r.cols()) {
                    throw RuntimeError::dimensionMismatch("-",
                        std::to_string(l.rows()) + "x" + std::to_string(l.cols()),
                        std::to_string(r.rows()) + "x" + std::to_string(r.cols()), loc);
                }
                return Eigen::MatrixXd(l - r);
            }
            else if constexpr (std::is_same_v<L, Eigen::MatrixXd> &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return Eigen::MatrixXd(l.array() - static_cast<double>(r));
            }
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              std::is_same_v<R, Eigen::MatrixXd>) {
                return Eigen::MatrixXd(static_cast<double>(l) - r.array());
            }
            else {
                throw TypeError::incompatibleBinaryOp("-",
                    getValueType(RhoValue(l)), getValueType(RhoValue(r)));
            }
        }, left, right);
    }

    RhoValue applyMul(const RhoValue& left, const RhoValue& right, SourceLocation loc) {
        return rhoVisit([&loc](const auto& l, const auto& r) -> RhoValue {
            using L = std::decay_t<decltype(l)>;
            using R = std::decay_t<decltype(r)>;

            // Scalar * Scalar
            if constexpr (std::is_same_v<L, int64_t> && std::is_same_v<R, int64_t>) {
                return l * r;
            }
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return static_cast<double>(l) * static_cast<double>(r);
            }
            // Scalar * Vector
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              std::is_same_v<R, Eigen::VectorXd>) {
                return Eigen::VectorXd(static_cast<double>(l) * r);
            }
            else if constexpr (std::is_same_v<L, Eigen::VectorXd> &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return Eigen::VectorXd(l * static_cast<double>(r));
            }
            // Vector * Vector (element-wise / Hadamard product)
            else if constexpr (std::is_same_v<L, Eigen::VectorXd> && std::is_same_v<R, Eigen::VectorXd>) {
                if (l.size() != r.size()) {
                    throw RuntimeError::dimensionMismatch("*",
                        std::to_string(l.size()), std::to_string(r.size()), loc);
                }
                return Eigen::VectorXd((l.array() * r.array()).matrix());
            }
            // Scalar * Matrix
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              std::is_same_v<R, Eigen::MatrixXd>) {
                return Eigen::MatrixXd(static_cast<double>(l) * r);
            }
            else if constexpr (std::is_same_v<L, Eigen::MatrixXd> &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                return Eigen::MatrixXd(l * static_cast<double>(r));
            }
            // Matrix * Matrix
            else if constexpr (std::is_same_v<L, Eigen::MatrixXd> && std::is_same_v<R, Eigen::MatrixXd>) {
                if (l.cols() != r.rows()) {
                    throw RuntimeError::dimensionMismatch("*",
                        std::to_string(l.rows()) + "x" + std::to_string(l.cols()),
                        std::to_string(r.rows()) + "x" + std::to_string(r.cols()), loc);
                }
                return Eigen::MatrixXd(l * r);
            }
            // Matrix * Vector
            else if constexpr (std::is_same_v<L, Eigen::MatrixXd> && std::is_same_v<R, Eigen::VectorXd>) {
                if (l.cols() != r.size()) {
                    throw RuntimeError::dimensionMismatch("*",
                        std::to_string(l.rows()) + "x" + std::to_string(l.cols()),
                        std::to_string(r.size()), loc);
                }
                return Eigen::VectorXd(l * r);
            }
            else {
                throw TypeError::incompatibleBinaryOp("*",
                    getValueType(RhoValue(l)), getValueType(RhoValue(r)));
            }
        }, left, right);
    }

    RhoValue applyDiv(const RhoValue& left, const RhoValue& right, SourceLocation loc) {
        if (rhoHolds<Eigen::MatrixXd>(right) ||
            (rhoHolds<Eigen::MatrixXd>(left) && !isScalar(right))) {
            return elementwise<2>("/", {&left, &right}, loc, [&loc](const auto& v) {
                if (v[1] == 0.0) throw RuntimeError::divisionByZero(loc);
                return v[0] / v[1];
            });
        }

        return rhoVisit([&loc](const auto& l, const auto& r) -> RhoValue {
            using L = std::decay_t<decltype(l)>;
            using R = std::decay_t<decltype(r)>;

            // Scalar / Scalar
            if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                         (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                double divisor = static_cast<double>(r);
                if (divisor == 0.0) {
                    throw RuntimeError::divisionByZero(loc);
                }
                return static_cast<double>(l) / divisor;
            }
            // Vector / Scalar
            else if constexpr (std::is_same_v<L, Eigen::VectorXd> &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                double divisor = static_cast<double>(r);
                if (divisor == 0.0) {
                    throw RuntimeError::divisionByZero(loc);
                }
                return Eigen::VectorXd(l / divisor);
            }
            // Scalar / Vector (broadcast)
            else if constexpr ((std::is_same_v<L, double> || std::is_same_v<L, int64_t>) &&
                              std::is_same_v<R, Eigen::VectorXd>) {
                Eigen::VectorXd result(r.size());
                for (Eigen::Index i = 0; i < r.size(); ++i) {
                    if (r(i) == 0.0) {
                        throw RuntimeError::divisionByZero(loc);
                    }
                    result(i) = static_cast<double>(l) / r(i);
                }
                return result;
            }
            // Vector / Vector (element-wise)
            else if constexpr (std::is_same_v<L, Eigen::VectorXd> &&
                              std::is_same_v<R, Eigen::VectorXd>) {
                if (l.size() != r.size()) {
                    throw RuntimeError::dimensionMismatch("/",
                        std::to_string(l.size()), std::to_string(r.size()), loc);
                }
                Eigen::VectorXd result(l.size());
                for (Eigen::Index i = 0; i < l.size(); ++i) {
                    if (r(i) == 0.0) {
                        throw RuntimeError::divisionByZero(loc);
                    }
                    result(i) = l(i) / r(i);
                }
                return result;
            }
            // Matrix / Scalar
            else if constexpr (std::is_same_v<L, Eigen::MatrixXd> &&
                              (std::is_same_v<R, double> || std::is_same_v<R, int64_t>)) {
                double divisor = static_cast<double>(r);
                if (divisor == 0.0) {
                    throw RuntimeError::divisionByZero(loc);
                }
                return Eigen::MatrixXd(l / divisor);
            }
            else {
                throw TypeError::incompatibleBinaryOp("/",
                    getValueType(RhoValue(l)), getValueType(RhoValue(r)));
            }
        }, left, right);
    }

    RhoValue applyMod(const RhoValue& left, const RhoValue& right, SourceLocation loc) {
        auto isContainer = [](const RhoValue& v) {
            return rhoHolds<Eigen::VectorXd>(v) || rhoHolds<Eigen::MatrixXd>(v);
        };
        if (isContainer(left) || isContainer(right)) {
            return elementwise<2>("%", {&left, &right}, loc, [&loc](const auto& v) {
                if (v[1] == 0.0) throw RuntimeError::divisionByZero(loc);
                return std::fmod(v[0], v[1]);
            });
        }
        if (!isScalar(left) || !isScalar(right)) {
            throw TypeError::incompatibleBinaryOp("%", getValueType(left), getValueType(right));
        }

        // Float64 % Float64: use fmod and keep the float64 result.
        if (std::holds_alternative<double>(left) || std::holds_alternative<double>(right)) {
            double l = toDouble(left);
            double r = toDouble(right);
            if (r == 0.0) {
                throw RuntimeError::divisionByZero(loc);
            }
            return std::fmod(l, r);
        }

        int64_t l = toInt(left);
        int64_t r = toInt(right);

        if (r == 0) {
            throw RuntimeError::divisionByZero(loc);
        }

        return l % r;
    }

    RhoValue applyComparison(BinaryOp op, const RhoValue& left, const RhoValue& right,
                             SourceLocation loc) {
        // null only equals null; ordering it is still a type error
        const bool leftNull = std::holds_alternative<std::shared_ptr<RhoNull>>(left);
        const bool rightNull = std::holds_alternative<std::shared_ptr<RhoNull>>(right);
        if ((op == BinaryOp::Eq || op == BinaryOp::Ne) && (leftNull || rightNull))
            return (leftNull && rightNull) == (op == BinaryOp::Eq);

        // String comparison: == and != (and lexicographic <, <=, >, >=)
        if (rhoHolds<std::string>(left) && rhoHolds<std::string>(right)) {
            const std::string& l = rhoGet<std::string>(left);
            const std::string& r = rhoGet<std::string>(right);
            switch (op) {
                case BinaryOp::Eq: return l == r;
                case BinaryOp::Ne: return l != r;
                case BinaryOp::Lt: return l <  r;
                case BinaryOp::Le: return l <= r;
                case BinaryOp::Gt: return l >  r;
                case BinaryOp::Ge: return l >= r;
                default: return false;
            }
        }

        if (!isScalar(left) || !isScalar(right)) {
            throw TypeError::incompatibleBinaryOp(binaryOpToString(op),
                getValueType(left), getValueType(right));
        }

        // Handle bool comparisons specially (only == and != make sense)
        if (std::holds_alternative<bool>(left) && std::holds_alternative<bool>(right)) {
            bool l = std::get<bool>(left);
            bool r = std::get<bool>(right);

            switch (op) {
                case BinaryOp::Eq: return l == r;
                case BinaryOp::Ne: return l != r;
                default:
                    throw TypeError::incompatibleBinaryOp(binaryOpToString(op),
                        RhoType::Bool, RhoType::Bool);
            }
        }

        // For numeric types, convert to double and compare
        double l = toDouble(left);
        double r = toDouble(right);

        switch (op) {
            case BinaryOp::Eq: return l == r;
            case BinaryOp::Ne: return l != r;
            case BinaryOp::Lt: return l < r;
            case BinaryOp::Gt: return l > r;
            case BinaryOp::Le: return l <= r;
            case BinaryOp::Ge: return l >= r;
            default: return false;
        }
    }

    /**
     * @brief Apply a function element-wise over a vec or mat receiver
     *
     * Used by `v.map(fn)` and `m.map(fn)` syntax. The function must accept
     * a single numeric scalar and return a numeric scalar.
     */
    RhoValue applyVecMap(const RhoValue& receiver,
                         const std::shared_ptr<RhoFunction>& fn,
                         SourceLocation loc) {
        RhoType rt = getValueType(receiver);
        if (rt == RhoType::Arr) {
            return Builtins::instance().callModule(
                "array", "map", std::vector<RhoValue>{receiver, RhoValue{fn}}, loc);
        }
        if (rt != RhoType::Vec && rt != RhoType::Mat) {
            throw TypeError(".map() requires vec or mat receiver (got "
                            + typeToString(rt) + ")", loc);
        }
        return rhoVisit([this, &fn, &loc](const auto& r) -> RhoValue {
            using T = std::decay_t<decltype(r)>;
            if constexpr (std::is_same_v<T, Eigen::VectorXd>) {
                Eigen::VectorXd out(r.size());
                for (Eigen::Index i = 0; i < r.size(); ++i) {
                    CallArg arg;
                    arg.value = std::make_shared<FloatLiteralNode>(r(i), loc);
                    RhoValue cell = callLambda(fn, {std::move(arg)}, loc);
                    out(i) = toDouble(cell);
                }
                return out;
            } else if constexpr (std::is_same_v<T, Eigen::MatrixXd>) {
                Eigen::MatrixXd out(r.rows(), r.cols());
                for (Eigen::Index i = 0; i < r.rows(); ++i) {
                    for (Eigen::Index j = 0; j < r.cols(); ++j) {
                        CallArg arg;
                        arg.value = std::make_shared<FloatLiteralNode>(r(i, j), loc);
                        RhoValue cell = callLambda(fn, {std::move(arg)}, loc);
                        out(i, j) = toDouble(cell);
                    }
                }
                return out;
            } else {
                // Unreachable: caller filtered out non-vec/mat types.
                return RhoValue{};
            }
        }, receiver);
    }

    /**
     * @brief Bind call-site arguments to a function's parameter list, evaluating
     *        defaults, unpacking keyword args, and gathering *args rest arrays.
     * @param params  Parameter descriptors of the callee.
     * @param callArgs  Positional/keyword args as parsed from the call site.
     * @param funcName  Name of the function (for error messages).
     * @param loc  Source location (for error messages).
     * @return A vector of RhoValue in the same order as `params`, ready to be
     *         declared as local variables in the callee scope.
     */
    std::vector<RhoValue> bindArguments(
        const std::vector<ParamDescriptor>& params,
        const std::vector<CallArg>& callArgs,
        const std::string& funcName,
        SourceLocation loc)
    {
        std::vector<RhoValue> bound(params.size());
        std::vector<bool> boundFlag(params.size(), false);
        std::vector<bool> consumed(callArgs.size(), false);

        // 1) Keyword args first: bind to matching parameter by name.
        for (size_t ci = 0; ci < callArgs.size(); ++ci) {
            const auto& ca = callArgs[ci];
            if (ca.name.empty()) continue;
            bool found = false;
            for (size_t pi = 0; pi < params.size(); ++pi) {
                if (params[pi].name != ca.name) continue;
                if (boundFlag[pi]) {
                    throw ArgumentError(funcName,
                        "argument '" + ca.name + "' given multiple values", loc);
                }
                ca.value->accept(*this);
                bound[pi] = result_;
                boundFlag[pi] = true;
                consumed[ci] = true;
                found = true;
                break;
            }
            if (!found) {
                throw ArgumentError(funcName,
                    "unknown keyword argument '" + ca.name + "'", loc);
            }
        }

        // 2) Collect remaining positional call args in order.
        std::vector<size_t> positionalCallIdx;
        for (size_t ci = 0; ci < callArgs.size(); ++ci) {
            if (callArgs[ci].name.empty() && !consumed[ci]) {
                positionalCallIdx.push_back(ci);
            }
        }

        // 3) Walk the parameter list, drawing from positional args as we go.
        size_t posCursor = 0;
        bool sawVariadic = false;
        for (size_t pi = 0; pi < params.size(); ++pi) {
            if (boundFlag[pi]) continue;
            if (params[pi].isVariadic) {
                // Pack all remaining positional args (and any unused
                // keyword arg whose name happens to match the variadic) into
                // a fresh RhoArray (heterogeneous). If the declared element
                // type is `vec` we also materialize an Eigen::VectorXd copy
                // so that `for x in rest` can iterate.
                auto rest = std::make_shared<RhoArray>();
                Eigen::VectorXd restVec;
                bool asVec = (params[pi].type == RhoType::Vec);
                if (asVec) restVec.resize(0);
                while (posCursor < positionalCallIdx.size()) {
                    size_t ci = positionalCallIdx[posCursor++];
                    callArgs[ci].value->accept(*this);
                    rest->push(result_);
                    if (asVec) {
                        restVec.conservativeResize(restVec.size() + 1);
                        restVec(restVec.size() - 1) = toDouble(result_);
                    }
                }
                bound[pi] = asVec ? RhoValue(restVec) : RhoValue(rest);
                boundFlag[pi] = true;
                sawVariadic = true;
                continue;
            }
            if (posCursor < positionalCallIdx.size()) {
                size_t ci = positionalCallIdx[posCursor++];
                callArgs[ci].value->accept(*this);
                bound[pi] = result_;
                boundFlag[pi] = true;
            } else {
                // No more positional args: fall through to defaults.
                break;
            }
        }

        // 4) Fill any remaining slots from defaults.
        for (size_t pi = 0; pi < params.size(); ++pi) {
            if (boundFlag[pi]) continue;
            if (params[pi].defaultValue) {
                params[pi].defaultValue->accept(*this);
                bound[pi] = result_;
                boundFlag[pi] = true;
            } else {
                throw ArgumentError(funcName,
                    "missing required argument '" + params[pi].name + "'", loc);
            }
        }

        // 5) If a variadic param exists, it consumes all positionals, so this
        //    check is only reached for non-variadic functions.
        if (!sawVariadic && posCursor < positionalCallIdx.size()) {
            throw ArgumentError(funcName,
                "too many positional arguments (got "
                + std::to_string(positionalCallIdx.size())
                + ", function has " + std::to_string(params.size()) + " parameter(s))",
                loc);
        }

        // 6) Implicit numeric coercion (int<->float64) to match declared
        //    parameter types. Mirrors the pre-existing behavior so library
        //    code that passes range()-derived floats to int: parameters
        //    keeps working.
        for (size_t pi = 0; pi < params.size(); ++pi) {
            const RhoType pt = params[pi].type;
            RhoValue& v = bound[pi];
            if (pt == RhoType::Int && std::holds_alternative<double>(v)) {
                v = static_cast<int64_t>(std::get<double>(v));
            } else if (pt == RhoType::Float64 && std::holds_alternative<int64_t>(v)) {
                v = static_cast<double>(std::get<int64_t>(v));
            }
        }

        return bound;
    }

    /**
     * @brief Call a lambda/function value
     * @param func Function object to call
     * @param args Arguments to pass
     * @param loc Source location for error reporting
     * @return Result value
     */
    RhoValue callLambda(std::shared_ptr<RhoFunction> func,
                       const std::vector<CallArg>& callArgs,
                       SourceLocation loc) {
        // Check if it's a native function
        if (func->isNative()) {
            std::vector<RhoValue> positional;
            positional.reserve(callArgs.size());
            for (const auto& ca : callArgs) {
                if (!ca.name.empty()) {
                    throw ArgumentError("<native>",
                        "keyword arguments are not supported by this function", loc);
                }
                ca.value->accept(*this);
                positional.push_back(result_);
            }
            return func->callNative(positional);
        }

        const std::vector<ParamDescriptor> descriptors = descriptorsOf(*func);
        std::vector<RhoValue> bound = bindArguments(descriptors, callArgs, "<lambda>", loc);
        return runFunction(*func, descriptors, bound, loc);
    }

    /**
     * Parameter list of a function value. A closure without descriptors gets a
     * positional one built from names + paramTypes.
     */
    static std::vector<ParamDescriptor> descriptorsOf(RhoFunction& func) {
        std::vector<ParamDescriptor> descriptors = func.paramDescriptors();
        if (descriptors.empty()) {
            descriptors.reserve(func.params().size());
            const auto& names = func.params();
            const auto& types = func.paramTypes();
            for (size_t i = 0; i < names.size(); ++i) {
                ParamDescriptor d;
                d.name = names[i];
                d.type = (i < types.size()) ? types[i] : RhoType::Unknown;
                descriptors.push_back(std::move(d));
            }
        }
        return descriptors;
    }

    RhoValue runFunction(RhoFunction& func, const std::vector<ParamDescriptor>& descriptors,
                         const std::vector<RhoValue>& bound, SourceLocation loc) {

        // Create new scope for function execution
        ScopeGuard funcGuard(symbols_);

        // Build a set of parameter names so we can skip closure vars they shadow.
        std::unordered_set<std::string> paramSet;
        for (const auto& d : descriptors) paramSet.insert(d.name);

        // Restore closure environment, skipping any name that a parameter
        // will bind. The parameter is the visible binding inside the lambda.
        for (const auto& [name, value] : func.closure()) {
            if (paramSet.count(name)) continue;
            symbols_.declare(name, getValueType(value), value, loc);
        }

        // Bind parameters (these now win against any same-named closure var).
        for (size_t i = 0; i < descriptors.size(); ++i) {
            symbols_.declare(descriptors[i].name, descriptors[i].type, bound[i], loc);
        }

        // Get the body and execute it
        void* bodyPtr = func.body().get();

        if (func.isExpression()) {
            // Expression lambda: evaluate expression and return result
            ExprNode* exprNode = static_cast<ExprNode*>(bodyPtr);
            exprNode->accept(*this);
            return result_;
        } else {
            // Block lambda: execute block, handle return
            BlockNode* blockNode = static_cast<BlockNode*>(bodyPtr);
            try {
                blockNode->accept(*this);
                // If no return statement, return void (0)
                return int64_t(0);
            } catch (const ReturnValue& ret) {
                return ret.value_;
            }
        }
    }
};

} // namespace Rhodesia

#endif // RHODESIA_EVALUATOR_HPP
