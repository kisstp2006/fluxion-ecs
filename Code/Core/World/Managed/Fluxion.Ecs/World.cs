// SPDX-License-Identifier: BSL-1.0
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace Fluxion.Ecs;

/// <summary>
/// The world, and everything in it, over the C core.
/// <code>
/// using var world = new World();
/// var ship = world.Spawn(new Position(0, 0), new Velocity(1, 0));
/// foreach (var chunk in world.Query&lt;Position, Velocity&gt;())
/// {
///     var at = chunk.Column&lt;Position&gt;(0);
///     var speed = chunk.Column&lt;Velocity&gt;(1);
///     for (var i = 0; i &lt; at.Length; i++) at[i].X += speed[i].X * delta;
/// }
/// </code>
/// A component is an unmanaged <see cref="ComponentAttribute"/> struct, registered the first time it is used: its
/// name is its full type name unless the attribute gives one, and its type comes from its fields in order,
/// described by Fluxion.Ecs.Generators at compile time. Nothing here is
/// thread-safe: a world is changed from one thread, and the work that runs on many is inside
/// <see cref="Query.Each"/>.
/// </summary>
public sealed unsafe class World : IDisposable
{
    private void* _core;
    /// <summary>Each component type's id here plus one, at its <see cref="TypeSlot{T}"/>: 0 is not asked for yet.</summary>
    private ushort[] _idBySlot = [];
    private static int _nextTypeSlot;

    /// <summary>A component type's place in every world's id table, the same in all of them: finding its id is an
    /// array read, not a lookup by type.</summary>
    private static class TypeSlot<T> where T : unmanaged
    {
        internal static readonly int Value = Interlocked.Increment(ref _nextTypeSlot) - 1;
    }

    /// <summary>The version of the C ABI the library speaks.</summary>
    public static uint AbiVersion => Native.AbiVersionOf();

    /// <summary>An empty world.</summary>
    public World()
    {
        if (Native.AbiVersionOf() != Native.AbiVersion) throw new InvalidOperationException("fluxion_ecs ABI mismatch");
        void* core;
        EcsException.Check(Native.WorldCreate(&core));
        _core = core;
    }

    internal void* Core => _core != null ? _core : throw new ObjectDisposedException(nameof(World));

    /// <summary>Gives the world's memory back; every entity and value goes with it.</summary>
    public void Dispose()
    {
        if (_core == null) return;
        Native.WorldDestroy(_core);
        _core = null;
    }

    // ---- Components ---------------------------------------------------------------------------

    /// <summary>The id for a component type by name and type; the same pair again is the same id. A size and an
    /// alignment other than 0 are checked against the type's.</summary>
    public ushort Register(string name, SchemaType type, int size = 0, int alignment = 0)
    {
        ArgumentNullException.ThrowIfNull(name);
        ArgumentNullException.ThrowIfNull(type);
        var nameBytes = Encoding.UTF8.GetBytes(name + '\0');
        using var native = new NativeSchema(type);
        fixed (byte* text = nameBytes)
        {
            Native.ComponentDesc desc = new() { Name = text, Type = native.Root, Size = (nuint)size, Alignment = (nuint)alignment };
            ushort id;
            EcsException.Check(Native.Register(Core, &desc, &id));
            return id;
        }
    }

