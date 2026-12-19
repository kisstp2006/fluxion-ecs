// SPDX-License-Identifier: MIT OR Apache-2.0
// The C# layer against the C core: types made from struct fields, entities
// changing shape, queries on a scheduler and on none, switching off, a world
// written down and read back, and a world the Zig library wrote, made again
// from C# to the byte. Run with `zig build test-managed`.
using System.Numerics;
using System.Runtime.CompilerServices;
using Fluxion.Ecs;

static class Program
{
    static int checks;

    static void Check(bool condition, string what)
    {
        checks++;
        if (!condition) throw new Exception("check failed: " + what);
    }

    static EcsStatus Fails(Action call)
    {
        try { call(); }
        catch (EcsException e) { return e.Status; }
        return EcsStatus.Ok;
    }

    // [Component] with nothing given: the name and the schema are Fluxion.Ecs.Generators', made at compile time.
    [Component] internal struct Position(float x, float y) { public float X = x, Y = y; }
    [Component] internal struct Velocity(float x, float y) { public float X = x, Y = y; }
    [Component] internal struct Health(ushort points, bool regenerating = false) { public ushort Points = points; public bool Regenerating = regenerating; }
    [Component] internal struct Owner(EntityId entity, uint since) { public EntityId Entity = entity; public uint Since = since; }
    [Component] internal struct Marked;

#pragma warning disable CS0649 // only their layout is looked at
    internal enum Mood : ushort { Calm, Cross }
    [InlineArray(InlineLength)] internal struct Four { float _element; }
    const int InlineLength = 4;
    [Component] internal unsafe struct Rich
    {
        public Mood Mood;
        public fixed byte Code[3];
        public Four Corners;
        public EntityId Target { get; set; }
        public Position At;
        public Half Small;
        public Int128 Huge;
    }
    internal struct NotAComponent { public float X; }
    [Component(Name = "fluxion.Body", SnakeCaseFields = true)] internal struct Body { public float AngularVelocity; public int HP; public ushort HttpPort; public byte Layer2D; }
    // Saved as the flat fields an older save wrote: one name renames, several spread a struct over them.
    [Component] internal struct Placed { [SavedAs("x", "y")] public Vector2 Position; [SavedAs("angle")] public float Rotation; public Vector2 Scale; }
#pragma warning restore CS0649

    static readonly SchemaType F32 = SchemaType.Float(32);

    static SchemaField Field(string name, SchemaType type) => new(name, type);

    /// <summary>The fingerprint of a type registered by hand under a name of its own.</summary>
    static ulong FingerprintOf(World world, string name, SchemaType type) => world.InfoOf(world.Register(name, type)).Fingerprint;

    static void Generated()
    {
        using var world = new World();
        var rich = SchemaType.Struct(
            Field("Mood", SchemaType.Enum(16, false, "Calm", "Cross")), Field("Code", SchemaType.Array(3, SchemaType.UInt(8))),
            Field("Corners", SchemaType.Array(4, F32)), Field("Target", SchemaType.Entity),
            Field("At", SchemaType.Struct(Field("X", F32), Field("Y", F32))), Field("Small", SchemaType.Float(16)),
            Field("Huge", SchemaType.Int(128)));
        Check(ComponentSchemas.TryGet<Rich>(out var richName, out _) && richName == "Program.Rich"
              && world.InfoOf(world.Id<Rich>()).Fingerprint == FingerprintOf(world, "Hand.Rich", rich),
              "the generator's type: an enum, a fixed buffer, an inline array, an auto-property, a struct inside");

        Check(ComponentSchemas.TryGet<Body>(out var bodyName, out var body) && bodyName == "fluxion.Body"
              && string.Join(",", body.Fields.Select(field => field.Name)) == "angular_velocity,hp,http_port,layer2_d",
              "snake case for a save other languages wrote");

        var placed = SchemaType.Struct(Field("x", F32), Field("y", F32), Field("angle", F32),
                                       Field("Scale", SchemaType.Struct(Field("X", F32), Field("Y", F32))));
        var placedInfo = world.InfoOf(world.Id<Placed>());
        Check(placedInfo.Size == Unsafe.SizeOf<Placed>() && placedInfo.Fingerprint == FingerprintOf(world, "Hand.Placed", placed),
              "[SavedAs] saves a Vector2 as the old x and y");

        Check(!ComponentSchemas.TryGet<NotAComponent>(out _, out _), "nothing generated without [Component]");
        try { world.Id<NotAComponent>(); Check(false, "a struct not marked is refused"); }
        catch (InvalidOperationException) { Check(true, "a struct not marked is refused"); }
    }

