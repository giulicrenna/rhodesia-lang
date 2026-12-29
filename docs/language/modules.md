---
title: Modules
layout: default
nav_order: 4
parent: Language Reference
---

# Modules

Rhodesia supports two kinds of code organization:

1. **Source files** — single `.rho` files that you include with `include`.
2. **User libraries** — folders with an `info.json` index that describe a
   package; included the same way but discovered automatically.

Both forms use the same `include` statement.

## Including a Source File

```rhodesia
include "math_utils.rho"          // by relative path
include "./lib/math_utils.rho"    // explicit relative path
include "math_utils.rho" as m     // alias the module to `m`
```

After `include "math_utils.rho"` the symbols defined in that file become
available as `math_utils.symbol_name` — or `m.symbol_name` if aliased.

## Selective Import

```rhodesia
include "math_utils.rho"{square, cube}
```

Only `square` and `cube` are imported. Other symbols remain hidden, which
avoids name conflicts.

## User Libraries (`libs/`)

A library is a folder under `libs/`. `include name` loads every `.rho` file
inside it as a single module: subfolders first, then the files at its root, each
group in alphabetical order. No index file is needed (an `index.rho`, if
present, replaces that automatic list). The bundled `libs/math/`
ships with Rhodesia and is imported with a single statement:

```rhodesia
include math
```

Functions are then namespaced: `math.sqrt`, `math.sin`, `math.vec_abs`,
`math.linear_regression`, etc.

The folder structure looks like:

```
libs/
  math/
    info.json     # optional metadata
    core/
    linear_algebra/
    numerical/
    statistics/
```

See [libs-math](../standard-library/libs-math.md) for the full surface area
of the bundled `math` library.

## Files Next to Your Code

`__dir__` is the folder of the `.rho` file it is written in, with `/` as the
separator. Use it to open files shipped with a script or library, whatever the
current working directory is:

```rhodesia
str: template = io.read_file(string.concat(__dir__, "/templates/page.html"))
```

## Search Path

When you write `include "foo"` Rhodesia searches:

1. The directory of the current file.
2. The current working directory.
3. Paths in `RHO_PATH` (colon-separated).
4. `libs/` folders discovered relative to the language installation.

## Conflict Resolution

If two included modules expose the same symbol, qualify it with the module
name. To pick a winner explicitly, use selective import:

```rhodesia
include "stats_utils.rho"{mean}     // pick `mean` from stats_utils
include "vec_utils.rho"{sum}        // pick `sum` from vec_utils
```

## Examples

- [examples/06_modules/simple/](../examples/modules.md) — small files with
  `include`.
- [examples/06_modules/alias/](../examples/modules.md) — aliasing and
  selective import.
- [examples/10_applications/math_library/main.rho](https://github.com/giulicrenna/rhodesia-lang/blob/main/examples/10_applications/math_library/main.rho)
  — using `include math` on the bundled library.