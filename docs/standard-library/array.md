---
title: array
layout: default
nav_order: 9
parent: Standard Library
---

# `array` module

Dynamic, mutable, heterogeneous array helpers. Use `array` when you need
push/pop semantics; use `vec` for fixed-shape numeric work.

## Construction

| Function | Description |
|---|---|
| `array.create(...)` | Create from a list of values |
| `array.empty()` | New empty array |

## Mutation

| Function | Description |
|---|---|
| `array.push(a, value)` | Append `value` to `a` |
| `array.pop(a)` | Remove and return the last element |
| `array.resize(a, n)` | Resize `a` to length `n` |
| `array.clear(a)` | Remove all elements |

## Inspection

| Function | Description |
|---|---|
| `array.size(a)` | Number of elements |
| `array.isempty(a)` | `true` if `a` has no elements |

## Ordering and higher-order functions

None of these modify `a`; they return a new value.

| Function | Description |
|---|---|
| `array.sort(a)` | Sorted copy; items must be all numbers or all strings |
| `array.sort(a, key)` | Sorted by `key(item)`, which returns a number or a string |
| `array.filter(a, fn)` | Items for which `fn(item)` is truthy |
| `array.map(a, fn)` | `fn(item)` for each item; also `a.map(fn)` |
| `array.reduce(a, fn)` | `fn(fn(a[0], a[1]), a[2])...`; `a` must not be empty |
| `array.reduce(a, fn, initial)` | Same, starting from `initial` |

The sort is stable and ascending. To sort numbers in descending order use
`lambda(x) -> 0 - x` as the key.

```rhodesia
arr: words = string.split("pera,uva,higo", ",")
arr: by_length = array.sort(words, lambda(w) -> string.length(w))   // uva, pera, higo
arr: long_ones = array.filter(words, lambda(w) -> string.length(w) > 3)
```

## Indexing

Arrays support `a[i]` for both reading and writing. Indices are 0-based
and bounds-checked.

## Examples

```rhodesia
arr: a = array.empty()
array.push(a, 1)
array.push(a, "two")
array.push(a, [3.0, 4.0])

int: n = array.size(a)          // 3
a[0] = 99                       // in-place update
```

For literal syntax, use `vec` for numeric arrays or `tuple` for short
immutable sequences.