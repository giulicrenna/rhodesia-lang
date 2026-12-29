/**
 * @file ElementwiseModule.hpp
 * @brief Elementwise kernels over scalars, vec and mat with scalar broadcasting
 *
 * Included inside namespace Rhodesia by Builtins.hpp, which provides the
 * standard headers and BuiltinFunc.
 */

#ifndef RHODESIA_ELEMENTWISEMODULE_HPP
#define RHODESIA_ELEMENTWISEMODULE_HPP

/** One argument of an elementwise kernel: a scalar, or the storage of a vec / mat. */
struct ElementwiseOperand {
    const Eigen::VectorXd* vec = nullptr;
    const Eigen::MatrixXd* mat = nullptr;
    double scalar = 0.0;

    ElementwiseOperand(const RhoValue& value, const std::string& name, SourceLocation loc)
        : vec(rhoGetIf<Eigen::VectorXd>(&value)), mat(rhoGetIf<Eigen::MatrixXd>(&value)) {
        if (vec || mat) return;
        if (const auto* i = std::get_if<int64_t>(&value)) scalar = static_cast<double>(*i);
        else if (const auto* d = std::get_if<double>(&value)) scalar = *d;
        else throw ArgumentError(name, "arguments must be numbers, vec or mat", loc);
    }

    bool isScalar() const { return !vec && !mat; }
    Eigen::Index rows() const { return mat ? mat->rows() : vec->size(); }
    Eigen::Index cols() const { return mat ? mat->cols() : 1; }
    const double* data() const { return mat ? mat->data() : vec ? vec->data() : &scalar; }

    std::string shape() const {
        return mat ? std::to_string(rows()) + "x" + std::to_string(cols())
                   : std::to_string(rows());
    }
};

/**
 * Applies `kernel` element by element. All vec / mat arguments must share kind and
 * shape; scalars are broadcast. With only scalars the result is a float64.
 */
template <size_t N, class Kernel>
RhoValue elementwise(const std::string& name, const std::array<const RhoValue*, N>& args,
                     SourceLocation loc, Kernel kernel) {
    std::vector<ElementwiseOperand> operands;
    operands.reserve(N);
    for (const RhoValue* arg : args) operands.emplace_back(*arg, name, loc);

    const ElementwiseOperand* shaped = nullptr;
    for (const auto& op : operands) {
        if (op.isScalar()) continue;
        if (!shaped) {
            shaped = &op;
        } else if (!op.mat != !shaped->mat || op.rows() != shaped->rows() ||
                   op.cols() != shaped->cols()) {
            throw RuntimeError::dimensionMismatch(name, shaped->shape(), op.shape(), loc);
        }
    }

    auto fill = [&](double* out, Eigen::Index size) {
        std::array<double, N> values;
        for (Eigen::Index k = 0; k < size; ++k) {
            for (size_t a = 0; a < N; ++a)
                values[a] = operands[a].data()[operands[a].isScalar() ? 0 : k];
            out[k] = kernel(values);
        }
    };

    if (!shaped) {
        double result = 0.0;
        fill(&result, 1);
        return result;
    }
    if (shaped->mat) {
        Eigen::MatrixXd result(shaped->rows(), shaped->cols());
        fill(result.data(), result.size());
        return result;
    }
    Eigen::VectorXd result(shaped->rows());
    fill(result.data(), result.size());
    return result;
}

/** math.pow / sign / clamp / maximum / minimum. */
inline void registerElementwiseModule(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    auto& math = modules_["math"];

    auto requireArgs = [](const std::string& name, const std::vector<RhoValue>& args,
                          size_t count, SourceLocation loc) {
        if (args.size() != count)
            throw ArgumentError::wrongCount(name, count, args.size(), loc);
    };

    math["pow"] = [requireArgs](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        requireArgs("pow", args, 2, loc);
        return elementwise<2>("pow", {&args[0], &args[1]}, loc,
                              [](const auto& v) { return std::pow(v[0], v[1]); });
    };

    math["sign"] = [requireArgs](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        requireArgs("sign", args, 1, loc);
        return elementwise<1>("sign", {&args[0]}, loc, [](const auto& v) {
            return static_cast<double>((v[0] > 0.0) - (v[0] < 0.0));
        });
    };

    math["clamp"] = [requireArgs](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        requireArgs("clamp", args, 3, loc);
        return elementwise<3>("clamp", {&args[0], &args[1], &args[2]}, loc,
                              [](const auto& v) { return std::clamp(v[0], v[1], v[2]); });
    };

    // Elementwise counterparts of math.max / math.min, which reduce their arguments.
    auto pairwise = [requireArgs](const std::string& name, bool takeMaximum) {
        return [requireArgs, name, takeMaximum](const std::vector<RhoValue>& args,
                                                SourceLocation loc) -> RhoValue {
            requireArgs(name, args, 2, loc);
            const auto* a = std::get_if<int64_t>(&args[0]);
            const auto* b = std::get_if<int64_t>(&args[1]);
            if (a && b) return takeMaximum ? std::max(*a, *b) : std::min(*a, *b);
            return elementwise<2>(name, {&args[0], &args[1]}, loc, [takeMaximum](const auto& v) {
                return takeMaximum ? std::max(v[0], v[1]) : std::min(v[0], v[1]);
            });
        };
    };
    math["maximum"] = pairwise("maximum", true);
    math["minimum"] = pairwise("minimum", false);
}

#endif // RHODESIA_ELEMENTWISEMODULE_HPP
