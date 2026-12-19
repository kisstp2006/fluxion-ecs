// SPDX-License-Identifier: MIT OR Apache-2.0
// The C3 module against the C core: layouts, entities changing shape,
// queries on a scheduler and on none, switching off, and a world written
// down and read back. Run with `zig build test-c3 -Dc3c=<path to c3c>`.
module fluxion::ecs::tests;
import fluxion::ecs;
import std::core::test;

struct Position { float x, y; }
struct Velocity { float x, y; }
struct Health { ushort points; bool regenerating; }
struct Owner { ecs::Entity entity; uint since; }
enum Tint : char { RED, GREEN, BLUE }
struct Pair { uint a; short b; }
struct Look { Tint tint; float[3] scale; int layer; ulong wide; ichar tiny; Pair pair; }

// The scheduler the static library carries, made here without its module.
extern fn void fx_jobs_options_init(void* options);
extern fn CInt fx_jobs_create(void* options, void** out);
extern fn void fx_jobs_destroy(void* jobs);

struct Parts
{
	ecs::World world;
	ecs::Component position, velocity, health, owner;
}

fn Parts open()
{
	ecs::World w = ecs::create()!!;
	return {
		w,
		w.component(Position, "Position")!!,
		w.component(Velocity, "Velocity")!!,
		w.component(Health, "Health")!!,
		w.component(Owner, "Owner")!!,
	};
}

fn void layouts_match_the_c_core() @test
{
	assert(ecs::abi_version() == ecs::ABI_VERSION);
	assert(ecs::Query::size == 120);
	assert(ecs::Chunk::size == 160);
	assert(ecs::ComponentInfo::size == 32);
	assert(ecs::ArchetypeInfo::size == 32);
	assert(ecs::Stats::size == 32);
	assert(ecs::Type::size == 40 && ecs::Field::size == 16 && ecs::ComponentDesc::size == 32);
}

fn void components_are_described_once() @test
{
	Parts p = open();
	defer p.world.destroy();
	// The same name and type is the same id; another type is refused.
	assert(p.world.component(Position, "Position")!! == p.position);
	assert(@catch(p.world.component(Health, "Position")) == ecs::INVALID_ARGUMENT);
	// A size that is not the type's is a struct and its description drifted apart.
	ecs::Type f32 = { .kind = ecs::Kind.FLOAT, .bits = 32 };
	ecs::Field[2] xy = { { "x", &f32 }, { "y", &f32 } };
	ecs::Type drifted = { .kind = ecs::Kind.STRUCT, .count = 2, .fields = &xy[0] };
	assert(@catch(p.world.register({ "Drifted", &drifted, Health::size, 0 })) == ecs::INVALID_ARGUMENT);

	// An enum, an array and a struct inside, read from the members, are what
	// the same type written out by hand is.
	ecs::Component read = p.world.component(Look, "Look")!!;
	ZString[3] tints = { "RED", "GREEN", "BLUE" };
	ecs::Type tint = { .kind = ecs::Kind.ENUM, .bits = 8, .count = 3, .members = &tints[0] };
	ecs::Type scale = { .kind = ecs::Kind.ARRAY, .count = 3, .element = &f32 };
	ecs::Type i32 = { .kind = ecs::Kind.INT, .bits = 32 };
	ecs::Type u64 = { .kind = ecs::Kind.UINT, .bits = 64 };
	ecs::Type i8 = { .kind = ecs::Kind.INT, .bits = 8 };
	ecs::Type u32 = { .kind = ecs::Kind.UINT, .bits = 32 };
	ecs::Type i16 = { .kind = ecs::Kind.INT, .bits = 16 };
	ecs::Field[2] pair_fields = { { "a", &u32 }, { "b", &i16 } };
	ecs::Type pair = { .kind = ecs::Kind.STRUCT, .count = 2, .fields = &pair_fields[0] };
	ecs::Field[6] look_fields = { { "tint", &tint }, { "scale", &scale }, { "layer", &i32 }, { "wide", &u64 }, { "tiny", &i8 }, { "pair", &pair } };
	ecs::Type look = { .kind = ecs::Kind.STRUCT, .count = 6, .fields = &look_fields[0] };
	ecs::World other = ecs::create()!!;
	defer other.destroy();
	ecs::Component by_hand = other.register({ "Look", &look, Look::size, Look::alignment })!!;
	assert(p.world.info(read)!!.fingerprint == other.info(by_hand)!!.fingerprint);
	assert(p.world.find("Health") == p.health);
	assert(p.world.find("Nothing") == ecs::NO_COMPONENT);
	ecs::ComponentInfo info = p.world.info(p.owner)!!;
	assert(info.size == Owner::size && !info.disabled && info.other == ecs::NO_COMPONENT);
	assert(p.world.component_count() == 5);
}

fn void entities_change_shape_and_keep_their_values() @test
{
	Parts p = open();
	ecs::World w = p.world;
	defer w.destroy();
	ecs::Entity[32] made;
	foreach (i, &e : made)
	{
		*e = w.spawn_with({ p.position, p.health }, { &&(Position){ (float)i, 0 }, &&(Health){ (ushort)i, false } })!!;
	}
	for (usz i = 0; i < made.len; i += 2) w.add(made[i], p.velocity, (Velocity){ (float)i * 2, 0 })!!;
	foreach (i, e : made)
	{
		assert(w.get(Position, e, p.position).x == (float)i);
		assert(w.get(Health, e, p.health).points == (ushort)i);
		assert(w.has(e, p.velocity) == (i % 2 == 0));
	}
	ulong seen = w.structure();
	w.despawn(made[3]);
	assert(w.structure() != seen && !w.is_alive(made[3]) && w.count() == 31);
	assert(@catch(w.add(made[3], p.velocity, (Velocity){})) == ecs::NO_SUCH_ENTITY);
	w.remove(made[0], p.velocity)!!;
	assert(!w.has(made[0], p.velocity) && w.get(Position, made[0], p.position).x == 0);
}

