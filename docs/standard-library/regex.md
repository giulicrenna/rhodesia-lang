---
title: regex
layout: default
nav_order: 17
parent: Standard Library
---

# `regex` module

Regular expressions with ECMAScript (JavaScript-like) syntax. The text comes
first and the pattern second.

| Function | Description |
|---|---|
| `regex.test(s, pattern)` | `true` if the pattern matches anywhere in `s` |
| `regex.find(s, pattern)` | First match as `[match, group1, ...]`, or `null` |
| `regex.find_all(s, pattern)` | `arr` with every match, each shaped like `find` |
| `regex.replace(s, pattern, replacement)` | Replace every match; `$1` is group 1 |
| `regex.split(s, pattern)` | Split `s` at every match |

Backslashes must be doubled inside a string literal: `"\\d+"`, not `"\d+"`.

```rhodesia
arr: m = regex.find("id=42;", "id=(\\d+)")                        // ["id=42", "42"]
str: d = regex.replace("2026-12-29", "(\\d+)-(\\d+)-(\\d+)", "$3/$2/$1")   // 29/12/2026
arr: parts = regex.split("a, b;c", "[,;]\\s*")                    // ["a", "b", "c"]
bool: whole = regex.test("abc", "^[a-z]+$")                       // anchor to match it all
```

`s` may be at most 10,000 characters: the underlying matcher is recursive and
longer inputs could overflow the stack. Split large texts by line first.
