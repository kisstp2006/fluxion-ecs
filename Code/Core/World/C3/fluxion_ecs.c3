// SPDX-License-Identifier: MIT OR Apache-2.0
<*
 Fluxion ECS for C3: the world and everything in it, through its C core
 (../fluxion_ecs.h). Link the static library (`zig build native` ->
 zig-out/lib/fluxion_ecs_static.lib or libfluxion_ecs_static.a) or the
 shared one.

 ```c3
 import fluxion::ecs;

 struct Position { float x, y; }
 struct Velocity { float x, y; }

 ecs::World world = ecs::create()!;
 defer world.destroy();
 ecs::Component position = world.component(Position, "Position")!;
 ecs::Component velocity = world.component(Velocity, "Velocity")!;

 ecs::Entity ship = world.spawn_with({ position, velocity }, { &&(Position){ 0, 0 }, &&(Velocity){ 1, 0 } })!;

 ecs::Query q = world.query({ position, velocity })!;
 for (ecs::Chunk chunk; q.next(&chunk);)
 {
     Position[] at = chunk.column(Position, 0);
     Velocity[] speed = chunk.column(Velocity, 1);
     foreach (i, &p : at) p.x += speed[i].x * delta;
 }
 ```

 A component is described once, by a name and its type: `World.component`
 reads the type from the struct's members at compile time, and that is what a
 save writes and checks, and what entities inside a component are found by.
 An ecs::Entity member is an entity, rewritten when a world is loaded. See
 fx_ecs_type and fx_ecs_component_desc in the header.
*>
module fluxion::ecs;

// ------------------------------------------------------------------- C ABI

const uint ABI_VERSION = 3;

<* index in the low 32 bits, generation in the high; 0 is none. *>
typedef Entity = ulong;
const Entity NONE = (Entity)0;
fn uint index_of(Entity e) => (uint)e;
fn uint generation_of(Entity e) => (uint)(e >> 32);

<* Which component, inside one world. *>
alias Component = ushort;
const Component NO_COMPONENT = 0xFFFF;
const uint MAX_COMPONENTS = 1024;
const uint MAX_COMPONENT_SIZE = 4096;
const uint MAX_TERMS = 16;
<* `World.query`: visit entities switched off too. *>
const uint QUERY_ALL = 1;
const ZString INACTIVE_NAME = "World.Inactive";
const ZString DISABLED_PREFIX = "disabled:";

constset Status : inline CInt
{
	OK = 0, OUT_OF_MEMORY, TOO_MANY_COMPONENTS, NO_SUCH_ENTITY, INVALID_ARGUMENT, NOT_A_WORLD,
	UNSUPPORTED_VERSION, COMPONENT_CHANGED, UNKNOWN_COMPONENT, CORRUPT,
}

excuse OUT_OF_MEMORY, TOO_MANY_COMPONENTS, NO_SUCH_ENTITY, INVALID_ARGUMENT, NOT_A_WORLD, UNSUPPORTED_VERSION,
	COMPONENT_CHANGED, UNKNOWN_COMPONENT, CORRUPT, ABI_MISMATCH;

<* The fault for a status that is not OK. *>
fn fault status_fault(Status status)
{
	switch (status)
	{
		case Status.OUT_OF_MEMORY: return OUT_OF_MEMORY;
		case Status.TOO_MANY_COMPONENTS: return TOO_MANY_COMPONENTS;
		case Status.NO_SUCH_ENTITY: return NO_SUCH_ENTITY;
		case Status.NOT_A_WORLD: return NOT_A_WORLD;
		case Status.UNSUPPORTED_VERSION: return UNSUPPORTED_VERSION;
		case Status.COMPONENT_CHANGED: return COMPONENT_CHANGED;
		case Status.UNKNOWN_COMPONENT: return UNKNOWN_COMPONENT;
		case Status.CORRUPT: return CORRUPT;
		default: return INVALID_ARGUMENT;
	}
}

fn void? check(Status status)
{
	if (status != Status.OK) return status_fault(status)~;
}

<* What a component's bytes are: see fx_ecs_type in the header. *>
constset Kind : inline CInt
{
	BOOL = 0, UINT, INT, FLOAT, ENTITY, ENUM, ARRAY, STRUCT,
}

struct Type
{
	Kind kind;
	<* An integer's width, a float's, an enum tag's. *>
	uint bits;
	<* An enum's tag is signed. *>
	bool signed_tag;
	<* Elements of an array, members of an enum, fields of a struct. *>
	uint count;
	Type* element;
	ZString* members;
	Field* fields;
}

struct Field
{
	ZString name;
	Type* type;
}

