// SPDX-License-Identifier: BSD-3-Clause

//! The world: every entity, and everything they are made of.
//!
//! ```zig
//! var world: World = .init(gpa);
//! defer world.deinit();
//!
//! const ship = try world.spawn();
//! try world.add(ship, Position{ .x = 0, .y = 0 });
//! try world.add(ship, Velocity{ .x = 1, .y = 0 });
//!
//! if (world.get(ship, Position)) |at| at.x += 1;
//! ```
//!
//! **Entities are grouped by what they are made of.** Every entity with
//! exactly the same set of components lives in the same archetype, in the same
//! table, in rows that line up - which is what lets a query hand out plain
//! slices and lets a loop over ten thousand of them touch memory in a straight
//! line.
//!
//! **Adding a component moves the entity.** Its row is copied into the
//! archetype that has the larger set and taken out of the one it was in. That
//! is a handful of `memcpy`s, and it is the price of the layout above. An
//! entity whose shape never changes never pays it.
//!
//! **Nothing here is thread-safe, and that is the point.** A world is changed
//! from one thread; the work that runs on many is the reading and writing of
//! component values inside a query, where each chunk of rows belongs to
//! exactly one job. Spawning from inside a parallel loop would have to lock,
//! and locking is what an ECS is for avoiding. See `query`.
//!
//! **Switching off is moving too.** An entity switched off has an `Inactive`
//! on it, so it is in another archetype, and a query passes over every
//! archetype with one: no loop asks each row whether it is on. A component
//! switched off is held under its disabled twin - an id of its own, the same
//! bytes - so a query for it, `get` and `has` find nothing, and switched on
//! again it is the value it was. See `setEnabled`.

const std = @import("std");
const fx_meta = @import("fx_meta.zig");
const Allocator = std.mem.Allocator;

const mem = @import("fluxion_mem");

const Archetype = @import("Archetype.zig");
const component = @import("component.zig");
const entity_module = @import("entity.zig");

const World = @This();

pub const Entity = entity_module.Entity;
pub const Record = entity_module.Record;

gpa: Allocator,
entities: entity_module.Table = .empty,
/// One per component type, indexed by `component.Id`.
infos: std.ArrayList(component.Info) = .empty,
/// The id a component type was given, by the address that identifies it.
ids: std.AutoHashMapUnmanaged(component.Key, component.Id) = .empty,
/// Every set of components any entity has had. Index zero is the empty set,
/// where a freshly spawned entity lives.
archetypes: std.ArrayList(Archetype) = .empty,
/// Which archetype holds a given set.
by_signature: std.HashMapUnmanaged(
    []const component.Id,
    u32,
    SignatureContext,
    std.hash_map.default_max_load_percentage,
) = .empty,
/// For each component id, the other of its pair: a component's disabled
/// twin, a twin's component - null where it has none yet. Kept in step with
/// `infos`.
pairs: std.ArrayList(Pair) = .empty,
/// The twins' names, which are made at run time and so are the world's own.
twin_names: std.ArrayList([]u8) = .empty,
/// Counts every change to which entities there are and what each is made
/// of: a spawn, a despawn, a component added or taken off. Something kept
/// beside the world - an index into it - is out of date once this has moved
/// since it was built. Writing a component's value does not move it.
structure: u64 = 0,

/// What a component id is to the other of its pair. See `pairs`.
pub const Pair = struct {
    other: ?component.Id = null,
    /// Whether this one is the twin: the component switched off.
    disabled: bool = false,
};

/// Put on an entity switched off: every query passes over it, while its
/// components stay on it and `get` reads them as ever. Add it with `add`,
/// take it off with `remove`, as any component.
pub const Inactive = struct {
    /// Whether it was switched off itself, rather than for being part of
    /// something switched off - a branch of a tree, a group. What the
    /// caller that switches groups off keeps; nothing here reads it.
    itself: bool = true,
};

