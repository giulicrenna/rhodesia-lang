---
title: json
layout: default
parent: Standard Library
---

# `json` module

| Function | Description |
|---|---|
| `json.parse(text)` | Parse a JSON document (throws with the error position) |
| `json.stringify(value)` | Compact JSON with sorted keys |
| `json.type_of(value)` | `object`, `array`, `string`, `int`, `float`, `bool`, `null` or `function` |

| JSON | Rhodesia |
|---|---|
| object | `map` (`record` is also accepted when serializing) |
| array | `arr` (`tuple`, `set`, `vec` and `mat` when serializing) |
| integer | `int` (`float64` if it does not fit) |
| other numbers | `float64` |
| `true` / `false` | `bool` |
| `null` | `null` |

Numbers inside a `vec` or `mat` are `float64`, so `[1, 2]` is written as
`[1.0,2.0]`. NaN, infinity, functions and complex numbers cannot be serialized,
and nesting is limited to 200 levels.

Variables are strictly typed: declare the variable with the type the document
holds (`map: user = json.parse(body)`). `== null` is not supported; use
`json.type_of(value) == "null"`.

See [examples/09_stdlib/json_basics.rho](https://github.com/giulicrenna/rhodesia-lang/blob/main/examples/09_stdlib/json_basics.rho).