    /// <summary>The id <typeparamref name="T"/> has here, registered the first time it is asked for.</summary>
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public ushort Id<T>() where T : unmanaged
    {
        var slot = TypeSlot<T>.Value;
        var known = _idBySlot;
        return (uint)slot < (uint)known.Length && known[slot] != 0 ? (ushort)(known[slot] - 1) : FirstId<T>(slot);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private ushort FirstId<T>(int slot) where T : unmanaged
    {
        ushort id;
        if (typeof(T) == typeof(Inactive)) id = InactiveId();
        else if (ComponentType<T>.Schema is not { } schema)
            throw new InvalidOperationException($"{typeof(T)} is not a component: mark it [Component] for Fluxion.Ecs.Generators to describe");
        else id = ComponentType<T>.IsTag
            ? Register(ComponentType<T>.Name!, schema)
            : Register(ComponentType<T>.Name!, schema, Unsafe.SizeOf<T>(), AlignmentOf<T>());
        if (slot >= _idBySlot.Length) Array.Resize(ref _idBySlot, Math.Max(slot + 1, _idBySlot.Length * 2));
        _idBySlot[slot] = (ushort)(id + 1);
        return id;
    }

    private static int AlignmentOf<T>() where T : unmanaged => Unsafe.SizeOf<AlignmentProbe<T>>() - Unsafe.SizeOf<T>();

    [StructLayout(LayoutKind.Sequential)]
    private struct AlignmentProbe<T> where T : unmanaged
    {
        private byte _first;
        private T _value;
    }

    private ushort InactiveId()
    {
        ushort id;
        EcsException.Check(Native.InactiveId(Core, &id));
        return id;
    }

    /// <summary>The id a name has, or null.</summary>
    public ushort? Find(string name)
    {
        var bytes = Encoding.UTF8.GetBytes(name);
        fixed (byte* text = bytes)
        {
            var id = Native.Find(Core, text, (nuint)bytes.Length);
            return id == 0xFFFF ? null : id;
        }
    }

    /// <summary>How many component types the world knows, twins included.</summary>
    public int ComponentCount => (int)Native.ComponentCount(Core);

    /// <summary>What the world remembers about a component type.</summary>
    public ComponentInfo InfoOf(ushort id)
    {
        Native.ComponentInfo info;
        EcsException.Check(Native.ComponentInfoOf(Core, id, &info));
        return new(Marshal.PtrToStringUTF8((nint)info.Name)!, info.Fingerprint, (int)info.Size, (int)info.Alignment, info.Other, info.Disabled != 0);
    }

    /// <summary>The twin a switched-off component is held under.</summary>
    public ushort DisabledIdOf(ushort id)
    {
        ushort twin;
        EcsException.Check(Native.DisabledIdOf(Core, id, &twin));
        return twin;
    }

    // ---- Entities -----------------------------------------------------------------------------

    /// <summary>A new entity with no components.</summary>
    public EntityId Spawn()
    {
        EntityId e;
        EcsException.Check(Native.Spawn(Core, &e));
        return e;
    }

    /// <summary>A new entity with these components, put straight into its final table: values[i] is the value
    /// of ids[i].</summary>
    public EntityId Spawn(ReadOnlySpan<ushort> ids, ReadOnlySpan<nint> values)
    {
        if (ids.Length != values.Length) throw new ArgumentException("one value for each component");
        EntityId e;
        fixed (ushort* i = ids)
        fixed (nint* v = values)
            EcsException.Check(Native.SpawnWith(Core, i, (void**)v, (nuint)ids.Length, &e));
        return e;
    }

    /// <summary>A new entity with one component.</summary>
    public EntityId Spawn<T1>(T1 a) where T1 : unmanaged => Spawn([Id<T1>()], [(nint)(&a)]);

    /// <summary>A new entity with two components.</summary>
    public EntityId Spawn<T1, T2>(T1 a, T2 b) where T1 : unmanaged where T2 : unmanaged =>
        Spawn([Id<T1>(), Id<T2>()], [(nint)(&a), (nint)(&b)]);

    /// <summary>A new entity with three components.</summary>
    public EntityId Spawn<T1, T2, T3>(T1 a, T2 b, T3 c) where T1 : unmanaged where T2 : unmanaged where T3 : unmanaged =>
        Spawn([Id<T1>(), Id<T2>(), Id<T3>()], [(nint)(&a), (nint)(&b), (nint)(&c)]);

    /// <summary>A new entity with four components.</summary>
    public EntityId Spawn<T1, T2, T3, T4>(T1 a, T2 b, T3 c, T4 d) where T1 : unmanaged where T2 : unmanaged where T3 : unmanaged where T4 : unmanaged =>
        Spawn([Id<T1>(), Id<T2>(), Id<T3>(), Id<T4>()], [(nint)(&a), (nint)(&b), (nint)(&c), (nint)(&d)]);

    /// <summary>Many entities of one shape at once: columns[i] holds the values of ids[i], all of one length
    /// (empty: the values are left zero), and <paramref name="entities"/>, when not empty, gets them.</summary>
    public void SpawnMany(ReadOnlySpan<ushort> ids, ReadOnlySpan<nint> columns, int count, Span<EntityId> entities = default)
    {
        if ((columns.Length != 0 && columns.Length != ids.Length) || (entities.Length != 0 && entities.Length < count) || count < 0)
            throw new ArgumentException("a column for each component, and room for every entity");
        fixed (ushort* i = ids)
        fixed (nint* c = columns)
        fixed (EntityId* e = entities)
            EcsException.Check(Native.SpawnMany(Core, i, columns.Length != 0 ? (void**)c : null, (nuint)ids.Length, (nuint)count, entities.Length != 0 ? e : null));
    }

    /// <summary>As many entities as <paramref name="a"/> has values, each with one of them.</summary>
    public void SpawnMany<T1>(ReadOnlySpan<T1> a, Span<EntityId> entities = default) where T1 : unmanaged
    {
        fixed (T1* pa = a) SpawnMany([Id<T1>()], [(nint)pa], a.Length, entities);
    }

    /// <summary>As many entities as the spans have values, the i-th with a[i] and b[i].</summary>
    public void SpawnMany<T1, T2>(ReadOnlySpan<T1> a, ReadOnlySpan<T2> b, Span<EntityId> entities = default) where T1 : unmanaged where T2 : unmanaged
    {
        if (a.Length != b.Length) throw new ArgumentException("columns of one length");
        fixed (T1* pa = a)
        fixed (T2* pb = b)
            SpawnMany([Id<T1>(), Id<T2>()], [(nint)pa, (nint)pb], a.Length, entities);
    }

    /// <summary>As many entities as the spans have values, the i-th with a[i], b[i] and c[i].</summary>
    public void SpawnMany<T1, T2, T3>(ReadOnlySpan<T1> a, ReadOnlySpan<T2> b, ReadOnlySpan<T3> c, Span<EntityId> entities = default)
        where T1 : unmanaged where T2 : unmanaged where T3 : unmanaged
    {
        if (a.Length != b.Length || a.Length != c.Length) throw new ArgumentException("columns of one length");
        fixed (T1* pa = a)
        fixed (T2* pb = b)
        fixed (T3* pc = c)
            SpawnMany([Id<T1>(), Id<T2>(), Id<T3>()], [(nint)pa, (nint)pb, (nint)pc], a.Length, entities);
    }

    /// <summary>Takes an entity and everything on it out of the world. Gone already: nothing.</summary>
    public void Despawn(EntityId entity) => Native.Despawn(Core, entity);

    /// <summary>Whether the entity is alive.</summary>
    public bool IsAlive(EntityId entity) => Native.IsAlive(Core, entity);

    /// <summary>Alive and not switched off.</summary>
    public bool IsActive(EntityId entity) => Native.IsActive(Core, entity);

    /// <summary>How many entities are alive.</summary>
    public long Count => (long)Native.Count(Core);

    /// <summary>Moves on every spawn, despawn, and component added or taken off; not when a value is written.</summary>
    public ulong Structure => Native.Structure(Core);

    /// <summary>Puts <paramref name="value"/> on the entity; one it has already is overwritten where it is.</summary>
    public void Add<T>(EntityId entity, T value) where T : unmanaged => EcsException.Check(Native.Add(Core, entity, Id<T>(), &value));

    /// <summary>Takes a component off, switched on or off. One it has not got: nothing.</summary>
    public void Remove<T>(EntityId entity) where T : unmanaged => EcsException.Check(Native.Remove(Core, entity, Id<T>()));

    /// <summary>Switches a component off (invisible to Get, Has and queries) or back on, the value it was.</summary>
    public void SetEnabled<T>(EntityId entity, bool on) where T : unmanaged => EcsException.Check(Native.SetEnabled(Core, entity, Id<T>(), on));

    /// <summary>Whether the entity has the component switched off.</summary>
    public bool IsDisabled<T>(EntityId entity) where T : unmanaged => Native.IsDisabled(Core, entity, Id<T>());

    /// <summary>Whether the entity has the component, switched on.</summary>
    public bool Has<T>(EntityId entity) where T : unmanaged => Native.Get(Core, entity, Id<T>()) != null;

    /// <summary>The component on the entity, to read or write in place; good until the next structural change.
    /// Throws when it has none (or has it switched off).</summary>
    public ref T Get<T>(EntityId entity) where T : unmanaged
    {
        ref var found = ref Find<T>(entity);
        if (Unsafe.IsNullRef(ref found)) throw new KeyNotFoundException($"{entity} has no {typeof(T).Name}");
        return ref found;
    }

    /// <summary><see cref="Get{T}"/>, or a null reference (<see cref="Unsafe.IsNullRef{T}(ref readonly T)"/>) when it
    /// has none.</summary>
    public ref T Find<T>(EntityId entity) where T : unmanaged => ref Unsafe.AsRef<T>(Native.Get(Core, entity, Id<T>()));

    /// <summary><see cref="Find{T}"/>, finding one switched off too.</summary>
    public ref T FindEvenDisabled<T>(EntityId entity) where T : unmanaged => ref Unsafe.AsRef<T>(Native.GetEvenDisabled(Core, entity, Id<T>()));

    // ---- Queries ------------------------------------------------------------------------------

    /// <summary>Every table with all of <paramref name="ids"/>; <paramref name="all"/> visits entities switched
    /// off too.</summary>
    public Query Query(scoped ReadOnlySpan<ushort> ids, bool all = false) => new(this, ids, all);

    /// <summary>Everything with <typeparamref name="T1"/>.</summary>
    public Query Query<T1>(bool all = false) where T1 : unmanaged => new(this, [Id<T1>()], all);

    /// <summary>Everything with both.</summary>
    public Query Query<T1, T2>(bool all = false) where T1 : unmanaged where T2 : unmanaged => new(this, [Id<T1>(), Id<T2>()], all);

    /// <summary>Everything with all three.</summary>
    public Query Query<T1, T2, T3>(bool all = false) where T1 : unmanaged where T2 : unmanaged where T3 : unmanaged =>
        new(this, [Id<T1>(), Id<T2>(), Id<T3>()], all);

    /// <summary>Everything with all four.</summary>
    public Query Query<T1, T2, T3, T4>(bool all = false) where T1 : unmanaged where T2 : unmanaged where T3 : unmanaged where T4 : unmanaged =>
        new(this, [Id<T1>(), Id<T2>(), Id<T3>(), Id<T4>()], all);

    /// <summary>A query to keep in a field, over every table with all of <paramref name="ids"/>.</summary>
    public PreparedQuery Prepare(scoped ReadOnlySpan<ushort> ids, bool all = false) => new(this, ids, all);

    /// <summary>A query to keep in a field, over everything with <typeparamref name="T1"/>.</summary>
    public PreparedQuery Prepare<T1>(bool all = false) where T1 : unmanaged => new(this, [Id<T1>()], all);

    /// <summary>A query to keep in a field, over everything with both.</summary>
    public PreparedQuery Prepare<T1, T2>(bool all = false) where T1 : unmanaged where T2 : unmanaged => new(this, [Id<T1>(), Id<T2>()], all);

    /// <summary>A query to keep in a field, over everything with all three.</summary>
    public PreparedQuery Prepare<T1, T2, T3>(bool all = false) where T1 : unmanaged where T2 : unmanaged where T3 : unmanaged =>
        new(this, [Id<T1>(), Id<T2>(), Id<T3>()], all);

    /// <summary>A query to keep in a field, over everything with all four.</summary>
    public PreparedQuery Prepare<T1, T2, T3, T4>(bool all = false) where T1 : unmanaged where T2 : unmanaged where T3 : unmanaged where T4 : unmanaged =>
        new(this, [Id<T1>(), Id<T2>(), Id<T3>(), Id<T4>()], all);

    // ---- Tables -------------------------------------------------------------------------------

    /// <summary>Every set of components any entity has had.</summary>
    public int ArchetypeCount => (int)Native.ArchetypeCount(Core);

    /// <summary>The entities of table <paramref name="archetype"/>, from 0 to <see cref="ArchetypeCount"/>, in their
    /// rows: every living entity is in one table, so the tables together are the whole world. Good until the world
    /// next changes shape.</summary>
    public ReadOnlySpan<EntityId> EntitiesIn(int archetype)
    {
        var info = ArchetypeInfoOf(archetype);
        return new(info.Entities, (int)info.Count);
    }

    /// <summary>The components every entity of table <paramref name="archetype"/> has.</summary>
    public ReadOnlySpan<ushort> ComponentsOf(int archetype)
    {
        var info = ArchetypeInfoOf(archetype);
        return new(info.Ids, (int)info.IdCount);
    }

    private Native.ArchetypeInfo ArchetypeInfoOf(int archetype)
    {
        Native.ArchetypeInfo info;
        EcsException.Check(Native.ArchetypeInfoOf(Core, (uint)archetype, &info));
        return info;
    }

    /// <summary>How much the world holds.</summary>
    public WorldStats Stats
    {
        get
        {
            Native.Stats s;
            Native.StatsOf(Core, &s);
            return new((long)s.Entities, (long)s.Archetypes, (long)s.Components, (long)s.ColumnBytes);
        }
    }

    // ---- Saving -------------------------------------------------------------------------------

    /// <summary>The world written down: the same bytes the Zig library writes for the same world.</summary>
    public byte[] Save()
    {
        byte* bytes;
        nuint length;
        EcsException.Check(Native.Save(Core, &bytes, &length));
        try { return new ReadOnlySpan<byte>(bytes, checked((int)length)).ToArray(); }
        finally { Native.Free(bytes); }
    }

    /// <summary>Reads a world into this one, which is empty and knows its components (<see cref="Id{T}"/> or
    /// <see cref="Register"/>): entities are made anew, and every entity inside a component rewritten to match.</summary>
    public void Load(ReadOnlySpan<byte> bytes)
    {
        fixed (byte* b = bytes) EcsException.Check(Native.Load(Core, b, (nuint)bytes.Length));
    }
}