/// What a disabled twin's name starts with: the rest is its component's.
pub const disabled_prefix = "disabled:";

pub const Error = error{
    /// More component types than one world may know. See
    /// `component.max_components`.
    TooManyComponents,
} || Allocator.Error;

/// A world with nothing in it. `deinit` gives everything back.
pub fn init(gpa: Allocator) World {
    return .{ .gpa = gpa };
}

pub fn deinit(self: *World) void {
    for (self.archetypes.items) |*archetype| archetype.deinit(self.gpa);
    self.archetypes.deinit(self.gpa);
    self.by_signature.deinit(self.gpa);
    self.infos.deinit(self.gpa);
    self.pairs.deinit(self.gpa);
    for (self.twin_names.items) |name| self.gpa.free(name);
    self.twin_names.deinit(self.gpa);
    self.ids.deinit(self.gpa);
    self.entities.deinit(self.gpa);
    self.* = undefined;
}

// -------------------------------------------------------------------------
// Components
// -------------------------------------------------------------------------

/// The id this world knows `T` by, giving it one if this is the first time.
///
/// Ids are per world and are handed out in the order the types are first seen,
/// so they mean nothing to another process. `component.Info.name` is what a
/// file is keyed on.
pub fn idOf(self: *World, comptime T: type) Error!component.Id {
    component.check(T);
    const key = component.keyOf(T);

    const slot = try self.ids.getOrPut(self.gpa, key);
    if (slot.found_existing) return slot.value_ptr.*;
    errdefer _ = self.ids.remove(key);

    if (self.infos.items.len >= component.max_components) return error.TooManyComponents;
    const id: component.Id = @fromBackingInt(@intCast(self.infos.items.len));
    try self.pairs.ensureUnusedCapacity(self.gpa, 1);
    try self.infos.append(self.gpa, .of(T));
    self.pairs.appendAssumeCapacity(.{});
    slot.value_ptr.* = id;
    return id;
}

/// The id a component switched off is held under: `id`'s disabled twin,
/// made the first time it is asked for. The twin is `id`'s bytes under
/// another id - same size, same way of being written - named
/// `disabled_prefix` and `id`'s name, so a saved world reads it back
/// switched off.
pub fn disabledIdOf(self: *World, id: component.Id) Error!component.Id {
    const pair = self.pairs.items[id.index()];
    std.debug.assert(!pair.disabled);
    if (pair.other) |twin| return twin;

    if (self.infos.items.len >= component.max_components) return error.TooManyComponents;
    const base = self.infos.items[id.index()];
    const name = try std.mem.concat(self.gpa, u8, &.{ disabled_prefix, base.name });
    errdefer self.gpa.free(name);
    try self.twin_names.ensureUnusedCapacity(self.gpa, 1);
    try self.pairs.ensureUnusedCapacity(self.gpa, 1);
    try self.infos.ensureUnusedCapacity(self.gpa, 1);

    const twin: component.Id = @fromBackingInt(@intCast(self.infos.items.len));
    var info = base;
    info.name = name;
    self.twin_names.appendAssumeCapacity(name);
    self.infos.appendAssumeCapacity(info);
    self.pairs.appendAssumeCapacity(.{ .other = id, .disabled = true });
    self.pairs.items[id.index()].other = twin;
    return twin;
}

/// The component a disabled twin holds switched off; any other id is
/// itself.
pub fn enabledIdOf(self: *const World, id: component.Id) component.Id {
    const pair = self.pairs.items[id.index()];
    return if (pair.disabled) pair.other.? else id;
}

/// Whether `id` is a disabled twin: what an archetype's ids say of a
/// component on it switched off.
pub fn isDisabledId(self: *const World, id: component.Id) bool {
    return self.pairs.items[id.index()].disabled;
}

/// The id `T` already has, or null. For a query that must not change the
/// world just by asking about a component nothing has yet.
pub fn findId(self: *const World, comptime T: type) ?component.Id {
    component.check(T);
    return self.ids.get(component.keyOf(T));
}

