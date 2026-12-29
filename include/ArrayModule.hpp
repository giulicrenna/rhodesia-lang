/**
 * @file ArrayModule.hpp
 * @brief array.sort / filter / reduce / map: the builtins that call back into Rhodesia.
 *
 * Included from Builtins.hpp. The `args` of a builtin may be a buffer the VM
 * reuses for the next call, so everything is copied out before the first callback.
 */
#ifndef RHODESIA_ARRAY_MODULE_HPP
#define RHODESIA_ARRAY_MODULE_HPP

namespace arrays {

inline std::vector<RhoValue> itemsOf(const RhoValue& value, const std::string& name,
                                     SourceLocation loc) {
    const auto* arr = std::get_if<std::shared_ptr<RhoArray>>(&value);
    if (!arr) throw ArgumentError(name, "first argument must be arr", loc);
    std::vector<RhoValue> items;
    items.reserve((*arr)->size());
    for (size_t i = 0; i < (*arr)->size(); ++i) items.push_back((*arr)->get(i));
    return items;
}

inline RhoValue functionArg(const RhoValue& value, const std::string& name, SourceLocation loc) {
    if (!std::holds_alternative<std::shared_ptr<RhoFunction>>(value))
        throw ArgumentError(name, "second argument must be a function", loc);
    if (!concurrency::caller) throw RuntimeError(name + ": not available here", loc);
    return value;
}

inline std::shared_ptr<RhoArray> toArray(const std::vector<RhoValue>& items) {
    auto arr = std::make_shared<RhoArray>();
    for (const auto& item : items) arr->push(item);
    return arr;
}

inline bool truthy(const RhoValue& value) {
    if (const auto* flag = std::get_if<bool>(&value)) return *flag;
    if (const auto* text = rhoGetIf<std::string>(&value)) return !text->empty();
    if (std::holds_alternative<std::shared_ptr<RhoNull>>(value)) return false;
    return !isScalar(value) || toDouble(value) != 0.0;
}

/** Strict weak order over numbers (NaN last) or strings. */
inline bool keyLess(const RhoValue& a, const RhoValue& b) {
    if (const auto* text = rhoGetIf<std::string>(&a)) return *text < *rhoGetIf<std::string>(&b);
    const auto* x = std::get_if<int64_t>(&a);
    const auto* y = std::get_if<int64_t>(&b);
    if (x && y) return *x < *y;
    const double left = toDouble(a), right = toDouble(b);
    return !std::isnan(left) && (std::isnan(right) || left < right);
}

inline void checkKeys(const std::vector<RhoValue>& keys, SourceLocation loc) {
    if (keys.empty()) return;
    const bool text = rhoHolds<std::string>(keys.front());
    for (const auto& key : keys) {
        const bool number = isScalar(key) && !std::holds_alternative<bool>(key);
        if (text ? !rhoHolds<std::string>(key) : !number)
            throw ArgumentError("array.sort", "keys must be all numbers or all strings", loc);
    }
}

}  // namespace arrays

inline void registerArrayAlgorithms(
    std::unordered_map<std::string,
        std::unordered_map<std::string, BuiltinFunc>>& modules_)
{
    auto& array = modules_["array"];

    // array.sort(a [, key]) -> new arr, stable; key(item) gives the value to order by
    array["sort"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() < 1 || args.size() > 2)
            throw ArgumentError("array.sort", "expected an arr and an optional key function", loc);
        const auto items = arrays::itemsOf(args[0], "array.sort", loc);
        std::vector<RhoValue> keys;
        if (args.size() == 2) {
            const RhoValue fn = arrays::functionArg(args[1], "array.sort", loc);
            keys.reserve(items.size());
            for (const auto& item : items) keys.push_back(concurrency::caller(fn, {item}));
        } else {
            keys = items;
        }
        arrays::checkKeys(keys, loc);
        std::vector<size_t> order(items.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::stable_sort(order.begin(), order.end(),
                         [&](size_t a, size_t b) { return arrays::keyLess(keys[a], keys[b]); });
        auto sorted = std::make_shared<RhoArray>();
        for (size_t i : order) sorted->push(items[i]);
        return sorted;
    };

    // array.filter(a, fn) -> new arr with the items for which fn(item) is truthy
    array["filter"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 2) throw ArgumentError::wrongCount("array.filter", 2, args.size(), loc);
        const auto items = arrays::itemsOf(args[0], "array.filter", loc);
        const RhoValue fn = arrays::functionArg(args[1], "array.filter", loc);
        std::vector<RhoValue> kept;
        for (const auto& item : items)
            if (arrays::truthy(concurrency::caller(fn, {item}))) kept.push_back(item);
        return arrays::toArray(kept);
    };

    // array.map(a, fn) -> new arr with fn(item); also written a.map(fn)
    array["map"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() != 2) throw ArgumentError::wrongCount("array.map", 2, args.size(), loc);
        auto items = arrays::itemsOf(args[0], "array.map", loc);
        const RhoValue fn = arrays::functionArg(args[1], "array.map", loc);
        for (auto& item : items) item = concurrency::caller(fn, {item});
        return arrays::toArray(items);
    };

    // array.reduce(a, fn [, initial]) -> fn(fn(initial, a[0]), a[1])...
    array["reduce"] = [](const std::vector<RhoValue>& args, SourceLocation loc) -> RhoValue {
        if (args.size() < 2 || args.size() > 3)
            throw ArgumentError("array.reduce", "expected an arr, a function and an optional initial value", loc);
        const auto items = arrays::itemsOf(args[0], "array.reduce", loc);
        const RhoValue fn = arrays::functionArg(args[1], "array.reduce", loc);
        const bool seeded = args.size() == 3;
        if (!seeded && items.empty())
            throw ArgumentError("array.reduce", "empty arr needs an initial value", loc);
        RhoValue total = seeded ? args[2] : items.front();
        for (size_t i = seeded ? 0 : 1; i < items.size(); ++i)
            total = concurrency::caller(fn, {total, items[i]});
        return total;
    };
}

#endif // RHODESIA_ARRAY_MODULE_HPP
