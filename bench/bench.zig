// SPDX-License-Identifier: BSD-3-Clause

//! The world, timed: making entities, walking them with a query, moving them
//! between archetypes, and writing the world down and reading it back.
//!
//!   zig build bench                              timings, printed
//!   zig build bench -- --out ecs.json            and written as fluxion-bench-v1
//!   zig build bench -- --only query --rounds 5   some of them, fewer times
//!
//! Every world is filled from a fixed seed, so every run and every machine
//! does the same work. Each round repeats its operation until it has taken at
//! least 30 ms; the figure reported is per operation, the median and the 95th
//! percentile of the rounds.

const std = @import("std");
const builtin = @import("builtin");
const ecs = @import("fluxion_ecs");

const Allocator = std.mem.Allocator;
const Io = std.Io;

const Position = struct { x: f32, y: f32 };
const Velocity = struct { x: f32, y: f32 };
const Health = struct { points: u16, regenerating: bool = false };
const Escorting = struct { leader: ecs.Entity };
const Mass = struct { kilograms: f32 };
const Colour = struct { rgba: u32 };
const Team = struct { index: u8 };

/// A component that tells archetypes apart and nothing else: tag `n` on an
/// entity or not, for every `n`, is a different archetype.
fn Tag(comptime n: u8) type {
    return struct { mark: u8 = n };
}

const max_tags = 12;
const entity_count = 100_000;
const seed = 0x5eed_ec5;

