# Contributing to ARISE

Use C++20, keep public headers under `include/arise`, and preserve the separation between infrastructure and runtime behavior. Every behavior change should include focused tests.

Before opening a change, configure a clean build, compile it, run CTest, and run `format-check` when clang-format is installed. Enable clang-tidy for local analysis with `-DARISE_ENABLE_CLANG_TIDY=ON`.

Keep commits narrow, explain operational impact in pull requests, and avoid introducing undocumented deployment dependencies.
