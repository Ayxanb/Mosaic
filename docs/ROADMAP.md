# Roadmap

Intended direction, in order. It carries no dates and is not a commitment. Items move or drop as evidence changes. What has been done is in the [changelog](../CHANGELOG.md).

Every item follows the [Manifesto](../MANIFESTO.md): one way to do each thing, nothing unwired, and a real execution path that proves it.

## 0.2.0

The first tagged release.

- **Release packaging.** The tag workflow that publishes checked SDK archives (`win-mingw-shipping` and `linux-vulkan-shipping`) has to complete on its first tag.
- **CI coverage.** Build `win-mingw-profile`, run smoke tests on Windows, and commit golden frame references for the CI renderer (see [CI Baselines](reference/ci-baselines.md#golden-frames)).

## Criteria for 1.0.0

1.0.0 means a minor release no longer breaks the source API. It needs:

- A public API that has gone through at least one minor release without a breaking change outside the deprecation policy.
- No Experimental modules, and no Beta surface in the installed headers.
- Release packaging that is automated and reproducible from a tag, proven by at least one release.
- Tests on at least one hardware GPU per supported operating system, with a record of which devices and drivers were used.
- Scheduled libFuzzer runs for every parser of untrusted input, including the formats that have no harness today.
- Documented file format versions for packs, scenes and world binaries, each with a stated compatibility rule.
- A game built outside this repository that ships against a released SDK.

See [Versioning and ABI](reference/versioning-and-abi.md).