struct ComponentDesc
{
	ZString name;
	Type* type;
	<* Checked against the type's when not 0. *>
	usz size, alignment;
}

<* The most types, fields and enum members one struct's description may have. *>
const usz MAX_DESCRIBED = 128;

<* A struct's type, written by `add` from its members at compile time, kept on
   the stack as long as the call that registers it. *>
struct Description
{
	Type[MAX_DESCRIBED] types;
	Field[MAX_DESCRIBED] fields;
	ZString[MAX_DESCRIBED] members;
	usz type_count, field_count, member_count;
}

fn Type* Description.type(&self, Type type)
{
	assert(self.type_count < MAX_DESCRIBED, "the struct has too much in it to describe");
	self.types[self.type_count] = type;
	return &self.types[self.type_count++];
}

<* `$Type`, and every type inside it, described. *>
macro Type* Description.add(&self, $Type)
{
	$switch:
		$case $Type::typeid == Entity::typeid:
			return self.type({ .kind = Kind.ENTITY });
		$case $Type::kind == TypeKind.BOOL:
			return self.type({ .kind = Kind.BOOL });
		$case $Type::kind == TypeKind.SIGNED_INT:
			return self.type({ .kind = Kind.INT, .bits = $Type::size * 8 });
		$case $Type::kind == TypeKind.UNSIGNED_INT:
			return self.type({ .kind = Kind.UINT, .bits = $Type::size * 8 });
		$case $Type::kind == TypeKind.FLOAT:
			return self.type({ .kind = Kind.FLOAT, .bits = $Type::size * 8 });
		$case $Type::kind == TypeKind.ARRAY:
			Type* element = self.add($Typefrom($Type::inner));
			return self.type({ .kind = Kind.ARRAY, .count = $Type::len, .element = element });
		$case $Type::kind == TypeKind.ENUM:
			assert(self.member_count + $Type::len <= MAX_DESCRIBED, "the struct has too much in it to describe");
			usz first = self.member_count;
			$foreach $name : $Type::names:
				self.members[self.member_count++] = $name;
			$endforeach
			return self.type({ .kind = Kind.ENUM, .bits = $Type::size * 8, .signed_tag = $Type::inner.kind == TypeKind.SIGNED_INT,
			                   .count = $Type::len, .members = &self.members[first] });
		$case $Type::kind == TypeKind.STRUCT:
			assert(self.field_count + $Type::members.len <= MAX_DESCRIBED, "the struct has too much in it to describe");
			usz first = self.field_count;
			self.field_count += $Type::members.len;
			$foreach $index, $member : $Type::members:
				self.fields[first + $index] = { $member.name, self.add($Typefrom($member.type)) };
			$endforeach
			return self.type({ .kind = Kind.STRUCT, .count = $Type::members.len, .fields = &self.fields[first] });
		$default:
			$error "a component holds plain data: bools, integers, floats, entities, enums, arrays and structs of them";
	$endswitch
}

struct ComponentInfo
{
	ZString name;
	ulong fingerprint;
	uint size, alignment;
	<* A twin's component, a component's twin, or NO_COMPONENT. *>
	Component other;
	bool disabled;
}

<* What an entity switched off has on it. *>
struct Inactive
{
	bool itself;
}

<* A walk over every table that has all its components; on the stack, one pass. *>
struct Query
{
	World world;
	uint count, at;
	Component[MAX_TERMS] ids;
	Component skip;
	uint[MAX_TERMS] strides;
}

<* Rows of one table: columns[i] is `count` values of the query's i-th component. *>
struct Chunk
{
	Entity* entities;
	usz count;
	void*[MAX_TERMS] columns;
	uint archetype;
	usz first;
}

struct ArchetypeInfo
{
	Component* ids;
	uint id_count;
	Entity* entities;
	usz count;
}

struct Stats
{
	usz entities, archetypes, components;
	usz column_bytes;
}

alias ChunkFn = fn void(void* context, Chunk* chunk);

<* A world. Make one with `create`, end it with `destroy`. *>
typedef World = void*;

