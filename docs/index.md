---
layout: home
title: Home

hero:
  name: Rhodesia
  text: Numerical code, strongly typed.
  tagline: A high-performance language for data science, numerical computing and machine learning, with clean syntax on top of Eigen3.
  actions:
    - theme: brand
      text: Download 0.1.2 for Windows
      link: https://github.com/giulicrenna/rhodesia-lang/releases/latest/download/rhodesia-setup-0.1.2.exe
    - theme: alt
      text: Get started
      link: /getting-started

features:
  - title: Vectorized by default
    details: vec and mat are Eigen3-typed; loops compile down to SIMD-friendly ops.
  - title: Strongly typed
    details: "Explicit type: name = value declarations for every primitive and collection."
  - title: Standard library
    details: Math, stats, numerical, vector, matrix, string, mapping, array, datetime, io, net.
  - title: Networking built-in
    details: TCP sockets and HTTP/1.1 client via the net module, zero extra dependencies.
  - title: Module system
    details: Selective imports and aliases; user libraries are discovered through info.json.
  - title: REPL and bytecode VM
    details: Interactive mode with help and vars. Scripts run on a bytecode VM by default.
---

## Quick example

```rhodesia
// Basic Rhodesia program
println("Hello, Rhodesia!")

// Vector operations
vec: u = [1, 2, 3]
vec: v = [4, 5, 6]
float64: dot_product = math.dot(u, v)
println("Dot product:", dot_product)

// Matrix operations
mat: A = [[1, 2], [3, 4]]
mat: B = [[5, 6], [7, 8]]
mat: C = A * B
println("Matrix multiplication:")
println(C)
```

## Explore

- [Installation & Editor Setup](installation.md): Windows installer and the
  **Rhodesia Language Support** VS Code extension (`GiulianoCrenna.RhodesiaLanguage`).
- [Tutorials](tutorials/index.md): guided walkthroughs, REPL and build.
- [API & Architecture](api/index.md): internals, technical reference, performance.
- [Troubleshooting](troubleshooting/index.md): errors and debugging.

## Community

- [Issues](https://github.com/giulicrenna/rhodesia-lang/issues): report a bug or request a feature.
- [Discussions](https://github.com/giulicrenna/rhodesia-lang/discussions): Q&A and ideas.
- Pull requests are welcome.