pub fn main(init: std.process.Init) !void {
    const gpa = init.gpa;
    const io = init.io;
    const arena = init.arena.allocator();
    const args = try init.minimal.args.toSlice(arena);

    var options: Options = .{};
    var out_path: ?[]const u8 = null;
    var i: usize = 1;
    while (i < args.len) : (i += 1) {
        const a = args[i];
        const value = if (i + 1 < args.len) args[i + 1] else "";
        if (std.mem.eql(u8, a, "--out")) {
            out_path = value;
            i += 1;
        } else if (std.mem.eql(u8, a, "--only")) {
            options.only = value;
            i += 1;
        } else if (std.mem.eql(u8, a, "--rounds")) {
            options.rounds = std.math.clamp(try std.fmt.parseInt(usize, value, 10), 1, max_rounds);
            i += 1;
        } else if (std.mem.eql(u8, a, "--quick")) {
            options.rounds = 5;
        } else {
            std.debug.print("unknown argument: {s}\n", .{a});
            return error.BadArgument;
        }
    }

    var stdout_buffer: [4096]u8 = undefined;
    var stdout: Io.File.Writer = .init(.stdout(), io, &stdout_buffer);
    const out = &stdout.interface;
    defer out.flush() catch {};

    var report: Report = .{ .gpa = arena, .out = out, .options = options };
    try out.print("{s:<34}{s:>12}{s:>12}{s:>8}  {s}\n", .{ "case", "median", "p95", "spread", "per entity" });

    // ------------------------------------------------------------- spawning
    if (report.wants("spawn-100k-2comp")) {
        const t = try timeWithSetup(io, options.rounds, SpawnCase{ .gpa = gpa, .shape = .two }, SpawnCase.setup, SpawnCase.run, SpawnCase.teardown);
        try report.add("spawn-100k-2comp", t, 0, try perEntity(arena, t, entity_count));
    }
    if (report.wants("spawn-100k-5comp")) {
        const t = try timeWithSetup(io, options.rounds, SpawnCase{ .gpa = gpa, .shape = .five }, SpawnCase.setup, SpawnCase.run, SpawnCase.teardown);
        try report.add("spawn-100k-5comp", t, 0, try perEntity(arena, t, entity_count));
    }
    if (report.wants("spawn-100k-3shapes")) {
        const t = try timeWithSetup(io, options.rounds, SpawnCase{ .gpa = gpa, .shape = .three_shapes }, SpawnCase.setup, SpawnCase.run, SpawnCase.teardown);
        try report.add("spawn-100k-3shapes", t, 0, try perEntity(arena, t, entity_count));
    }
    if (report.wants("despawn-100k")) {
        const t = try timeWithSetup(io, options.rounds, DespawnCase{ .gpa = gpa }, DespawnCase.setup, DespawnCase.run, DespawnCase.teardown);
        try report.add("despawn-100k", t, 0, try perEntity(arena, t, entity_count));
    }

    // ------------------------------------------------------------- queries
    // The same hundred thousand entities with a position and a velocity,
    // spread over more and more archetypes by tags the query does not ask for.
    for ([_]u8{ 0, 2, 4, 6, 8, 10, 12 }) |tags| {
        const archetypes = @as(usize, 1) << @intCast(tags);
        const name = try std.fmt.allocPrint(arena, "query-iter-100k-arch{d}", .{archetypes});
        if (!report.wants(name)) continue;
        var world: ecs.World = .init(gpa);
        defer world.deinit();
        try fillTagged(&world, tags);
        const t = try timeRepeated(io, options.rounds, &world, iterateMovement);
        try report.add(name, t, 0, try std.fmt.allocPrint(arena, "\"entities\": {d}, \"archetypes\": {d}, \"ns_per_entity\": {d:.3}", .{
            entity_count, archetypes, nsPer(t, entity_count),
        }));
    }

    // `each`, on a scheduler: the demo's world, the demo's system.
    {
        const cores = std.Thread.getCpuCount() catch 1;
        const worker_counts = [_]usize{ 0, 1, 3, @max(cores, 1) - 1 };
        var last: usize = std.math.maxInt(usize);
        for (worker_counts) |workers| {
            if (workers == last) continue;
            last = workers;
            const name = try std.fmt.allocPrint(arena, "query-each-100k-w{d}", .{workers});
            if (!report.wants(name)) continue;
            var world: ecs.World = .init(gpa);
            defer world.deinit();
            try fillThreeShapes(&world);
            var jobs: ecs.Jobs = try .init(gpa, .{ .io = if (workers == 0) null else io, .workers = .{ .count = @intCast(workers) } });
            defer jobs.deinit();
            var ctx: EachCase = .{ .world = &world, .jobs = &jobs };
            const t = try timeRepeated(io, options.rounds, &ctx, EachCase.run);
            try report.add(name, t, 0, try std.fmt.allocPrint(arena, "\"entities\": {d}, \"workers\": {d}, \"ns_per_entity\": {d:.3}", .{
                entity_count, jobs.workerCount(), nsPer(t, entity_count),
            }));
        }
    }

    // ------------------------------------------------------------- changes
    // Every entity gains a component and loses it again: two moves each.
    if (report.wants("add-remove-100k")) {
        var world: ecs.World = .init(gpa);
        defer world.deinit();
        const entities = try fillTwo(&world, arena);
        var ctx: AddRemoveCase = .{ .world = &world, .entities = entities };
        const t = try timeRepeated(io, options.rounds, &ctx, AddRemoveCase.run);
        try report.add("add-remove-100k", t, 0, try std.fmt.allocPrint(arena, "\"entities\": {d}, \"changes\": {d}, \"ns_per_change\": {d:.2}", .{
            entity_count, 2 * entity_count, nsPer(t, 2 * entity_count),
        }));
    }
    // The same, from a wide archetype: more columns to copy each move.
    if (report.wants("add-remove-100k-wide")) {
        var world: ecs.World = .init(gpa);
        defer world.deinit();
        const entities = try fillFive(&world, arena);
        var ctx: AddRemoveCase = .{ .world = &world, .entities = entities };
        const t = try timeRepeated(io, options.rounds, &ctx, AddRemoveCase.run);
        try report.add("add-remove-100k-wide", t, 0, try std.fmt.allocPrint(arena, "\"entities\": {d}, \"changes\": {d}, \"ns_per_change\": {d:.2}", .{
            entity_count, 2 * entity_count, nsPer(t, 2 * entity_count),
        }));
    }
    // Switching a component off and on: a move under its twin and back.
    if (report.wants("disable-enable-100k")) {
        var world: ecs.World = .init(gpa);
        defer world.deinit();
        const entities = try fillTwo(&world, arena);
        var ctx: AddRemoveCase = .{ .world = &world, .entities = entities };
        const t = try timeRepeated(io, options.rounds, &ctx, AddRemoveCase.toggle);
        try report.add("disable-enable-100k", t, 0, try std.fmt.allocPrint(arena, "\"entities\": {d}, \"changes\": {d}, \"ns_per_change\": {d:.2}", .{
            entity_count, 2 * entity_count, nsPer(t, 2 * entity_count),
        }));
    }

    // ------------------------------------------------------------- saving
    {
        var world: ecs.World = .init(gpa);
        defer world.deinit();
        try fillThreeShapes(&world);
        const saved = try ecs.save.encodeAlloc(gpa, &world);
        defer gpa.free(saved);

        if (report.wants("save-encode-100k")) {
            var ctx: SaveCase = .{ .gpa = gpa, .world = &world, .bytes = saved };
            const t = try timeRepeated(io, options.rounds, &ctx, SaveCase.encode);
            try report.add("save-encode-100k", t, saved.len, try std.fmt.allocPrint(arena, "\"entities\": {d}, \"ns_per_entity\": {d:.2}, \"mb_s\": {d:.1}", .{
                entity_count + leader_count, nsPer(t, entity_count + leader_count), mbPerSecond(t, saved.len),
            }));
        }
        if (report.wants("save-decode-100k")) {
            const ctx: SaveCase = .{ .gpa = gpa, .world = &world, .bytes = saved };
            const t = try timeWithSetup(io, options.rounds, ctx, SaveCase.setupDecode, SaveCase.decode, SaveCase.teardownDecode);
            try report.add("save-decode-100k", t, saved.len, try std.fmt.allocPrint(arena, "\"entities\": {d}, \"ns_per_entity\": {d:.2}, \"mb_s\": {d:.1}", .{
                entity_count + leader_count, nsPer(t, entity_count + leader_count), mbPerSecond(t, saved.len),
            }));
        }
    }

    if (out_path) |path| try report.write(io, path, "ecs");
}