/// What this world knows about a component id.
pub fn infoOf(self: *const World, id: component.Id) component.Info {
    return self.infos.items[id.index()];
}

/// How many component types this world has seen.
pub fn componentCount(self: *const World) usize {
    return self.infos.items.len;
}

// -------------------------------------------------------------------------
// Entities
// -------------------------------------------------------------------------

/// A new entity with no components.
pub fn spawn(self: *World) Error!Entity {
    const empty = try self.archetypeOf(&.{});

    // The record has to exist before the row, because the row records the
    // entity - and the row cannot fail once its space is reserved.
    try self.archetypes.items[empty].reserveOne(self.gpa);
    const handle = try self.entities.add(self.gpa, .{ .archetype = empty, .row = 0 });
    const row = self.archetypes.items[empty].appendUndefined(handle);
    self.entities.get(handle).?.row = @intCast(row);
    self.structure +%= 1;
    return handle;
}

/// A new entity with these components, in one step.
///
/// `values` is a tuple of component values: `world.spawnWith(.{ Position{...},
/// Velocity{...} })`. Faster than `spawn` and a chain of `add`, because the
/// entity is put straight into its final archetype rather than moving through
/// one per component.
pub fn spawnWith(self: *World, values: anytype) Error!Entity {
    const Values = @TypeOf(values);
    const fields = fx_meta.structFields(@typeInfo(Values).@"struct");

    var ids: [fields.len]component.Id = undefined;
    inline for (fields, 0..) |field, i| ids[i] = try self.idOf(field.type);

    var sorted = ids;
    std.mem.sort(component.Id, &sorted, {}, component.Signature.lessThan);
    for (1..sorted.len) |i| {
        if (sorted[i - 1] == sorted[i]) @panic("fluxion-ecs: the same component twice in one spawn");
    }

    const at = try self.archetypeOf(&sorted);
    const archetype = &self.archetypes.items[at];
    try archetype.reserveOne(self.gpa);

    const handle = try self.entities.add(self.gpa, .{ .archetype = at, .row = 0 });
    const row = archetype.appendUndefined(handle);
    self.entities.get(handle).?.row = @intCast(row);

    inline for (fields, 0..) |field, i| {
        const value = @field(values, field.name);
        archetype.columnOf(ids[i]).?.set(row, @ptrCast(&value));
    }
    self.structure +%= 1;
    return handle;
}

/// A new entity straight in the archetype for `ids`, with every one of its
/// components left undefined.
///
/// For a loader, which is about to write all of them and would otherwise
/// spawn an entity and move it once per component - through an archetype per
/// prefix of the set, none of which anything wanted. `ids` must be sorted and
/// registered. Every component must be written before anything reads one.
pub fn spawnRaw(self: *World, ids: []const component.Id) Error!Entity {
    const at = try self.archetypeOf(ids);
    const archetype = &self.archetypes.items[at];
    try archetype.reserveOne(self.gpa);

    const handle = try self.entities.add(self.gpa, .{ .archetype = at, .row = 0 });
    const row = archetype.appendUndefined(handle);
    self.entities.get(handle).?.row = @intCast(row);
    self.structure +%= 1;
    return handle;
}

/// The bytes of one component of one entity, to write into. Null when the
/// entity is not alive or has no such component.
pub fn cellOf(self: *World, e: Entity, id: component.Id) ?[*]u8 {
    const record = self.entities.get(e) orelse return null;
    return self.archetypes.items[record.archetype].cell(id, record.row);
}

/// Is this entity still alive? False for a handle whose entity has died, and
/// for `Entity.none`.
pub fn isAlive(self: *const World, e: Entity) bool {
    return self.entities.contains(e);
}

/// How many entities are alive.
pub fn count(self: *const World) usize {
    return self.entities.count();
}