    static void Schemas()
    {
        using var world = new World();
        Check(World.AbiVersion == 3 && Unsafe.SizeOf<EntityId>() == 8, "the ABI");
        var info = world.InfoOf(world.Id<Health>());
        Check(info.Name == "Program.Health" && info.Size == 4 && info.Alignment == 2 && !info.Disabled, "a type's name and layout");
        Check(world.Id<Health>() == world.Id<Health>() && world.Find("Program.Health") == world.Id<Health>(), "the same id again");
        Check(world.Find("Nothing") is null, "a name never given");
        var oneFloat = SchemaType.Struct(Field("x", F32));
        Check(Fails(() => world.Register("Program.Health", oneFloat)) == EcsStatus.InvalidArgument, "a name with another type");
        Check(Fails(() => world.Register("Bad", oneFloat, size: 12)) == EcsStatus.InvalidArgument, "a size that is not the type's");
        Check(Fails(() => world.Register("Bad", SchemaType.Struct(Field("x", F32), Field("x", F32)))) == EcsStatus.InvalidArgument,
              "a field named twice");
        Check(Fails(() => world.Register("Bad", SchemaType.Struct(Field("not a name", F32)))) == EcsStatus.InvalidArgument,
              "a field name a save cannot hold");
        Check(Fails(() => world.Register("Bad", SchemaType.Float(24))) == EcsStatus.InvalidArgument, "a float of no width");
        Check(world.InfoOf(world.Id<Owner>()).Size == 16, "an entity in a component");
        Check(world.InfoOf(world.Id<Marked>()).Size == 0, "a tag is no bytes");
    }

    static void Entities()
    {
        using var world = new World();
        var e = world.Spawn();
        Check(world.IsAlive(e) && !world.Has<Position>(e) && Unsafe.IsNullRef(ref world.Find<Position>(e)), "born with nothing");
        world.Add(e, new Position(1, 2));
        Check(world.Get<Position>(e).X == 1, "a component added");
        var archetypes = world.ArchetypeCount;
        world.Add(e, new Position(9, 9));
        Check(world.Get<Position>(e).X == 9 && world.ArchetypeCount == archetypes, "added again, overwritten in place");
        world.Get<Position>(e).Y = 5;
        Check(world.Get<Position>(e).Y == 5, "written through the reference");

        var made = new EntityId[32];
        for (var i = 0; i < made.Length; i++) made[i] = world.Spawn(new Position(i, 0), new Health((ushort)i));
        for (var i = 0; i < made.Length; i += 2) world.Add(made[i], new Velocity(i * 2, 0));
        var kept = true;
        for (var i = 0; i < made.Length; i++)
            kept &= world.Get<Position>(made[i]).X == i && world.Get<Health>(made[i]).Points == i && world.Has<Velocity>(made[i]) == (i % 2 == 0);
        Check(kept, "everyone keeps their values across moves");

        var seen = world.Structure;
        world.Despawn(made[3]);
        Check(world.Structure != seen && !world.IsAlive(made[3]) && world.Count == 32, "a despawn");
        Check(Fails(() => world.Add(made[3], new Velocity())) == EcsStatus.NoSuchEntity, "adding to the dead");
        try { world.Get<Health>(made[3]); Check(false, "Get on the dead throws"); }
        catch (KeyNotFoundException) { Check(true, "Get on the dead throws"); }
        world.Remove<Velocity>(made[0]);
        Check(!world.Has<Velocity>(made[0]) && world.Get<Position>(made[0]).X == 0, "a remove");

        var again = world.Spawn(new Position(0, 0));
        Check(again.Index == made[3].Index && again.Generation != made[3].Generation, "the slot comes back with a new generation");
    }