fn void many_at_once() @test
{
	Parts p = open();
	defer p.world.destroy();
	Position[100] at;
	foreach (i, &a : at) *a = { (float)i, -(float)i };
	ecs::Entity[100] made;
	p.world.spawn_many({ p.position }, { &at }, 100, &made)!!;
	assert(p.world.count() == 100);
	assert(p.world.get(Position, made[42], p.position).y == -42);
	assert(@catch(p.world.spawn_many({ p.position }, { &at, &at }, 1)) == ecs::INVALID_ARGUMENT);
}

fn void step(float* delta, ecs::Chunk* chunk)
{
	Position[] at = chunk.column(Position, 0);
	Velocity[] speed = chunk.column(Velocity, 1);
	foreach (i, &a : at)
	{
		a.x += speed[i].x * *delta;
		a.y += speed[i].y * *delta;
	}
}

fn void the_same_work_on_a_scheduler_and_on_none() @test
{
	ulong[16] options;
	fx_jobs_options_init(&options);
	void* jobs;
	assert(fx_jobs_create(&options, &jobs) == 0);
	defer fx_jobs_destroy(jobs);
	foreach (scheduler : (void*[]){ jobs, null })
	{
		Parts p = open();
		ecs::World w = p.world;
		defer w.destroy();
		for (int i = 0; i < 5000; i++) w.spawn_with({ p.position, p.velocity }, { &&(Position){ i, 0 }, &&(Velocity){ 1, 2 } })!!;
		for (int i = 0; i < 3000; i++)
		{
			w.spawn_with({ p.position, p.velocity, p.health }, { &&(Position){ i, 0 }, &&(Velocity){ -1, 0 }, &&(Health){ 1, false } })!!;
		}
		float delta = 0.5;
		ecs::Query q = w.query({ p.position, p.velocity })!!;
		q.each(scheduler, 256, &step, &delta)!!;
		usz checked;
		q = w.query({ p.position, p.velocity })!!;
		for (ecs::Chunk chunk; q.next(&chunk);)
		{
			Position[] at = chunk.column(Position, 0);
			Velocity[] speed = chunk.column(Velocity, 1);
			foreach (i, a : at)
			{
				assert(a.y == speed[i].y * 0.5);
				checked++;
			}
			assert(w.chunk_optional(Health, &chunk, p.health).len == (chunk.count == 3000 ? 3000 : 0));
		}
		assert(checked == 8000);
	}
}

fn void switched_off_is_passed_over() @test
{
	Parts p = open();
	ecs::World w = p.world;
	defer w.destroy();
	ecs::Entity on = w.spawn_with({ p.position, p.health }, { &&(Position){ 1, 0 }, &&(Health){ 9, false } })!!;
	ecs::Entity off = w.spawn_with({ p.position }, { &&(Position){ 2, 0 } })!!;
	ecs::Component inactive = w.inactive()!!;
	w.add(off, inactive, (ecs::Inactive){ true })!!;
	assert(!w.is_active(off) && w.is_active(on));
	ecs::Query q = w.query({ p.position })!!;
	assert(q.total() == 1);
	q = w.query({ p.position }, all: true)!!;
	assert(q.total() == 2);

	w.set_enabled(on, p.health, false)!!;
	assert(w.get(Health, on, p.health) == null && w.is_disabled(on, p.health));
	assert(w.get_even_disabled(Health, on, p.health).points == 9);
	ecs::Component twin = w.disabled_id_of(p.health)!!;
	assert(w.info(twin)!!.other == p.health && w.info(twin)!!.disabled);
	w.set_enabled(on, p.health, true)!!;
	assert(w.get(Health, on, p.health).points == 9);
}

fn void a_world_read_back_points_at_the_right_entities() @test
{
	Parts p = open();
	defer p.world.destroy();
	ecs::Entity captain = p.world.spawn_with({ p.health }, { &&(Health){ 200, true } })!!;
	for (uint i = 0; i < 5; i++) p.world.spawn_with({ p.position, p.owner }, { &&(Position){ i, 0 }, &&(Owner){ captain, i } })!!;
	p.world.spawn_with({ p.position, p.owner }, { &&(Position){ 99, 0 }, &&(Owner){ ecs::NONE, 0 } })!!;
	char[] bytes = p.world.save()!!;
	defer ecs::free_saved(bytes);

	Parts back = open();
	defer back.world.destroy();
	back.world.load(bytes)!!;
	assert(back.world.count() == 7);
	usz pointing, nobody;
	ecs::Query q = back.world.query({ back.owner })!!;
	for (ecs::Chunk chunk; q.next(&chunk);)
	{
		foreach (o : chunk.column(Owner, 0))
		{
			if (o.entity == ecs::NONE)
			{
				nobody++;
				continue;
			}
			assert(back.world.get(Health, o.entity, back.health).points == 200);
			pointing++;
		}
	}
	assert(pointing == 5 && nobody == 1);

	// What is not a world, and a world whose components are not all here.
	ecs::World empty = ecs::create()!!;
	defer empty.destroy();
	assert(@catch(empty.load("no")) == ecs::NOT_A_WORLD);
	assert(@catch(empty.load(bytes)) == ecs::UNKNOWN_COMPONENT);
	assert(empty.stats().entities == 0);
}
