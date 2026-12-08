# Fluxion ECS

The world, and everything in it: a C core with a C3 module and a C# layer
over it. On every core the machine has, or on none at all, which is the
browser.

## Use

```c
fx_ecs_world *world;
fx_ecs_world_create(&world);

fx_ecs_component position, velocity;
fx_ecs_register(world, &(fx_ecs_component_desc){"Position", "struct{x:f32,y:f32}", sizeof(Position)}, &position);
fx_ecs_register(world, &(fx_ecs_component_desc){"Velocity", "struct{x:f32,y:f32}", sizeof(Velocity)}, &velocity);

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

The C3 module (`import fluxion::ecs;`) is the same calls as methods on
`ecs::World`, with `world.component(Position, "Position", "struct{x:f32,y:f32}")`
checking the struct against its schema and `chunk.column(Position, 0)` a slice.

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

A component type is a name and a schema in
[Fluxion Data](https://github.com/kisstp2006/fluxion-data)'s grammar, with one
more type, `entity`:

```
type = "bool" | ("u"|"i") bits | "f16" | "f32" | "f64" | "entity"
     | "enum(u" bits "){" name ("," name)* "}"
     | "[" count "]" type | "struct{" [name ":" type ("," name ":" type)*] "}"
```

laid out as C lays out the matching struct. From that one string come the
bytes a save writes, the layout C, C3 and C# agree on, and where the entities
inside a component are, to be rewritten when a world is loaded. The size and
alignment given with it are checked against the schema's, which is what
catches a struct and its description that have drifted apart.

No pointers, slices, optionals or unions: a row is moved by copying it, a
removal is a swap with the last row, a column is handed to a job as an array,
and a world is written to a file that opens on another machine. Every one of
those stops being true the moment a component holds a pointer.

The C# layer writes the schema itself, from the struct's fields in order
(`[Component(Name = ..., Schema = ...)]` says otherwise); a struct with no
fields is a tag, in no bytes. A struct marked `[Component]` has its name and
schema written at compile time by `Fluxion.Ecs.Generators`, so it needs no
reflection and works compiled ahead of time (NativeAOT), where a component must
be marked. `SnakeCaseFields = true` names `AngularVelocity` as
`angular_velocity`, for saves other languages wrote.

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
components        how many, then each one's name and schema fingerprint
shapes            every table holding something: its components, and which
                  entity is in which row
values            every table's columns, through Fluxion Data's rules
```

**The same world is the same bytes as the Zig library's.** The tests build the
world a Zig program saved (`Data/UnitTests/World/zig_world.fxwd`) - from C,
and from C# with its schemas made from the struct fields - and compare the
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

## Layout

| Folder | What is in it |
| --- | --- |
| `Code/Core/World/` | The C header (`fluxion_ecs.h`), the C3 module (`C3/`), the C# layer (`Managed/Fluxion.Ecs/`) and its schema generator (`Managed/Fluxion.Ecs.Generators/`). |
| `Code/Core/World/Implementation/` | The core: schemas, the world and its tables, entities, queries, saving. |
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

Boost Software License 1.0. See [LICENSE](LICENSE).