extern fn uint abi_version() @cname("fx_ecs_abi_version");
extern fn ZString status_name(CInt status) @cname("fx_ecs_status_name");
extern fn Status fx_ecs_world_create(World* out);
extern fn Status fx_ecs_register(World w, ComponentDesc* desc, Component* out);
extern fn Status fx_ecs_component_info_of(World w, Component id, ComponentInfo* out);
extern fn Status fx_ecs_inactive_id(World w, Component* out);
extern fn Status fx_ecs_disabled_id_of(World w, Component id, Component* out);
extern fn Status fx_ecs_spawn(World w, Entity* out);
extern fn Status fx_ecs_spawn_with(World w, Component* ids, void** values, usz count, Entity* out);
extern fn Status fx_ecs_spawn_many(World w, Component* ids, void** columns, usz count, usz n, Entity* out);
extern fn Status fx_ecs_add(World w, Entity e, Component id, void* value);
extern fn Status fx_ecs_remove(World w, Entity e, Component id);
extern fn Status fx_ecs_set_enabled(World w, Entity e, Component id, bool on);
extern fn Status fx_ecs_query_init(World w, Component* ids, usz count, uint flags, Query* out);
extern fn Status fx_ecs_each(Query* q, void* jobs, usz grain, ChunkFn func, void* context);
extern fn Status fx_ecs_archetype_info_of(World w, uint archetype, ArchetypeInfo* out);
extern fn Status fx_ecs_save(World w, char** bytes, usz* length);
extern fn void fx_ecs_free(void* bytes);
extern fn Status fx_ecs_load(World w, char* bytes, usz length);

// ------------------------------------------------------------------- World

fn World? create()
{
	if (abi_version() != ABI_VERSION) return ABI_MISMATCH~;
	World w;
	check(fx_ecs_world_create(&w))!;
	return w;
}

extern fn void World.destroy(self) @cname("fx_ecs_world_destroy");

<* The id for a component type: the same name and type again is the same id. *>
fn Component? World.register(self, ComponentDesc desc)
{
	Component id;
	check(fx_ecs_register(self, &desc, &id))!;
	return id;
}

<* The id for `$Type`, its type read from its members, its size and alignment checked against that. *>
macro Component? World.component(self, $Type, ZString name)
{
	Description description;
	return self.register({ name, description.add($Type), $Type::size, $Type::alignment });
}

extern fn Component World.find_raw(self, char* name, usz length) @cname("fx_ecs_find");
<* The id a name has, or NO_COMPONENT. *>
fn Component World.find(self, String name) => self.find_raw(name.ptr, name.len);
extern fn uint World.component_count(self) @cname("fx_ecs_component_count");

fn ComponentInfo? World.info(self, Component id)
{
	ComponentInfo info;
	check(fx_ecs_component_info_of(self, id, &info))!;
	return info;
}

<* The component an entity switched off carries, `Inactive`. *>
fn Component? World.inactive(self)
{
	Component id;
	check(fx_ecs_inactive_id(self, &id))!;
	return id;
}

<* The twin a switched-off component is held under. *>
fn Component? World.disabled_id_of(self, Component id)
{
	Component twin;
	check(fx_ecs_disabled_id_of(self, id, &twin))!;
	return twin;
}

// ---------------------------------------------------------------- Entities

fn Entity? World.spawn(self)
{
	Entity e;
	check(fx_ecs_spawn(self, &e))!;
	return e;
}

<* A new entity with these components: values[i] is the value of ids[i]. *>
fn Entity? World.spawn_with(self, Component[] ids, void*[] values)
{
	if (ids.len != values.len) return INVALID_ARGUMENT~;
	Entity e;
	check(fx_ecs_spawn_with(self, ids.ptr, values.ptr, ids.len, &e))!;
	return e;
}

<*
 `n` entities of one shape: columns[i] holds n values of ids[i] (an empty
 `columns` leaves them for the caller to write); `out`, when not empty,
 gets the n entities.
*>
fn void? World.spawn_many(self, Component[] ids, void*[] columns, usz n, Entity[] out = {})
{
	if ((columns.len && columns.len != ids.len) || (out.len && out.len < n)) return INVALID_ARGUMENT~;
	check(fx_ecs_spawn_many(self, ids.ptr, columns.len ? columns.ptr : null, ids.len, n, out.len ? out.ptr : null))!;
}

extern fn void World.despawn(self, Entity e) @cname("fx_ecs_despawn");
extern fn bool World.is_alive(self, Entity e) @cname("fx_ecs_is_alive");
extern fn usz World.count(self) @cname("fx_ecs_count");
<* Moves on every change of what entities there are and what they are made of. *>
extern fn ulong World.structure(self) @cname("fx_ecs_structure");

<* Puts the bytes at `value` on `e`; one it has already is overwritten. *>
fn void? World.add_raw(self, Entity e, Component id, void* value) => check(fx_ecs_add(self, e, id, value));
<* Puts `value` on `e`; one it has already is overwritten. *>
macro void? World.add(self, Entity e, Component id, value)
{
	var copy = value;
	return self.add_raw(e, id, &copy);
}
fn void? World.remove(self, Entity e, Component id) => check(fx_ecs_remove(self, e, id));
fn void? World.set_enabled(self, Entity e, Component id, bool on) => check(fx_ecs_set_enabled(self, e, id, on));
extern fn bool World.is_disabled(self, Entity e, Component id) @cname("fx_ecs_is_disabled");

