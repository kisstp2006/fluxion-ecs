# Fluxion ECS

The world, and everything in it: a C core with a C3 module and a C# layer
over it. On every core the machine has, or on none at all, which is the
browser.

## Use

```c
fx_ecs_world *world;
fx_ecs_world_create(&world);

fx_ecs_component position, velocity;
const fx_ecs_type *two_floats = FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32});
fx_ecs_register(world, &(fx_ecs_component_desc){"Position", two_floats, sizeof(Position)}, &position);
fx_ecs_register(world, &(fx_ecs_component_desc){"Velocity", two_floats, sizeof(Velocity)}, &velocity);

fx_ecs_component shape[] = {position, velocity};
fx_ecs_entity ship;
fx_ecs_spawn_with(world, shape, (const void *const[]){&(Position){0, 0}, &(Velocity){1, 0}}, 2, &ship);

fx_ecs_query q;
fx_ecs_query_init(world, shape, 2, 0, &q);
for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);) {
    Position *at = chunk.columns[0];
    const Velocity *speed = chunk.columns[1];
    for (size_t i = 0; i < chunk.count; i++) at[i].x += speed[i].x * delta;
}
```

```csharp
using var world = new World();
var ship = world.Spawn(new Position(0, 0), new Velocity(1, 0));

foreach (var chunk in world.Query<Position, Velocity>())
{
    var at = chunk.Column<Position>(0);
    var speed = chunk.Column<Velocity>(1);
    for (var i = 0; i < at.Length; i++) at[i].X += speed[i].X * delta;
}

using var jobs = new Scheduler();
world.Query<Position, Velocity>().Each(jobs, 1024, chunk => Move(chunk, delta));
```

A query to keep in a field is `world.Prepare<Position, Velocity>()`: its ids
are looked up once, and each `foreach` over it starts a pass from them,
allocating nothing. In C# an entity is an `EntityId`.

The C3 module (`import fluxion::ecs;`) is the same calls as methods on
`ecs::World`, with `world.component(Position, "Position")` describing the
struct from its own fields at compile time and `chunk.column(Position, 0)` a
slice.

**Entities are grouped by what they are made of.** Everything with exactly the
same set of components lives in one table, in rows that line up, so a query
hands out plain arrays and the loop over them is an ordinary loop the compiler
can vectorise. There is no branch inside it asking whether this one has a
velocity: the query answered that when it chose which tables to visit.