/// Take an entity and everything it is made of out of the world.
///
/// A handle to it reads as dead from here on, and the slot it used is given to
/// the next entity with a stepped generation. Despawning something already
/// gone does nothing.
pub fn despawn(self: *World, e: Entity) void {
    const record = (self.entities.get(e) orelse return).*;
    self.removeRow(record);
    _ = self.entities.remove(e);
    self.structure +%= 1;
}

/// Take a row out of its archetype and fix up whoever was moved into it.
fn removeRow(self: *World, record: Record) void {
    const archetype = &self.archetypes.items[record.archetype];
    const removed = archetype.remove(record.row);
    if (removed.moved) |moved| {
        // The last row is now where the removed one was.
        self.entities.get(moved).?.row = record.row;
    }
}

// -------------------------------------------------------------------------
// Components on entities
// -------------------------------------------------------------------------

/// Put `value` on `e`, moving it to the archetype that has this component too.
///
/// An entity that already has this component has it overwritten and does not
/// move. `error.NoSuchEntity` when it is not alive.
pub fn add(self: *World, e: Entity, value: anytype) (Error || error{NoSuchEntity})!void {
    const T = @TypeOf(value);
    const id = try self.idOf(T);

    const record = (self.entities.get(e) orelse return error.NoSuchEntity).*;
    // One it has switched off is written switched off.
    if (self.cellEvenDisabled(record, id)) |cell| {
        @memcpy(cell[0..@sizeOf(T)], std.mem.asBytes(&value));
        return;
    }

    const moved = try self.moveTo(e, record, .{ .add = id });
    self.archetypes.items[moved.archetype].columnOf(id).?.set(moved.row, @ptrCast(&value));
}

/// Take a component off `e`, switched on or off. Doing so when it has none
/// does nothing.
pub fn remove(self: *World, e: Entity, comptime T: type) Error!void {
    const id = self.findId(T) orelse return;
    return self.removeId(e, id);
}

/// `remove`, for a component known by its id.
pub fn removeId(self: *World, e: Entity, id: component.Id) Error!void {
    const record = (self.entities.get(e) orelse return).*;
    const signature = self.archetypes.items[record.archetype].signature();
    if (signature.contains(id)) {
        _ = try self.moveTo(e, record, .{ .remove = id });
    } else if (self.pairs.items[id.index()].other) |twin| {
        if (signature.contains(twin)) _ = try self.moveTo(e, record, .{ .remove = twin });
    }
}

/// Switch `e`'s `T` on or off. Off, it is held under its disabled twin:
/// `get`, `has` and every query pass over it as if it were not there, and
/// on again it is the value it was. `getEvenDisabled` reads it either way.
/// Doing so to one it has not got, or one already so, does nothing.
pub fn setEnabled(self: *World, e: Entity, comptime T: type, on: bool) Error!void {
    return self.setEnabledId(e, try self.idOf(T), on);
}

/// `setEnabled`, for a component known by its id.
pub fn setEnabledId(self: *World, e: Entity, id: component.Id, on: bool) Error!void {
    std.debug.assert(!self.isDisabledId(id));
    const record = (self.entities.get(e) orelse return).*;
    const signature = self.archetypes.items[record.archetype].signature();
    if (on) {
        const twin = self.pairs.items[id.index()].other orelse return;
        if (!signature.contains(twin)) return;
        _ = try self.moveTo(e, record, .{ .remove = twin, .add = id, .carry = true });
    } else {
        if (!signature.contains(id)) return;
        const twin = try self.disabledIdOf(id);
        _ = try self.moveTo(e, record, .{ .remove = id, .add = twin, .carry = true });
    }
}

/// Whether `e` has a `T` switched off. False for one it has on, and for
/// one it has not got.
pub fn isDisabled(self: *const World, e: Entity, comptime T: type) bool {
    const id = self.findId(T) orelse return false;
    return self.isDisabledOn(e, id);
}