// -------------------------------------------------------------------------
// Worlds
// -------------------------------------------------------------------------

fn randomMotion(random: std.Random) struct { Position, Velocity } {
    return .{
        .{ .x = random.float(f32) * 1000, .y = random.float(f32) * 1000 },
        .{ .x = random.float(f32) * 2 - 1, .y = random.float(f32) * 2 - 1 },
    };
}

/// Position and velocity, and tag `t` on the entities whose index has bit
/// `t` set: `2^tags` archetypes, the same number of entities in each.
fn fillTagged(world: *ecs.World, tags: u8) !void {
    var prng: std.Random.DefaultPrng = .init(seed);
    const random = prng.random();
    const archetypes = @as(usize, 1) << @intCast(tags);
    for (0..entity_count) |k| {
        const p, const v = randomMotion(random);
        const e = try world.spawnWith(.{ p, v });
        const bits = k % archetypes;
        inline for (0..max_tags) |t| {
            if (t < tags and bits & (@as(usize, 1) << t) != 0) try world.add(e, Tag(t){});
        }
    }
}

const leader_count = 16;

/// The demo's world: three shapes, a third of them following one of
/// sixteen leaders.
fn fillThreeShapes(world: *ecs.World) !void {
    var prng: std.Random.DefaultPrng = .init(seed);
    const random = prng.random();
    var leaders: [leader_count]ecs.Entity = undefined;
    for (&leaders) |*leader| {
        const p, const v = randomMotion(random);
        leader.* = try world.spawnWith(.{ p, v, Health{ .points = 1000 } });
    }
    for (0..entity_count) |k| {
        const p, const v = randomMotion(random);
        switch (k % 3) {
            0 => _ = try world.spawnWith(.{ p, v }),
            1 => _ = try world.spawnWith(.{ p, v, Health{ .points = 100 } }),
            else => _ = try world.spawnWith(.{ p, v, Escorting{ .leader = leaders[k % leaders.len] } }),
        }
    }
}

