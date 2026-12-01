# Box2D

Upstream: https://github.com/erincatto/box2d (documentation: https://box2d.org/documentation/)

Version: **3.2.0**, resolved from the `vcpkg.json` manifest baseline without an
override. The engine's physics contracts follow this 3.x behavior, so a
baseline bump that moves Box2D is a reviewed change that revalidates
contact/sensor semantics. The 3.1.1 → 3.2.0 migration changed three call sites
in `Physics.Scene.cpp`:

- begin-touch events carry a transient `b2ContactId` instead of a manifold, so
  the manifold is read through `b2Contact_GetData` after `b2Contact_IsValid`;
- `b2ChainDef.count` became `b2ChainDef.pointCount`;
- `b2Body_EnableSleep` became `b2Body_EnableSleeping`.

3.2.0 also makes chain shapes segment based and redesigns joint definitions;
PPR uses the `b2ChainDef`/`b2CreateChain` seam only, whose fields PPR sets
(`points`, `pointCount`, `isLoop`, `materials`, `materialCount`) are unchanged.

## License

MIT (Copyright (c) 2022 Erin Catto). Keep the notice with redistributed
software.

| File | Bytes | SHA-256 |
|---|---:|---|
| LICENSE | 1067 | 68a3e676d7e94093b102d5cba0d4e04af812040d6f230c3db67a6664574e43d2 |

The preserved file is the installed vcpkg notice (`share/box2d/copyright`).

## Integration scope

- `engine.physics` is the only consumer and the boundary: box2d types never
  appear past it (`EXTERNAL_SYSTEM_PRIVATE_DEPS box2d::box2d`).
  - `:scene` owns the RAII world (`Physics.Scene.cpp` includes
    `box2d/box2d.h`), bodies, sensors, contact/sensor event draining, sleep
    control, and the serial-keyed static-body chain API.
  - `:chunk_colliders` builds caller-owned terrain chains with indexed,
    diffed, budget-bounded rebuilds.
  - `:coupling` publishes sorted events and body states into caller buffers;
    the two reserved force/velocity seams return `function_not_supported`.
- On the Windows `x64-windows` triplet Box2D ships as a runtime DLL staged
  beside PPR executables, so binary redistribution carries its notice.
- Dependency direction is load-bearing: `engine.physics` links PRIVATE
  `box2d::box2d`, `game` gets its driver-owned `Scene`/`ChunkColliders`
  through PRIVATE `engine.physics`, and `engine.app` links neither. Only
  `lib/engine/tests/sim` links `engine.physics` privately for its tests.