/// `isDisabled`, for a component known by its id.
pub fn isDisabledOn(self: *const World, e: Entity, id: component.Id) bool {
    const twin = self.pairs.items[id.index()].other orelse return false;
    const record = self.entities.getConst(e) orelse return false;
    return self.archetypes.items[record.archetype].signature().contains(twin);
}

/// `e`'s `T`, switched on or off: what an editor shows and a script reads
/// of one switched off. Null when it has none.
pub fn getEvenDisabled(self: *World, e: Entity, comptime T: type) ?*T {
    const id = self.findId(T) orelse return null;
    const cell = self.cellOfEvenDisabled(e, id) orelse return null;
    return @ptrCast(@alignCast(cell));
}

/// `cellOf`, finding the component switched off too.
pub fn cellOfEvenDisabled(self: *World, e: Entity, id: component.Id) ?[*]u8 {
    const record = (self.entities.get(e) orelse return null).*;
    return self.cellEvenDisabled(record, id);
}

fn cellEvenDisabled(self: *World, record: Record, id: component.Id) ?[*]u8 {
    const archetype = &self.archetypes.items[record.archetype];
    if (archetype.cell(id, record.row)) |cell| return cell;
    const twin = self.pairs.items[id.index()].other orelse return null;
    return archetype.cell(twin, record.row);
}

/// Whether `e` is switched on: alive, and without an `Inactive`.
pub fn isActive(self: *const World, e: Entity) bool {
    return self.isAlive(e) and !self.has(e, Inactive);
}

/// `get`, for an entity switched on only: what a query would hand out of
/// it. What a system that keeps something of its own per entity - a body,
/// a sound playing - asks to know it is still to keep it.
pub fn getActive(self: *World, e: Entity, comptime T: type) ?*T {
    if (self.has(e, Inactive)) return null;
    return self.get(e, T);
}

/// Does `e` have one of these?
pub fn has(self: *const World, e: Entity, comptime T: type) bool {
    const id = self.findId(T) orelse return false;
    const record = self.entities.getConst(e) orelse return false;
    return self.archetypes.items[record.archetype].signature().contains(id);
}

/// Does `e` have the component of this id, switched on?
pub fn hasId(self: *const World, e: Entity, id: component.Id) bool {
    const record = self.entities.getConst(e) orelse return false;
    return self.archetypes.items[record.archetype].signature().contains(id);
}

/// The component on `e`, to read or to write, or null when it has none.
///
/// The pointer is into the archetype's column, so it is good until the next
/// thing that moves rows: an `add`, a `remove`, a `despawn`, or a `spawn` that
/// grows the same archetype. Take the value out rather than holding the
/// pointer across one of those.
pub fn get(self: *World, e: Entity, comptime T: type) ?*T {
    const id = self.findId(T) orelse return null;
    const record = self.entities.get(e) orelse return null;
    const cell = self.archetypes.items[record.archetype].cell(id, record.row) orelse return null;
    return @ptrCast(@alignCast(cell));
}

/// `get`, for a caller that only reads.
pub fn getConst(self: *const World, e: Entity, comptime T: type) ?*const T {
    const id = self.findId(T) orelse return null;
    const record = self.entities.getConst(e) orelse return null;
    const archetype = &self.archetypes.items[record.archetype];
    const column = archetype.columnOfConst(id) orelse return null;
    const bytes = column.bytes.ptr + record.row * column.stride;
    return @ptrCast(@alignCast(bytes));
}

/// How a move changes an entity's set.
const Change = struct {
    add: ?component.Id = null,
    remove: ?component.Id = null,
    /// The removed one's bytes are the added one's: a component switched
    /// on or off.
    carry: bool = false,
};