extern fn void* World.get_raw(self, Entity e, Component id) @cname("fx_ecs_get");
extern fn void* World.get_even_disabled_raw(self, Entity e, Component id) @cname("fx_ecs_get_even_disabled");
<* The component on `e`, or null when it has none (or has it switched off). *>
macro World.get(self, $Type, Entity e, Component id) => ($Type*)self.get_raw(e, id);
macro World.get_even_disabled(self, $Type, Entity e, Component id) => ($Type*)self.get_even_disabled_raw(e, id);
extern fn bool World.has(self, Entity e, Component id) @cname("fx_ecs_has");

<* An entity's slot, as fx_ecs_view hands it out. *>
struct Slot
{
	uint generation;
	uint occupied;
	uint row;
	uint table;
}

<* A table's column, as fx_ecs_view hands it out. *>
struct Column
{
	char* bytes;
	uint stride;
	uint alignment;
}

<* How every table starts, as fx_ecs_view hands it out. *>
struct TableHead
{
	Component* ids;
	uint id_count;
	Column* columns;
}

<* What `is_alive`, `get_raw`, `count` and `structure` read, the world's own fields, for a binding that reads them itself: see fx_ecs_view. *>
struct View
{
	Slot* slots;
	usz slot_count;
	void* tables;
	usz live;
	ulong structure;
	uint table_size;
}
extern fn View* World.view_of(self) @cname("fx_ecs_view_of");
<* Alive and not switched off. *>
extern fn bool World.is_active(self, Entity e) @cname("fx_ecs_is_active");

// ----------------------------------------------------------------- Queries

<* Every table with all of `ids`; `all` visits entities switched off too. *>
fn Query? World.query(self, Component[] ids, bool all = false)
{
	Query q;
	check(fx_ecs_query_init(self, ids.ptr, ids.len, all ? QUERY_ALL : 0, &q))!;
	return q;
}

extern fn bool Query.next(&self, Chunk* out) @cname("fx_ecs_query_next");
<* How many entities match: no pass over the rows. *>
extern fn usz Query.total(&self) @cname("fx_ecs_query_count");

<*
 `func(context, chunk)` over every chunk, at most `grain` rows each (0:
 1024), on a Fluxion Jobs scheduler (`jobs::Jobs.core`), or on this thread
 in order when `jobs` is null.
*>
fn void? Query.each_raw(&self, void* jobs, usz grain, ChunkFn func, void* context) => check(fx_ecs_each(self, jobs, grain, func, context));
<* `each_raw` with a typed context: `func` is a `fn void(Ctx*, Chunk*)`. *>
macro void? Query.each(&self, void* jobs, usz grain, func, context) => self.each_raw(jobs, grain, (ChunkFn)func, (void*)context);

<* The chunk's values of the query's `term`-th component. *>
macro Chunk.column(&self, $Type, usz term) => (($Type*)self.columns[term])[:self.count];
fn Entity[] Chunk.entity_slice(&self) => self.entities[:self.count];
extern fn void* World.chunk_optional_raw(self, Chunk* chunk, Component id) @cname("fx_ecs_chunk_optional");
<* The chunk's values of a component the query does not ask for, or an empty slice. *>
macro World.chunk_optional(self, $Type, Chunk* chunk, Component id)
{
	$Type* at = ($Type*)self.chunk_optional_raw(chunk, id);
	return at ? at[:chunk.count] : ($Type[]){};
}

// ------------------------------------------------------------------ Tables

extern fn uint World.archetype_count(self) @cname("fx_ecs_archetype_count");
fn ArchetypeInfo? World.archetype(self, uint archetype)
{
	ArchetypeInfo info;
	check(fx_ecs_archetype_info_of(self, archetype, &info))!;
	return info;
}
extern fn void* World.archetype_column(self, uint archetype, Component id) @cname("fx_ecs_archetype_column");
extern fn void World.stats_raw(self, Stats* out) @cname("fx_ecs_stats_of");
fn Stats World.stats(self)
{
	Stats s;
	self.stats_raw(&s);
	return s;
}

// ------------------------------------------------------------------ Saving

<* The world written down, in the core's memory: give it back with `free_saved`. *>
fn char[]? World.save(self)
{
	char* bytes;
	usz length;
	check(fx_ecs_save(self, &bytes, &length))!;
	return bytes[:length];
}
fn void free_saved(char[] bytes) => fx_ecs_free(bytes.ptr);
<* Reads a world into this one: empty, with its components registered. *>
fn void? World.load(self, char[] bytes) => check(fx_ecs_load(self, bytes.ptr, bytes.len));