fn fillTwo(world: *ecs.World, arena: Allocator) ![]ecs.Entity {
    var prng: std.Random.DefaultPrng = .init(seed);
    const random = prng.random();
    const entities = try arena.alloc(ecs.Entity, entity_count);
    for (entities) |*e| {
        const p, const v = randomMotion(random);
        e.* = try world.spawnWith(.{ p, v });
    }
    return entities;
}

fn fillFive(world: *ecs.World, arena: Allocator) ![]ecs.Entity {
    var prng: std.Random.DefaultPrng = .init(seed);
    const random = prng.random();
    const entities = try arena.alloc(ecs.Entity, entity_count);
    for (entities, 0..) |*e, k| {
        const p, const v = randomMotion(random);
        e.* = try world.spawnWith(.{ p, v, Mass{ .kilograms = random.float(f32) }, Colour{ .rgba = random.int(u32) }, Team{ .index = @intCast(k % 4) } });
    }
    return entities;
}

// -------------------------------------------------------------------------
// Operations
// -------------------------------------------------------------------------

const SpawnCase = struct {
    gpa: Allocator,
    shape: enum { two, five, three_shapes },
    world: ecs.World = undefined,

    fn setup(self: *SpawnCase) !void {
        self.world = .init(self.gpa);
    }

    fn run(self: *SpawnCase) !void {
        var prng: std.Random.DefaultPrng = .init(seed);
        const random = prng.random();
        switch (self.shape) {
            .two => for (0..entity_count) |_| {
                const p, const v = randomMotion(random);
                _ = try self.world.spawnWith(.{ p, v });
            },
            .five => for (0..entity_count) |k| {
                const p, const v = randomMotion(random);
                _ = try self.world.spawnWith(.{ p, v, Mass{ .kilograms = 1 }, Colour{ .rgba = @intCast(k) }, Team{ .index = @intCast(k % 4) } });
            },
            .three_shapes => try fillThreeShapes(&self.world),
        }
        std.mem.doNotOptimizeAway(self.world.count());
    }

    fn teardown(self: *SpawnCase) void {
        self.world.deinit();
    }
};

const DespawnCase = struct {
    gpa: Allocator,
    world: ecs.World = undefined,
    entities: []ecs.Entity = &.{},

    fn setup(self: *DespawnCase) !void {
        self.world = .init(self.gpa);
        self.entities = try self.gpa.alloc(ecs.Entity, entity_count);
        var prng: std.Random.DefaultPrng = .init(seed);
        const random = prng.random();
        for (self.entities) |*e| {
            const p, const v = randomMotion(random);
            e.* = try self.world.spawnWith(.{ p, v });
        }
        // Despawned in a shuffled order, so rows go from the middle of the
        // table, as they do in a game.
        random.shuffle(ecs.Entity, self.entities);
    }

    fn run(self: *DespawnCase) !void {
        for (self.entities) |e| self.world.despawn(e);
        std.mem.doNotOptimizeAway(self.world.count());
    }

    fn teardown(self: *DespawnCase) void {
        self.gpa.free(self.entities);
        self.world.deinit();
    }
};

const Movement = ecs.Query(.{ Position, Velocity });

/// One pass of the movement system over everything, on this thread.
fn iterateMovement(world: *ecs.World) !void {
    const delta: f32 = 1.0 / 60.0;
    var it = try Movement.over(world);
    while (it.next()) |chunk| {
        const at = chunk.slice(Position);
        const speed = chunk.slice(Velocity);
        for (at, speed) |*p, v| {
            p.x += v.x * delta;
            p.y += v.y * delta;
        }
        std.mem.doNotOptimizeAway(at.ptr);
    }
}

fn moveChunk(delta: f32, chunk: Movement.Chunk) void {
    const at = chunk.slice(Position);
    const speed = chunk.slice(Velocity);
    for (at, speed) |*p, v| {
        p.x += v.x * delta;
        p.y += v.y * delta;
    }
    std.mem.doNotOptimizeAway(at.ptr);
}