/// Move `e` to the archetype that is its current one with `change` made,
/// carrying every component both archetypes have.
fn moveTo(self: *World, e: Entity, record: Record, change: Change) Error!Record {
    const source_ids = self.archetypes.items[record.archetype].ids;

    // The target's set, on the stack: an entity cannot have more components
    // than the world knows about, and that is bounded.
    var buffer: [component.max_components]component.Id = undefined;
    var length: usize = 0;
    for (source_ids) |existing| {
        if (change.remove != null and existing == change.remove.?) continue;
        buffer[length] = existing;
        length += 1;
    }
    if (change.add) |id| {
        buffer[length] = id;
        length += 1;
        std.mem.sort(component.Id, buffer[0..length], {}, component.Signature.lessThan);
    }

    const target_at = try self.archetypeOf(buffer[0..length]);
    const target = &self.archetypes.items[target_at];
    try target.reserveOne(self.gpa);

    // Nothing below here can fail, so the two tables cannot be left
    // disagreeing about where this entity is.
    const row = target.appendUndefined(e);
    const source = &self.archetypes.items[record.archetype];
    for (source.ids, source.columns) |source_id, *column| {
        const into = if (change.remove != null and source_id == change.remove.?)
            if (change.carry) change.add.? else continue
        else
            source_id;
        target.columnOf(into).?.set(row, column.at(record.row));
    }

    self.removeRow(record);
    const updated: Record = .{ .archetype = target_at, .row = @intCast(row) };
    self.entities.get(e).?.* = updated;
    self.structure +%= 1;
    return updated;
}

// -------------------------------------------------------------------------
// Archetypes
// -------------------------------------------------------------------------

/// The archetype for this set of ids, making it if there is not one yet.
/// `ids` must be sorted.
pub fn archetypeOf(self: *World, ids: []const component.Id) Error!u32 {
    if (self.by_signature.get(ids)) |at| return at;

    const at: u32 = @intCast(self.archetypes.items.len);
    var archetype: Archetype = try .init(self.gpa, ids, self.infos.items);
    errdefer archetype.deinit(self.gpa);

    try self.archetypes.append(self.gpa, archetype);
    errdefer _ = self.archetypes.pop();

    // The key borrows the archetype's own copy of the ids, which lives as
    // long as the archetype does.
    try self.by_signature.put(self.gpa, self.archetypes.items[at].ids, at);
    return at;
}

/// Every archetype in the world, for a query to walk.
pub fn archetypeSlice(self: *World) []Archetype {
    return self.archetypes.items;
}

pub fn archetypeCount(self: *const World) usize {
    return self.archetypes.items.len;
}

const SignatureContext = struct {
    pub fn hash(_: SignatureContext, ids: []const component.Id) u64 {
        const signature: component.Signature = .{ .ids = ids };
        return signature.hash();
    }
    pub fn eql(_: SignatureContext, a: []const component.Id, b: []const component.Id) bool {
        const first: component.Signature = .{ .ids = a };
        return first.eql(.{ .ids = b });
    }
};

// -------------------------------------------------------------------------
// What it costs
// -------------------------------------------------------------------------

/// What the world is holding, for a debug overlay or a log line.
pub const Stats = struct {
    entities: usize,
    archetypes: usize,
    components: usize,
    /// Bytes the columns have asked the allocator for. Not the whole cost -
    /// the entity table and the archetype list are on top - but the part that
    /// grows with the world.
    column_bytes: usize,

    /// Print as `4096 entities in 7 archetypes, 1.2 MiB of columns`.
    pub fn format(self: Stats, w: *std.Io.Writer) std.Io.Writer.Error!void {
        try w.print("{d} entities in {d} archetypes, {f} of columns", .{
            self.entities,
            self.archetypes,
            mem.size(self.column_bytes),
        });
    }
};

pub fn stats(self: *const World) Stats {
    var column_bytes: usize = 0;
    for (self.archetypes.items) |archetype| column_bytes += archetype.bytesUsed();
    return .{
        .entities = self.entities.count(),
        .archetypes = self.archetypes.items.len,
        .components = self.infos.items.len,
        .column_bytes = column_bytes,
    };
}
