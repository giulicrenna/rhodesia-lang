---
title: os
layout: default
nav_order: 16
parent: Standard Library
---

# `os` module

| Function | Description |
|---|---|
| `os.args()` | `arr` of strings passed after the script |
| `os.env(name)` | Value of an environment variable, or `null` if unset |
| `os.env(name, fallback)` | Same, returning `fallback` if unset |
| `os.exit()` / `os.exit(code)` | End the program with an exit code (default 0) |

```bash
rhodesia report.rho sales.csv --verbose
```

```rhodesia
arr: args = os.args()          // ["sales.csv", "--verbose"]
if array.isempty(args) {
    println("usage: report.rho <file>")
    os.exit(1)
}
str: port = os.env("PORT", "8080")
```

`os.exit` closes open files and ends the process immediately, including any
tasks started with `thread.spawn`.
