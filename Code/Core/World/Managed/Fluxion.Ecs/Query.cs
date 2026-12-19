// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Fluxion.Ecs;

/// <summary>A walk over every table that has all of a set of components, whatever else it has: one pass, on the
/// stack, while the world does not change shape.</summary>
public unsafe ref struct Query
{
    private readonly World _world;
    private Native.Query _core;

    internal Query(World world, scoped ReadOnlySpan<ushort> ids, bool all) : this(world, Start(world, ids, all)) { }

    internal Query(World world, Native.Query core)
    {
        _world = world;
        _core = core;
    }

    /// <summary>A walk from the first table: what a pass copies to start from.</summary>
    internal static Native.Query Start(World world, scoped ReadOnlySpan<ushort> ids, bool all)
    {
        Native.Query core;
        fixed (ushort* i = ids)
            EcsException.Check(Native.QueryInit(world.Core, i, (nuint)ids.Length, all ? Native.QueryAll : 0, &core));
        return core;
    }

    /// <summary>How many entities it matches: no pass over the rows.</summary>
    public long Count()
    {
        var copy = _core;
        return (long)Native.QueryCount(&copy);
    }

    /// <summary>Its chunks, one table each.</summary>
    public readonly Enumerator GetEnumerator() => new(_world, _core);

    /// <summary>The chunks one after another.</summary>
    public ref struct Enumerator
    {
        private readonly World _world;
        private Native.Query _core;
        private Native.Chunk _chunk;

        internal Enumerator(World world, Native.Query core)
        {
            _world = world;
            _core = core;
            _chunk = default;
        }

        /// <summary>Moves to the next table with something in it.</summary>
        public bool MoveNext()
        {
            // A ref struct lives on the stack, so its fields do not move.
            return Native.QueryNext((Native.Query*)Unsafe.AsPointer(ref _core), (Native.Chunk*)Unsafe.AsPointer(ref _chunk));
        }

        /// <summary>The table moved to.</summary>
        public readonly Chunk Current => new(_world, _chunk);
    }

    /// <summary>
    /// <paramref name="action"/> over every chunk, at most <paramref name="grain"/> rows each (0: 1024), on
    /// <paramref name="scheduler"/>'s workers and this thread, or on this thread in order when it is null. Chunks do
    /// not overlap, so nothing locks; the action must not change the world's shape. An exception from it comes out
    /// here once every chunk has run.
    /// </summary>
    public void Each(Scheduler? scheduler, int grain, ChunkAction action)
    {
        ArgumentNullException.ThrowIfNull(action);
        var state = new EachState(_world, action);
        var handle = GCHandle.Alloc(state);
        try
        {
            var copy = _core;
            EcsException.Check(Native.Each(&copy, scheduler is null ? null : scheduler.Core, (nuint)grain, &Run, (void*)GCHandle.ToIntPtr(handle)));
        }
        finally { handle.Free(); }
        if (state.Fault is { } fault) throw new AggregateException(fault);
    }

    private sealed class EachState(World world, ChunkAction action)
    {
        internal readonly World World = world;
        internal readonly ChunkAction Action = action;
        internal Exception? Fault;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void Run(void* context, Native.Chunk* chunk)
    {
        var state = (EachState)GCHandle.FromIntPtr((nint)context).Target!;
        try { state.Action(new Chunk(state.World, *chunk)); }
        catch (Exception e) { Interlocked.CompareExchange(ref state.Fault, e, null); }
    }
}

/// <summary>Work over one chunk of a query.</summary>
public delegate void ChunkAction(Chunk chunk);

/// <summary>A query kept in a field: its components' ids are looked up once, and each pass starts from a copy of
/// them on the stack, with nothing to find and nothing allocated. It sees the tables made after it too.
/// <code>
/// var moving = world.Prepare&lt;Position, Velocity&gt;();
/// // every frame:
/// foreach (var chunk in moving) { ... }
/// </code></summary>
public sealed unsafe class PreparedQuery
{
    private readonly World _world;
    private readonly Native.Query _start;

    internal PreparedQuery(World world, scoped ReadOnlySpan<ushort> ids, bool all)
    {
        _world = world;
        _start = Query.Start(world, ids, all);
    }

    /// <summary>The world it walks.</summary>
    public World World => _world;

    /// <summary>A pass over it, as <see cref="Ecs.World.Query(ReadOnlySpan{ushort}, bool)"/> makes one.</summary>
    public Query Pass()
    {
        _ = _world.Core;
        return new(_world, _start);
    }

    /// <summary>Its chunks, one table each.</summary>
    public Query.Enumerator GetEnumerator() => Pass().GetEnumerator();

    /// <summary>How many entities it matches: no pass over the rows.</summary>
    public long Count() => Pass().Count();

    /// <summary><see cref="Query.Each"/> over a pass.</summary>
    public void Each(Scheduler? scheduler, int grain, ChunkAction action) => Pass().Each(scheduler, grain, action);
}

/// <summary>Rows of one table that have every component the query asks for, lined up with
/// <see cref="Entities"/>.</summary>
public readonly unsafe ref struct Chunk
{
    private readonly World _world;
    private readonly Native.Chunk _core;

    internal Chunk(World world, Native.Chunk core)
    {
        _world = world;
        _core = core;
    }

    /// <summary>How many rows.</summary>
    public int Length => (int)_core.Count;

    /// <summary>The entities, row by row.</summary>
    public ReadOnlySpan<EntityId> Entities => new(_core.Entities, (int)_core.Count);

    /// <summary>The values of the query's <paramref name="term"/>-th component, which must be a
    /// <typeparamref name="T"/> with fields.</summary>
    public Span<T> Column<T>(int term) where T : unmanaged
    {
        if ((uint)term >= Native.MaxTerms || _core.Columns[term] == 0) throw new ArgumentOutOfRangeException(nameof(term));
        if (ComponentType<T>.IsTag) throw new InvalidOperationException($"{typeof(T).Name} is a tag: it has no values");
        return new((void*)_core.Columns[term], (int)_core.Count);
    }

    /// <summary>The values of a component the query does not ask for, where this table has it; empty where not.</summary>
    public Span<T> Optional<T>() where T : unmanaged
    {
        if (ComponentType<T>.IsTag) throw new InvalidOperationException($"{typeof(T).Name} is a tag: it has no values");
        var core = _core;
        var at = Native.ChunkOptional(_world.Core, &core, _world.Id<T>());
        return at == null ? default : new(at, (int)_core.Count);
    }
}

/// <summary>A Fluxion Jobs scheduler from the same library, for <see cref="Query.Each"/> to spread chunks over.</summary>
public sealed unsafe class Scheduler : IDisposable
{
    private void* _core;

    /// <summary>A scheduler with <paramref name="workers"/> threads: null for one fewer than the CPUs, 0 for
    /// none (the caller runs every chunk).</summary>
    public Scheduler(int? workers = null)
    {
        Native.JobOptions options;
        Native.JobOptionsInit(&options);
        if (workers is { } count) options.Workers = (uint)count;
        void* core;
        if (Native.JobsCreate(&options, &core) != 0) throw new EcsException(EcsStatus.OutOfMemory);
        _core = core;
    }

    internal void* Core => _core != null ? _core : throw new ObjectDisposedException(nameof(Scheduler));

    /// <summary>The worker threads.</summary>
    public int WorkerCount => (int)Native.JobsWorkerCount(Core);

    /// <summary>Stops the workers and gives the scheduler back.</summary>
    public void Dispose()
    {
        if (_core == null) return;
        Native.JobsDestroy(_core);
        _core = null;
    }
}