const EachCase = struct {
    world: *ecs.World,
    jobs: *ecs.Jobs,

    fn run(self: *EachCase) !void {
        try Movement.each(self.world, self.jobs, @as(f32, 1.0 / 60.0), moveChunk, .{});
    }
};

const AddRemoveCase = struct {
    world: *ecs.World,
    entities: []const ecs.Entity,

    fn run(self: *AddRemoveCase) !void {
        for (self.entities) |e| try self.world.add(e, Health{ .points = 10 });
        for (self.entities) |e| try self.world.remove(e, Health);
        std.mem.doNotOptimizeAway(self.world.count());
    }

    fn toggle(self: *AddRemoveCase) !void {
        for (self.entities) |e| try self.world.setEnabled(e, Velocity, false);
        for (self.entities) |e| try self.world.setEnabled(e, Velocity, true);
        std.mem.doNotOptimizeAway(self.world.count());
    }
};

const SaveCase = struct {
    gpa: Allocator,
    world: *ecs.World,
    bytes: []const u8,
    loaded: ecs.World = undefined,

    fn encode(self: *SaveCase) !void {
        const bytes = try ecs.save.encodeAlloc(self.gpa, self.world);
        std.mem.doNotOptimizeAway(bytes.ptr);
        self.gpa.free(bytes);
    }

    fn setupDecode(self: *SaveCase) !void {
        self.loaded = .init(self.gpa);
    }

    fn decode(self: *SaveCase) !void {
        try ecs.save.decode(&self.loaded, self.bytes, .{ Position, Velocity, Health, Escorting });
        std.mem.doNotOptimizeAway(self.loaded.count());
    }

    fn teardownDecode(self: *SaveCase) void {
        self.loaded.deinit();
    }
};

// -------------------------------------------------------------------------
// Timing and the report
// -------------------------------------------------------------------------

const max_rounds = 32;
const round_ns = 30 * std.time.ns_per_ms;

const Options = struct {
    rounds: usize = 9,
    only: ?[]const u8 = null,
};

const Timing = struct {
    ns_median: u64,
    ns_p95: u64,
    iters: u64,
};

fn nanosSince(io: Io, start: Io.Timestamp) u64 {
    const elapsed = start.durationTo(Io.Timestamp.now(io, .awake));
    return @intCast(elapsed.nanoseconds);
}

/// `op` run back to back: enough times a round to take 30 ms, once first
/// to warm up and to find how many that is.
fn timeRepeated(io: Io, rounds: usize, ctx: anytype, comptime op: anytype) !Timing {
    const start = Io.Timestamp.now(io, .awake);
    try op(ctx);
    const once = @max(nanosSince(io, start), 1);
    const reps: u64 = @max(1, round_ns / once);

    var samples: [max_rounds]u64 = undefined;
    for (samples[0..rounds]) |*sample| {
        const t = Io.Timestamp.now(io, .awake);
        for (0..reps) |_| try op(ctx);
        sample.* = nanosSince(io, t) / reps;
    }
    return summarise(samples[0..rounds], reps * rounds);
}

/// `op` timed alone, with `setup` before and `teardown` after each one left
/// out of the clock: for an operation that uses up what it works on.
fn timeWithSetup(
    io: Io,
    rounds: usize,
    initial: anytype,
    comptime setup: anytype,
    comptime op: anytype,
    comptime teardown: anytype,
) !Timing {
    var ctx = initial;
    const once = blk: {
        try setup(&ctx);
        defer teardown(&ctx);
        const t = Io.Timestamp.now(io, .awake);
        try op(&ctx);
        break :blk @max(nanosSince(io, t), 1);
    };
    const reps: u64 = @max(1, round_ns / once);

    var samples: [max_rounds]u64 = undefined;
    for (samples[0..rounds]) |*sample| {
        var total: u64 = 0;
        for (0..reps) |_| {
            try setup(&ctx);
            defer teardown(&ctx);
            const t = Io.Timestamp.now(io, .awake);
            try op(&ctx);
            total += nanosSince(io, t);
        }
        sample.* = total / reps;
    }
    return summarise(samples[0..rounds], reps * rounds);
}