    static void Many()
    {
        using var world = new World();
        var at = new Position[1000];
        var health = new Health[1000];
        for (var i = 0; i < at.Length; i++) (at[i], health[i]) = (new Position(i, -i), new Health((ushort)i, i % 2 == 0));
        var made = new EntityId[1000];
        world.SpawnMany<Position, Health>(at, health, made);
        Check(world.Count == 1000 && world.ArchetypeCount == 1, "one table");
        Check(world.Get<Position>(made[700]).Y == -700 && world.Get<Health>(made[701]).Regenerating == false, "every value in place");
        Check(world.Query<Health, Position>().Count() == 1000, "a query over them");
        world.Spawn(new Velocity(1, 1));
        var everyone = 0;
        for (var table = 0; table < world.ArchetypeCount; table++) everyone += world.EntitiesIn(table).Length;
        Check(everyone == 1001 && world.EntitiesIn(0)[700] == made[700], "the tables together are the whole world");
        Check(world.ComponentsOf(0).Length == 2 && world.ComponentsOf(0).Contains(world.Id<Health>()), "a table's components");
    }

    static void Queries()
    {
        using var world = new World();
        for (var i = 0; i < 10; i++) world.Spawn(new Position(i, 0), new Velocity(1, 0));
        for (var i = 0; i < 5; i++) world.Spawn(new Position(i, 0), new Velocity(1, 0), new Health(1));
        for (var i = 0; i < 7; i++) world.Spawn(new Position(0, 0));
        Check(world.Query<Position, Velocity>().Count() == 15 && world.Query<Position>().Count() == 22, "counts");
        int chunks = 0, rows = 0, optional = 0;
        foreach (var chunk in world.Query<Velocity, Position>())
        {
            chunks++;
            rows += chunk.Length;
            optional += chunk.Optional<Health>().Length;
            foreach (var v in chunk.Column<Velocity>(0)) Check(v.X == 1, "the columns in the order asked");
            Check(chunk.Entities.Length == chunk.Length, "an entity for each row");
        }
        Check(chunks == 2 && rows == 15 && optional == 5, "two chunks");

        var t = world.Id<Marked>();
        var tagged = world.Spawn(new Position(1, 1), new Marked());
        Check(world.Has<Marked>(tagged) && world.Query<Marked>().Count() == 1, "a tag");
        foreach (var chunk in world.Query<Marked>())
        {
            try { chunk.Column<Marked>(0); Check(false, "a tag has no column"); }
            catch (InvalidOperationException) { Check(true, "a tag has no column"); }
        }
        Check(t == world.Id<Marked>(), "the tag's id");
        Check(Fails(() => world.Query([world.Id<Position>(), world.Id<Position>()])) == EcsStatus.InvalidArgument, "the same component twice");
    }

    static void Prepared()
    {
        using var world = new World();
        for (var i = 0; i < 10; i++) world.Spawn(new Position(i, 0), new Velocity(1, 0));
        var moving = world.Prepare<Position, Velocity>();
        Check(moving.World == world && moving.Count() == 10, "a prepared query counts");
        for (var i = 0; i < 5; i++) world.Spawn(new Position(i, 0), new Velocity(1, 0), new Health(1));
        Check(moving.Count() == 15, "it sees a table made after it");

        static void Move(PreparedQuery query)
        {
            foreach (var chunk in query)
            {
                var at = chunk.Column<Position>(0);
                var speed = chunk.Column<Velocity>(1);
                for (var row = 0; row < at.Length; row++) at[row].X += speed[row].X;
            }
        }
        Move(moving);
        var before = GC.GetAllocatedBytesForCurrentThread();
        for (var pass = 0; pass < 100; pass++) Move(moving);
        Check(GC.GetAllocatedBytesForCurrentThread() == before, "a pass allocates nothing");
        var sum = 0f;
        foreach (var chunk in world.Query<Position>()) foreach (var at in chunk.Column<Position>(0)) sum += at.X;
        Check(sum == 45 + 10 + 15 * 101, "every pass moved every row");

        var counted = 0L;
        moving.Each(null, 4, chunk => Interlocked.Add(ref counted, chunk.Length));
        Check(counted == 15, "each over a prepared query");
        Check(world.Prepare<Position>().Count() == 15 && world.Prepare([world.Id<Health>()]).Count() == 5, "prepared from ids");

        var gone = new World();
        var kept = gone.Prepare<Position>();
        gone.Dispose();
        try { kept.Count(); Check(false, "a query of a world let go throws"); }
        catch (ObjectDisposedException) { Check(true, "a query of a world let go throws"); }
    }

