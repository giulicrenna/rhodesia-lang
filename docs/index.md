---
title: Home
layout: default
nav_order: 1
---

<div class="rho-hero">
  <h1>Numerical code,<br><span>strongly typed.</span></h1>
  <p>Rhodesia is a high-performance language for data science, numerical computing and machine learning, with clean syntax on top of <a href="https://eigen.tuxfamily.org/">Eigen3</a>.</p>
  <a class="btn btn-primary" href="https://github.com/giulicrenna/rhodesia-lang/releases/latest/download/rhodesia-setup-0.1.2.exe">Download 0.1.2 for Windows</a>
  <a class="btn" href="{{ '/getting-started.html' | relative_url }}">Get started</a>
</div>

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

## Features

<div class="rho-grid">
  <div class="rho-card"><strong>Vectorized by default</strong><code>vec</code> and <code>mat</code> are Eigen3-typed; loops compile down to SIMD-friendly ops.</div>
  <div class="rho-card"><strong>Strongly typed</strong>Explicit <code>type: name = value</code> declarations for every primitive and collection.</div>
  <div class="rho-card"><strong>Standard library</strong>Math, stats, numerical, vector, matrix, string, mapping, array, datetime, io, net.</div>
  <div class="rho-card"><strong>Networking built-in</strong>TCP sockets and HTTP/1.1 client via the <code>net</code> module, zero extra dependencies.</div>
  <div class="rho-card"><strong>Module system</strong><code>include mod{symbols}</code> with selective imports and aliases; user libraries found via <code>info.json</code>.</div>
  <div class="rho-card"><strong>REPL</strong>Interactive mode with <code>help</code>, <code>vars</code> and multi-line input via unbalanced braces.</div>
  <div class="rho-card"><strong>Bytecode VM</strong>Scripts run on a bytecode VM by default; <code>--eval</code> selects the slower tree-walking interpreter.</div>
</div>

## Explore

<div class="rho-grid">
  <a class="rho-card" href="{{ '/getting-started.html' | relative_url }}"><strong>Getting Started</strong>First program, REPL, build from source.</a>
  <a class="rho-card" href="{{ '/installation.html' | relative_url }}"><strong>Installation &amp; Editor Setup</strong>Windows installer and VS Code extension.</a>
  <a class="rho-card" href="{{ '/language/' | relative_url }}"><strong>Language Reference</strong>Syntax, types, control flow, functions, modules, exceptions.</a>
  <a class="rho-card" href="{{ '/standard-library/' | relative_url }}"><strong>Standard Library</strong>Math, stats, vector, matrix, string, datetime, io, net.</a>
  <a class="rho-card" href="{{ '/examples/basics.html' | relative_url }}"><strong>Examples</strong>Data structures, collections, I/O, ML, modules.</a>
  <a class="rho-card" href="{{ '/tutorials/basics.html' | relative_url }}"><strong>Tutorials</strong>Guided walkthroughs, REPL and build.</a>
  <a class="rho-card" href="{{ '/api/architecture.html' | relative_url }}"><strong>API &amp; Architecture</strong>Internals, technical reference, performance.</a>
  <a class="rho-card" href="{{ '/troubleshooting/errors.html' | relative_url }}"><strong>Troubleshooting</strong>Errors and debugging.</a>
</div>

## Editor support

Install the **Rhodesia Language Support** extension by publisher
`GiulianoCrenna` from the VS Code Marketplace
([GiulianoCrenna.RhodesiaLanguage](https://marketplace.visualstudio.com/items?itemName=GiulianoCrenna.RhodesiaLanguage))
for syntax highlighting, snippets, and language tooling on `.rho` files.
See [Installation & Editor Setup](installation.md) for verification steps and
offline VSIX install.

## Community

- **GitHub**: [https://github.com/giulicrenna/rhodesia-lang](https://github.com/giulicrenna/rhodesia-lang)
- **Issues**: [report a bug or request a feature](https://github.com/giulicrenna/rhodesia-lang/issues)
- **Discussions**: [Q&A and ideas](https://github.com/giulicrenna/rhodesia-lang/discussions)
- **Contributions**: pull requests welcome.

---

© 2025 Rhodesia Language Project — MIT License.
