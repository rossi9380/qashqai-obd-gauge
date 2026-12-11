# scripts/tests — not run in CI for this fork

These are the upstream XiaoZhi build/release tooling tests. They assume
the upstream multi-board tree (dozens of boards, an 18-variant
representative list) and fail against this single-board fork:
verified locally 2026-12-10, 110 tests, 6 failures + 38 errors, all
caused by missing upstream board directories and the multi-board
representative list — not by this repo's code.

The CI gate for this repo is the host test suite instead:

```bash
bash tests/run_tests.sh
```

The files are kept for reference only. Do not re-enable them in the
workflows without first trimming them to the single `es3n28p-gauge`
board.
