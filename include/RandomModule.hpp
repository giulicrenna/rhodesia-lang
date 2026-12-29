/**
 * @file RandomModule.hpp
 * @brief Seedable random numbers: math.seed / rand / randn / randint / shuffle
 *
 * std::mt19937_64 is fully specified by the standard but the <random>
 * distributions are not, so values are derived from the raw engine output here.
 * A seed then gives the same sequence on every compiler and platform.
 *
 * Included inside namespace Rhodesia by Builtins.hpp, which provides the
 * standard headers and BuiltinFunc.
 */

#ifndef RHODESIA_RANDOMMODULE_HPP
#define RHODESIA_RANDOMMODULE_HPP

namespace random {

/** Seeded from the clock until math.seed() is called. */
inline std::mt19937_64& engine() {
    // Shared by every thread (guarded by the interpreter lock) so a seed covers them all
    static std::mt19937_64 gen{
        static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())
    };
    return gen;
}

/** Uniform in [0, 1) with 53 random bits. */
inline double uniform() {
    return static_cast<double>(engine()() >> 11) * 0x1.0p-53;
}

/** Standard normal (Box-Muller). No cached second value, so seeding stays exact. */
inline double normal() {
    constexpr double TWO_PI = 6.283185307179586476925286766559;
    const double radius = std::sqrt(-2.0 * std::log(1.0 - uniform()));
    return radius * std::cos(TWO_PI * uniform());
}

/** Uniform integer in [0, bound), rejecting the values that would bias the modulo. */
inline uint64_t below(uint64_t bound) {
    const uint64_t threshold = (0 - bound) % bound;
    uint64_t draw = engine()();
    while (draw < threshold) draw = engine()();
    return draw % bound;
}

inline int64_t integerArg(const std::vector<RhoValue>& args, size_t index,
                          const std::string& name, SourceLocation loc) {
    if (const auto* value = std::get_if<int64_t>(&args[index])) return *value;
    throw ArgumentError(name, "argument " + std::to_string(index + 1) + " must be int", loc);
}

/**
 * Scalar, vec or mat of draws, depending on how many size arguments start at
 * args[first] (none, n, or rows and cols).
 */
template <class Draw>
RhoValue shaped(const std::vector<RhoValue>& args, size_t first, const std::string& name,
                SourceLocation loc, Draw draw) {
    const size_t dims = args.size() - first;
    if (dims == 0) return draw();
    if (dims > 2) throw ArgumentError(name, "expected at most 2 size arguments", loc);

    const int64_t rows = integerArg(args, first, name, loc);
    const int64_t cols = dims == 2 ? integerArg(args, first + 1, name, loc) : 1;
    if (rows < 0 || cols < 0) throw ArgumentError(name, "sizes cannot be negative", loc);

    if (dims == 1) {
        Eigen::VectorXd out(rows);
        for (Eigen::Index i = 0; i < out.size(); ++i) out(i) = draw();
        return out;
    }
    Eigen::MatrixXd out(rows, cols);
    // Row by row, so that the values read in the order they print.
    for (Eigen::Index i = 0; i < out.rows(); ++i)
        for (Eigen::Index j = 0; j < out.cols(); ++j) out(i, j) = draw();
    return out;
}

/** Fisher-Yates over the positions [0, n), calling swap(i, j). */
template <class Swap>
void fisherYates(uint64_t n, Swap swap) {
    for (uint64_t i = n; i > 1; --i) swap(i - 1, below(i));
}

} // namespace random

inline void registerRandomModule(
    std::unordered_map<std::string, BuiltinFunc>& functions_,
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    auto& math = modules_["math"];

    math["seed"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1) throw ArgumentError::wrongCount("seed", 1, args.size(), loc);
        const int64_t seed = random::integerArg(args, 0, "seed", loc);
        random::engine().seed(static_cast<uint64_t>(seed));
        return seed;
    };

    math["rand"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        return random::shaped(args, 0, "rand", loc, random::uniform);
    };

    math["randn"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        return random::shaped(args, 0, "randn", loc, random::normal);
    };

    // randint(low, high[, n[, m]]): integers in [low, high), like range().
    math["randint"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() < 2) throw ArgumentError("randint", "expected at least low and high", loc);
        const int64_t low = random::integerArg(args, 0, "randint", loc);
        const int64_t high = random::integerArg(args, 1, "randint", loc);
        if (low >= high) throw ArgumentError("randint", "low must be less than high", loc);
        const uint64_t span = static_cast<uint64_t>(high) - static_cast<uint64_t>(low);
        auto draw = [low, span]() {
            return static_cast<int64_t>(static_cast<uint64_t>(low) + random::below(span));
        };
        if (args.size() == 2) return draw();
        return random::shaped(args, 2, "randint", loc,
                              [&draw]() { return static_cast<double>(draw()); });
    };

    // shuffle(n) -> arr with a permutation of 0..n-1;
    // shuffle(vec) / shuffle(mat) -> copy with its elements / rows reordered.
    math["shuffle"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 1) throw ArgumentError::wrongCount("shuffle", 1, args.size(), loc);
        if (const auto* vec = rhoGetIf<Eigen::VectorXd>(&args[0])) {
            Eigen::VectorXd out = *vec;
            random::fisherYates(out.size(), [&](uint64_t i, uint64_t j) {
                std::swap(out(i), out(j));
            });
            return out;
        }
        if (const auto* mat = rhoGetIf<Eigen::MatrixXd>(&args[0])) {
            Eigen::MatrixXd out = *mat;
            random::fisherYates(out.rows(), [&](uint64_t i, uint64_t j) {
                out.row(i).swap(out.row(j));
            });
            return out;
        }
        const int64_t n = random::integerArg(args, 0, "shuffle", loc);
        if (n < 0) throw ArgumentError("shuffle", "size cannot be negative", loc);
        std::vector<int64_t> order(static_cast<size_t>(n));
        for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int64_t>(i);
        random::fisherYates(order.size(), [&](uint64_t i, uint64_t j) {
            std::swap(order[i], order[j]);
        });
        auto out = std::make_shared<RhoArray>();
        for (int64_t value : order) out->push(RhoValue{value});
        return out;
    };

    // The bare rand() keeps working and now honours math.seed() and sizes.
    functions_["rand"] = math["rand"];
}

#endif // RHODESIA_RANDOMMODULE_HPP