**Adding a component moves the entity.** Its row is copied into the table with
the larger set and taken out of the one it was in - a few copies, and the
price of the layout above. `fx_ecs_spawn_with` puts an entity straight into its
final table, and `fx_ecs_spawn_many` puts a whole batch there from columns
(what the C# `SpawnMany` hands over).

**An entity is eight bytes with a generation in them.** A handle to something
that died reads as dead for ever, however many times its slot is reused. It is
a [Fluxion Id](https://github.com/kisstp2006/fluxion-id) handle, and zero is
none, so a zeroed component holds no entity.

## A component is plain data, described once

A component type is a name and a type: a tree of plain data with a struct at
its root, built from these, and laid out as C lays out the matching struct.

| Kind | What it is |
| --- | --- |
| bool | one byte, 0 or 1 |
| uint, int | 1 to 128 bits, in the smallest of 1, 2, 4, 8 or 16 bytes it fits |
| float | 16, 32 or 64 bits |
| entity | an entity, rewritten when a world is loaded |
| enum | a tag of 1 to 64 bits and its members' names, worth 0, 1, 2... |
| array | a count of one type, one after another |
| struct | named fields in order; with none, a tag in no bytes |

From that one type come the bytes a save writes, the layout C, C3 and C# agree
on, and where the entities inside a component are. The size and alignment
given with it are checked against the type's, which is what catches a struct
and its description that have drifted apart. The core writes the type out in
[Fluxion Data](https://github.com/kisstp2006/fluxion-data)'s grammar, `entity`
as `packed(u64){index:u32,generation:u32}`, and the XXH64 of that text is the
fingerprint a save checks, the same as the Zig library's. Nobody writes the
text: the type is always given as a tree.

```c
FX_ECS_STRUCT({"tint", FX_ECS_ENUM(8, "red", "green", "blue")},
              {"scale", FX_ECS_ARRAY(3, FX_ECS_F32)},
              {"leader", FX_ECS_ENTITY})
```

No pointers, slices, optionals or unions: a row is moved by copying it, a
removal is a swap with the last row, a column is handed to a job as an array,
and a world is written to a file that opens on another machine. Every one of
those stops being true the moment a component holds a pointer.

In C# a component is a struct marked `[Component]`, and `Fluxion.Ecs.Generators`
writes its name and type from the fields at compile time, so it needs no
reflection and works compiled ahead of time (NativeAOT). A struct that is not
marked is refused. A struct with no fields is a tag, in no bytes.
`SnakeCaseFields = true` names `AngularVelocity` as `angular_velocity`, for
saves other languages wrote, and `[SavedAs]` keeps an older save's names: one
name renames a field, several spread a struct of that many same-typed fields
over them.

```csharp
[Component]
public struct Placed
{
    [SavedAs("x", "y")] public Vector2 Position; // saved as x:f32, y:f32
    [SavedAs("angle")] public float Rotation;
}
```

```xml
<ProjectReference Include=".../Fluxion.Ecs.Generators/Fluxion.Ecs.Generators.csproj"
                  OutputItemType="Analyzer" ReferenceOutputAssembly="false" />
```

## On every core, and on none

`fx_ecs_each` cuts the matching rows into pieces of at most `grain` rows and
hands them to a [Fluxion Jobs](https://github.com/kisstp2006/fluxion-jobs)
scheduler, which the library carries (`fx_jobs_*` from the same shared
library, `Scheduler` in C#). Pieces do not overlap, so nothing locks. With no
scheduler the same call runs them on the calling thread, which is what a
browser build does. What a piece must not do is change the world's shape:
collect what to change and do it after.

## Switching things off

An entity switched off carries `World.Inactive` (`fx_ecs_inactive_id`), and a
query skips every table that has it - unless it names it, or is made with
`FX_ECS_QUERY_ALL`. Its components stay on it and `fx_ecs_get` reads them.

A component switched off (`fx_ecs_set_enabled`) is moved under its twin: the
same bytes under an id of its own, named `disabled:` and the component's name.
To everything that asks for the component it is not there; switched back on,
it has the value it had. A save writes it under the twin's name and reads it
back switched off.

## Writing a world down

```
FXWD              four bytes, so a file that is not one is noticed at once
version           one byte, then three of zero
components        how many, then each one's name and type fingerprint
shapes            every table holding something: its components, and which
                  entity is in which row
values            every table's columns, through Fluxion Data's rules
```

**The same world is the same bytes as the Zig library's.** The tests build the
world a Zig program saved (`Data/UnitTests/World/zig_world.fxwd`) - from C,
and from C# with its types made from the struct fields - and compare the
save byte for byte, then read the Zig file back.

**The shapes come before the values.** Every entity in the file exists before
the first value is read, so an `entity` inside a component is rewritten to the
one this world made while reading, in one pass. Loading mints new handles: a
generation counts how many things have lived in a slot, and a fresh world has
had none.

**A component is found by name and checked by fingerprint.** A file whose
`Position` has grown a `z` is refused with `FX_ECS_COMPONENT_CHANGED` rather
than read as something it is not, and a file cut short or bent anywhere is
read as something or refused, never read past its end (the tests bend every
bit of a save).

## Speed

Against the Zig library this replaced, on Windows on an 8-thread laptop, the
median of five runs taken in turn with the Zig one (`zig build bench`, the
same cases filled from the same seed through the same generator):

| Case | Zig | C | |
| --- | --- | --- | --- |
| 100k entities spawned, two components | 17.6 ms | 12.1 ms | 1.5× |
| 100k entities spawned, five components | 32.1 ms | 15.5 ms | 2.1× |
| 100k entities spawned, three shapes | 22.2 ms | 12.6 ms | 1.8× |
| 100k entities despawned, shuffled | 11.3 ms | 10.5 ms | 8% less: memory's time, a few cache misses an entity on both |
| A query over 100k, one table | 80 µs | 37 µs | 2.2× |
| A query over 100k in 64 tables | 149 µs | 45 µs | 3.3× |
| A query over 100k in 256 tables | 202 µs | 79 µs | 2.6× |
| A query over 100k in 1024 tables | 359 µs | 347 µs | 3% less (the fastest runs: 138 against 127 µs) |
| A query over 100k in 4096 tables | 1003 µs | 673 µs | 1.5× |
| `each` over 100k, no workers | 124 µs | 40 µs | 3.1× |
| `each` over 100k, 7 workers | 45 µs | 22 µs | 2.0× |
| 100k components added and taken off | 22.5 ms | 12.3 ms | 1.8× |
| The same from a table of five | 39.5 ms | 16.9 ms | 2.3× |
| 100k components switched off and on | 19.0 ms | 10.1 ms | 1.9× |
| A world of 100k saved | 8.5 ms | 3.6 ms | 2.4× |
| A world of 100k loaded | 29.2 ms | 19.9 ms | 1.5× |

The machine was busy with other work while these ran, so single runs spread
widely; the median and the fastest of the five agree on which is quicker in
every case. Where the two are close - a despawn, a query over a thousand small
tables - the time is the memory's: each is a handful of cache misses an
entity or a table, the same misses on both.

A spawn finds its table through a hash of the sorted set and copies each value
with a load and a store for the common sizes; a move between tables follows an
edge cached on the table it leaves. A table is one allocation - its column
headers, its ids, its entities and every column - and a query asks for the
next one while the caller works through this one; the loop over the rows is
the caller's own. A save writes a column a value type at a time
through Fluxion Data's integer runs, and reserves the bytes a column can take
once.

A binding reads without a call: `fx_ecs_view_of` hands out the start of the
world itself - its slots, its tables, its entity count and its structure
count - which the world keeps up to date. The C# layer's `Find`, `IsAlive`,
`Has`, `Count` and `Structure` read it in place: an entity is alive when one
64-bit word of its slot is its generation and the taken flag, and a table's
sorted ids end in `FX_ECS_NO_COMPONENT`, so a reader walks them without a
count. A component read by entity in C# this way costs about 3.5 ns, against
3.7 ns for the Zig engine's `world.get`, both pinned to one core.

## Layout

| Folder | What is in it |
| --- | --- |
| `Code/Core/World/` | The C header (`fluxion_ecs.h`), the C3 module (`C3/`), the C# layer (`Managed/Fluxion.Ecs/`) and its type generator (`Managed/Fluxion.Ecs.Generators/`). |
| `Code/Core/World/Implementation/` | The core: component types, the world and its tables, entities, queries, saving. |
| `UnitTests/CoreTest/World/` | The C tests, the C3 and the C# tests. |
| `Data/UnitTests/World/` | A world the Zig library saved, read and rebuilt by the tests. |
| `Tools/Bench/` | The benchmark. |

## Build

```bash
zig build test                    # the C API, a Zig library's world, and a wasm32 build
zig build native                  # fluxion_ecs (shared) and fluxion_ecs_static
zig build native -Dtarget=wasm32-freestanding
zig build test-c3 -Dc3c=<c3c>     # the C3 module
zig build test-managed            # the C# layer (.NET 10)
zig build test-aot                # the same, compiled ahead of time
zig build bench [-- --out ecs.json]
```

On an x86-64 computer it is built for processors with AVX2 and FMA (x86-64-v3),
whichever computer that is. `-Dcpu=` names another, `-Dcpu=native` its own; with
`-Dtarget=` alone it is the plainest of that kind.

The format's rules ([Fluxion Data](https://github.com/kisstp2006/fluxion-data))
and the scheduler ([Fluxion Jobs](https://github.com/kisstp2006/fluxion-jobs))
are compiled into the library: one library to link.

The Zig API (`src/`) was replaced by this C core on 2026-12-07; a Zig program
uses the C header (`@cImport` or `addTranslateC`). Versions up to 0.3 are the
Zig library.

## What is not here yet

- **A system scheduler.** Systems are functions you call; nothing reads their
  component access and runs the ones that do not conflict at the same time.
  The parallelism here is inside one query, which is where most of it is.
- **Relations and hierarchies.** A parent is an `entity` in a component, which
  works and is not the same as a library that knows about trees.
- **Change detection.** Nothing records which rows were written this frame.

## Licence

MIT OR Apache-2.0, at your option. See [LICENSE-MIT](LICENSE-MIT) and [LICENSE-APACHE](LICENSE-APACHE).
