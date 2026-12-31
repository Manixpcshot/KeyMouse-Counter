# Releasing KeyMouse Counter

**Standing rule: every change to the app ships as a new release.**
No code change is considered done until a new GitHub Release exists for it.

## Steps

1. Bump the version in `src/app.h` (`KMC_VERSION`) — always higher than the last release (e.g. `1.12` → `1.13`).
2. Update `README.md` (title / feature notes) and the release notes in `.github/workflows/release.yml`
   (`NOTES`, and the `default:` tag of `workflow_dispatch`).
3. Build locally to make sure it compiles without warnings (see `README.md` for the Zig / MinGW commands).
4. Commit, merge to `main`, then push the tag `vX.Y` on that commit.
   The `Build & Release` workflow builds `KeyMouseCounter.exe` on GitHub runners and publishes it
   as a Release with that exact asset name.

## Auto-updater compatibility

The in-app updater reads the latest GitHub Release of `Manixpcshot/KeyMouse-Counter` and needs:

- a tag newer than the running `KMC_VERSION` (numeric `major.minor.patch`), and
- an asset named exactly `KeyMouseCounter.exe`.

If either is missing, existing installs will not see the update.
