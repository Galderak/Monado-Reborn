# ADR 0015 — Optional Linux and Windows texture workers

Proposed on 2026-12-17 for T286.

## Decision requested

Allow project-authored texture matching rules and numeric texture identifiers in the source tree, and allow a separate versioned GitHub release containing the fitted parameters, recipe index and platform-specific generators. The worker uses profiles fitted against paired textures, including Switch 2 references. Treat the parameters and index as derived data under Article I. This proposal has not been accepted.

## Scope

Keep the worker outside the launcher package. Pin its URL, exact size and SHA-256 at launcher build time. Any change to its contents needs a new published version and a new pin. Opening Mods performs no download. Only an explicit generation request may fetch the worker. The game dump, generated textures, package overrides and comparison captures stay outside Git and the worker. The player supplies an extracted Switch 1 game. Generation and installation happen locally.

## Publication checks

Review the archive and redistribution obligations for the fitted data, native helpers and bundled libraries before publishing. Retain the matching source and license notices for distributed dependencies. The release host must make the exact pinned worker available before the launcher ships. Without approval, keep this feature local and do not publish the worker.