fn summarise(samples: []u64, iters: u64) Timing {
    std.mem.sort(u64, samples, {}, std.sort.asc(u64));
    const p95_index = @min(samples.len - 1, (samples.len * 95 + 99) / 100 - 1);
    return .{ .ns_median = samples[samples.len / 2], .ns_p95 = samples[p95_index], .iters = iters };
}

fn nsPer(t: Timing, n: u64) f64 {
    return @as(f64, @floatFromInt(t.ns_median)) / @as(f64, @floatFromInt(n));
}

fn mbPerSecond(t: Timing, bytes: u64) f64 {
    return @as(f64, @floatFromInt(bytes)) / (@as(f64, @floatFromInt(@max(t.ns_median, 1))) / 1e9) / 1e6;
}

fn perEntity(arena: Allocator, t: Timing, n: u64) ![]const u8 {
    const per_second = @as(f64, @floatFromInt(n)) / (@as(f64, @floatFromInt(@max(t.ns_median, 1))) / 1e9);
    return std.fmt.allocPrint(arena, "\"entities\": {d}, \"ns_per_entity\": {d:.2}, \"entities_per_s\": {d:.0}", .{ n, nsPer(t, n), per_second });
}

const Result = struct {
    name: []const u8,
    timing: Timing,
    bytes: u64,
    /// JSON members for `extra`, past `spread_pct`.
    extra: []const u8,
};

const Report = struct {
    gpa: Allocator,
    out: *Io.Writer,
    options: Options,
    results: std.ArrayList(Result) = .empty,

    fn wants(self: *const Report, name: []const u8) bool {
        const o = self.options.only orelse return true;
        return std.mem.indexOf(u8, name, o) != null;
    }

    fn add(self: *Report, name: []const u8, timing: Timing, bytes: u64, extra: []const u8) !void {
        try self.results.append(self.gpa, .{ .name = name, .timing = timing, .bytes = bytes, .extra = extra });
        try self.out.print("{s:<34}{d:>9.3} ms{d:>9.3} ms{d:>7.1}%  {s}\n", .{
            name,
            @as(f64, @floatFromInt(timing.ns_median)) / 1e6,
            @as(f64, @floatFromInt(timing.ns_p95)) / 1e6,
            spreadPct(timing),
            extra,
        });
        try self.out.flush();
    }

    fn write(self: *const Report, io: Io, path: []const u8, lib: []const u8) !void {
        var j: Io.Writer.Allocating = .init(self.gpa);
        defer j.deinit();
        const w = &j.writer;
        try w.print("{{\"schema\": \"fluxion-bench-v1\", \"lib\": \"{s}\", \"machine\": {{\"cpu\": \"{s}\", \"arch\": \"{s}\", \"threads\": {d}}}, \"optimize\": \"{s}\", \"rounds\": {d},\n \"results\": [\n", .{
            lib, builtin.cpu.model.name, @tagName(builtin.cpu.arch), std.Thread.getCpuCount() catch 1, @tagName(builtin.mode), self.options.rounds,
        });
        for (self.results.items, 0..) |r, k| {
            try w.print("  {{\"lib\": \"{s}\", \"case\": \"{s}\", \"better\": \"lower\", \"ns_median\": {d}, \"ns_p95\": {d}, \"bytes\": {d}, \"iters\": {d}, \"extra\": {{\"spread_pct\": {d:.2}{s}{s}}}}}{s}\n", .{
                lib,                 r.name,                             r.timing.ns_median, r.timing.ns_p95,                                 r.bytes, r.timing.iters,
                spreadPct(r.timing), if (r.extra.len != 0) ", " else "", r.extra,            if (k + 1 < self.results.items.len) "," else "",
            });
        }
        try w.writeAll(" ]}\n");
        try Io.Dir.cwd().writeFile(io, .{ .sub_path = path, .data = j.written() });
        try self.out.print("wrote {s}\n", .{path});
    }
};

fn spreadPct(t: Timing) f64 {
    const median: f64 = @floatFromInt(@max(t.ns_median, 1));
    return 100 * (@as(f64, @floatFromInt(t.ns_p95)) - median) / median;
}