    static void Each()
    {
        foreach (var scheduler in new[] { new Scheduler(), new Scheduler(0), null })
        {
            using var world = new World();
            for (var i = 0; i < 5000; i++) world.Spawn(new Position(i, 0), new Velocity(1, 2));
            for (var i = 0; i < 3000; i++) world.Spawn(new Position(i, 0), new Velocity(-1, 0), new Health(1));
            var delta = 0.5f;
            world.Query<Position, Velocity>().Each(scheduler, 256, chunk =>
            {
                var at = chunk.Column<Position>(0);
                var speed = chunk.Column<Velocity>(1);
                for (var i = 0; i < at.Length; i++)
                {
                    at[i].X += speed[i].X * delta;
                    at[i].Y += speed[i].Y * delta;
                }
            });
            int checkedRows = 0;
            var right = true;
            foreach (var chunk in world.Query<Position, Velocity>())
            {
                var at = chunk.Column<Position>(0);
                var speed = chunk.Column<Velocity>(1);
                for (var i = 0; i < at.Length; i++, checkedRows++) right &= at[i].Y == speed[i].Y * 0.5f;
            }
            Check(right && checkedRows == 8000, "every row moved once");

            var thrown = false;
            try { world.Query<Position>().Each(scheduler, 64, _ => throw new InvalidOperationException("from a chunk")); }
            catch (AggregateException e) { thrown = e.InnerException is InvalidOperationException; }
            Check(thrown, "an exception from a chunk comes out of Each");
            scheduler?.Dispose();
        }
    }

    static void SwitchingOff()
    {
        using var world = new World();
        var on = world.Spawn(new Position(1, 0), new Health(9));
        var off = world.Spawn(new Position(2, 0));
        world.Add(off, new Inactive { Itself = true });
        Check(!world.IsActive(off) && world.IsActive(on), "switched off");
        Check(world.Query<Position>().Count() == 1 && world.Query<Position>(all: true).Count() == 2, "passed over, unless asked");
        Check(world.Query<Position, Inactive>().Count() == 1, "a query naming it finds it");
        Check(world.InfoOf(world.Id<Inactive>()).Name == "World.Inactive", "the inactive component's name");

        world.SetEnabled<Health>(on, false);
        Check(!world.Has<Health>(on) && world.IsDisabled<Health>(on) && world.FindEvenDisabled<Health>(on).Points == 9, "a component switched off");
        var twin = world.DisabledIdOf(world.Id<Health>());
        Check(world.InfoOf(twin).Disabled && world.InfoOf(twin).Other == world.Id<Health>() && world.InfoOf(twin).Name == "disabled:Program.Health", "its twin");
        world.SetEnabled<Health>(on, true);
        Check(world.Get<Health>(on).Points == 9, "and back as it was");
    }

    static void Saving()
    {
        using var world = new World();
        var captain = world.Spawn(new Health(200, true));
        for (var i = 0u; i < 5; i++) world.Spawn(new Position(i, 0), new Owner(captain, i));
        world.Spawn(new Position(99, 0), new Owner(EntityId.None, 0));
        world.Despawn(world.Spawn(new Position(-1, -1)));
        var bytes = world.Save();

        using var back = new World();
        back.Id<Position>();
        back.Id<Health>();
        back.Id<Owner>();
        back.Load(bytes);
        Check(back.Count == 7, "every entity back");
        int pointing = 0, nobody = 0;
        foreach (var chunk in back.Query<Owner>())
            foreach (var o in chunk.Column<Owner>(0))
            {
                if (o.Entity.IsNone) nobody++;
                else if (back.Get<Health>(o.Entity).Points == 200) pointing++;
            }
        Check(pointing == 5 && nobody == 1, "every entity in a component points at the right one");
        Check(back.Save().AsSpan().SequenceEqual(back.Save()), "the same world saves to the same bytes");

        using var empty = new World();
        Check(Fails(() => empty.Load("no"u8)) == EcsStatus.NotAWorld, "not a world");
        Check(Fails(() => empty.Load(bytes)) == EcsStatus.UnknownComponent, "a component the reader lacks");
        Check(empty.Stats.Entities == 0, "and nothing read");
    }

