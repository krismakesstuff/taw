# Releasing

Full releases come from the `publish` branch and betas from the `beta` branch, and nowhere else.
Pushes to `main` only build and test (CI); tags don't trigger anything.

## A beta

For trying what's on `main` before it's a release. It has the same downloads for every platform,
built from one commit, and is marked as a pre-release: the last full release stays "Latest".

1. On `main`: `project(taw VERSION x.y.z ...)` in `CMakeLists.txt` is the version it's a beta of, and
   `TAW_PRERELEASE` under it says which beta (`"beta.1"`, then `"beta.2"`). The notes are the
   CHANGELOG's `## Unreleased` section as it stands; it stays Unreleased.
2. Bring `beta` up to `main` and push it (the first time, `git push origin main:beta` makes it).

   ```
   git checkout beta
   git merge --ff-only main
   git push origin beta
   ```

3. Look the draft over, try the downloads, and publish it, as below. Leave "Set as a pre-release"
   ticked.

## A full release

1. On `main`: set the version in `CMakeLists.txt` (`project(taw VERSION x.y.z ...)`, and
   `TAW_PRERELEASE` to `""`) and give
   `CHANGELOG.md` a `## [x.y.z] - yyyy-mm-dd` section with the notes. Merge as usual.
2. Optional dry run: Actions → Release → Run workflow, on `main`. It builds and packages every
   platform and keeps the downloads as the run's artifacts, without making a release.
3. Publish: bring `publish` up to `main` and push it.

   ```
   git checkout publish
   git merge --ff-only main
   git push origin publish
   ```

   The Release workflow stops at once if that version already has a tag or a release (bump the
   version), or if CHANGELOG.md has no section for it. Otherwise it builds Windows, macOS
   and Linux, runs the self-tests, and makes a **draft** release `vx.y.z` with the downloads, FFmpeg's source,
   `SHA256SUMS.txt` and the CHANGELOG notes.
4. Look the draft over on the Releases page (download and try them), then publish it.
   Publishing creates the `vx.y.z` tag on the commit it was built from.

To rebuild a draft (a fix before publishing): delete the draft, push the fix to
`publish` (or `beta`).

## Keeping publish and beta safe

In the repository's Settings → Branches (or Rules), protect `publish` and `beta`: only the maintainer may
push, no force pushes, no deletion. Then a release can only start from a deliberate push.
