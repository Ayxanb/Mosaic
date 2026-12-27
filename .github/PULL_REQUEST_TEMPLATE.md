## Summary

<!-- What changes and why. -->

## Verification

<!-- The commands you ran and their results. See "Definition of Done" in CONTRIBUTING.md. -->

- [ ] Docs or script-only: `python scripts/verify.py --checks-only`
- [ ] C++, Slang, build or public API (Windows): `python scripts/verify.py --preset win-mingw-debug --preset win-mingw-headless`
- [ ] Linux headless and sanitizers: `python3 scripts/verify.py --preset linux-gcc14-headless --preset linux-clang-asan-ubsan`

## Checklist

- [ ] Commits follow Conventional Commits and are atomic
- [ ] `CHANGELOG.md` updated if an SDK user would notice the change
- [ ] Breaking changes and deprecations have migration notes
- [ ] Documentation matches the code
- [ ] `THIRD_PARTY_LICENSES.md` regenerated if vendored code changed