    // The Zig library's fixture: the same types, named as Zig named them, the schema made from the fields.
    internal enum Colour : byte { red, green, blue }
    [Component(Name = "fixture.Position")] internal struct ZPosition { public float x, y; }
    [Component(Name = "fixture.Velocity")] internal struct ZVelocity { public float x, y; }
    [Component(Name = "fixture.Health")] internal struct ZHealth { public ushort points; public bool regenerating; }
    [Component(Name = "fixture.Escorting")] internal struct ZEscorting { public EntityId leader; }
    [Component(Name = "fixture.Marker")] internal struct ZMarker;
    internal struct Pair { public uint a; public short b; }
    [Component(Name = "fixture.Look")]
    internal unsafe struct ZLook { public Colour tint; public fixed float scale[3]; public int layer; public ulong wide; public sbyte tiny; public Pair pair; }

    static unsafe void TheZigLibrarysWorld(string path)
    {
        var zig = File.ReadAllBytes(path);
        using var world = new World();
        // In the order the Zig library met them, which is the order a save lists them in.
        Check(world.InfoOf(world.Id<ZPosition>()).Fingerprint == 0x3616ccc192931c57, "Position's fingerprint is Zig's");
        Check(world.InfoOf(world.Id<ZVelocity>()).Fingerprint == 0x3616ccc192931c57, "Velocity's");
        Check(world.InfoOf(world.Id<ZHealth>()).Fingerprint == 0xe085d66687cfd936, "Health's");
        Check(world.InfoOf(world.Id<ZEscorting>()).Fingerprint == 0x4b902bcfea8dcb95, "Escorting's, with an entity in it");
        Check(world.InfoOf(world.Id<ZMarker>()).Fingerprint == 0xa6d4ae0e73da85a9, "Marker's");
        Check(world.InfoOf(world.Id<ZLook>()).Fingerprint == 0xfccab125af1915be, "Look's: an enum, an array, a struct inside");
        Check(world.InfoOf(world.Id<Inactive>()).Fingerprint == 0xb6f740b376cd62e0, "Inactive's");

        var gone = world.Spawn(new ZPosition { x = 9, y = 9 });
        var leader = world.Spawn(new ZPosition { x = 1, y = 2 }, new ZVelocity { x = 0.5f, y = -0.25f }, new ZHealth { points = 1000, regenerating = true });
        world.Despawn(gone);
        world.Spawn(new ZPosition { x = 3, y = 4 }, new ZEscorting { leader = leader });
        var marked = world.Spawn();
        world.Add(marked, new ZMarker());
        var look = new ZLook { tint = Colour.blue, layer = -7, wide = 1UL << 40, tiny = -3, pair = new Pair { a = 300, b = -300 } };
        look.scale[0] = 1;
        look.scale[1] = 2;
        look.scale[2] = 3;
        world.Add(marked, look);
        var sleeping = world.Spawn(new ZPosition { x = 5, y = 6 }, new ZVelocity { x = 1, y = 1 });
        world.Add(sleeping, new Inactive { Itself = false });
        var stopped = world.Spawn(new ZPosition { x = 7, y = 8 }, new ZVelocity { x = 2, y = 2 });
        world.SetEnabled<ZVelocity>(stopped, false);
        Check(world.Save().AsSpan().SequenceEqual(zig), "the same world made in C# is the Zig library's bytes");

        using var back = new World();
        back.Id<ZPosition>();
        back.Id<ZVelocity>();
        back.Id<ZHealth>();
        back.Id<ZEscorting>();
        back.Id<ZMarker>();
        back.Id<ZLook>();
        back.Load(zig);
        foreach (var chunk in back.Query<ZLook>())
        {
            ref var read = ref chunk.Column<ZLook>(0)[0];
            Check(read.tint == Colour.blue && read.scale[2] == 3 && read.wide == 1UL << 40 && read.pair.b == -300, "the Zig library's Look read back");
        }
        foreach (var chunk in back.Query<ZEscorting>())
            Check(back.Get<ZHealth>(chunk.Column<ZEscorting>(0)[0].leader).points == 1000, "the leader found again");
    }

    static int Main(string[] args)
    {
        Generated();
        Schemas();
        Entities();
        Many();
        Queries();
        Prepared();
        Each();
        SwitchingOff();
        Saving();
        if (args.Length > 0) TheZigLibrarysWorld(args[0]);
        else throw new Exception("give the Zig library's world (Data/UnitTests/World/zig_world.fxwd)");
        Console.WriteLine($"Fluxion.Ecs: {checks} checks passed");
        return 0;
    }
}
