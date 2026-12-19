// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Fluxion.Ecs;

/// <summary>The C core's API, as Code/Core/World/fluxion_ecs.h declares it, and the scheduler the same library
/// carries (fluxion_jobs.h). The calls that only read, return at once and never call back skip the GC transition,
/// which would cost more than they do.</summary>
internal static unsafe partial class Native
{
    private const string Library = "fluxion_ecs";

    internal const uint AbiVersion = 3;
    internal const int MaxTerms = 16;
    internal const uint QueryAll = 1;

    /// <summary>fx_ecs_type: one node of a component's type.</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct Type
    {
        internal SchemaKind Kind;
        internal uint Bits;
        internal byte SignedTag;
        internal uint Count;
        internal Type* Element;
        internal byte** Members;
        internal Field* Fields;
    }

    /// <summary>fx_ecs_field: one field of a struct.</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct Field
    {
        internal byte* Name;
        internal Type* Type;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ComponentDesc
    {
        internal byte* Name;
        internal Type* Type;
        internal nuint Size, Alignment;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ComponentInfo
    {
        internal byte* Name;
        internal ulong Fingerprint;
        internal uint Size, Alignment;
        internal ushort Other;
        internal byte Disabled;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Query
    {
        internal void* World;
        internal uint Count, At;
        internal fixed ushort Ids[MaxTerms];
        internal ushort Skip;
        internal fixed uint Strides[MaxTerms];
    }

    [InlineArray(MaxTerms)]
    internal struct Columns
    {
        private nint _first;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Chunk
    {
        internal EntityId* Entities;
        internal nuint Count;
        internal Columns Columns;
        internal uint Archetype;
        internal nuint First;
    }

    /// <summary>fx_ecs_slot: an entity's slot.</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct Slot
    {
        internal uint Generation;
        internal uint Occupied;
        internal uint Row;
        internal uint Table;
    }

    /// <summary>fx_ecs_column: a table's column.</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct Column
    {
        internal byte* Bytes;
        internal uint Stride;
        internal uint Alignment;
    }

    /// <summary>fx_ecs_view: the world's own fields that are read in place rather than asked for.</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct View
    {
        internal Slot* Slots;
        internal nuint SlotCount;
        internal byte* Tables;
        internal nuint Live;
        internal ulong Structure;
        internal uint TableSize;
    }

    /// <summary>fx_ecs_table_head: how every table starts.</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct TableHead
    {
        internal ushort* Ids;
        internal uint IdCount;
        internal Column* Columns;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ArchetypeInfo
    {
        internal ushort* Ids;
        internal uint IdCount;
        internal EntityId* Entities;
        internal nuint Count;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Stats
    {
        internal nuint Entities, Archetypes, Components, ColumnBytes;
    }

    [LibraryImport(Library, EntryPoint = "fx_ecs_abi_version")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint AbiVersionOf();

    [LibraryImport(Library, EntryPoint = "fx_ecs_world_create")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus WorldCreate(void** world);

    [LibraryImport(Library, EntryPoint = "fx_ecs_world_destroy")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void WorldDestroy(void* world);

    [LibraryImport(Library, EntryPoint = "fx_ecs_register")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus Register(void* world, ComponentDesc* desc, ushort* id);

    [LibraryImport(Library, EntryPoint = "fx_ecs_find")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ushort Find(void* world, byte* name, nuint length);

    [LibraryImport(Library, EntryPoint = "fx_ecs_component_count")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint ComponentCount(void* world);

    [LibraryImport(Library, EntryPoint = "fx_ecs_component_info_of")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus ComponentInfoOf(void* world, ushort id, ComponentInfo* info);

    [LibraryImport(Library, EntryPoint = "fx_ecs_inactive_id")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus InactiveId(void* world, ushort* id);

    [LibraryImport(Library, EntryPoint = "fx_ecs_disabled_id_of")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus DisabledIdOf(void* world, ushort id, ushort* twin);

    [LibraryImport(Library, EntryPoint = "fx_ecs_spawn")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus Spawn(void* world, EntityId* entity);

    [LibraryImport(Library, EntryPoint = "fx_ecs_spawn_with")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus SpawnWith(void* world, ushort* ids, void** values, nuint count, EntityId* entity);

    [LibraryImport(Library, EntryPoint = "fx_ecs_spawn_many")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus SpawnMany(void* world, ushort* ids, void** columns, nuint count, nuint n, EntityId* entities);

    [LibraryImport(Library, EntryPoint = "fx_ecs_despawn")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Despawn(void* world, EntityId entity);

    [LibraryImport(Library, EntryPoint = "fx_ecs_add")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus Add(void* world, EntityId entity, ushort id, void* value);

    [LibraryImport(Library, EntryPoint = "fx_ecs_remove")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus Remove(void* world, EntityId entity, ushort id);

    [LibraryImport(Library, EntryPoint = "fx_ecs_set_enabled")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus SetEnabled(void* world, EntityId entity, ushort id, [MarshalAs(UnmanagedType.U1)] bool on);

    [LibraryImport(Library, EntryPoint = "fx_ecs_is_disabled")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    [return: MarshalAs(UnmanagedType.U1)]
    internal static partial bool IsDisabled(void* world, EntityId entity, ushort id);

    [LibraryImport(Library, EntryPoint = "fx_ecs_view_of")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial View* ViewOf(void* world);

    [LibraryImport(Library, EntryPoint = "fx_ecs_get_even_disabled")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void* GetEvenDisabled(void* world, EntityId entity, ushort id);

    [LibraryImport(Library, EntryPoint = "fx_ecs_query_init")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus QueryInit(void* world, ushort* ids, nuint count, uint flags, Query* query);

    [LibraryImport(Library, EntryPoint = "fx_ecs_query_next")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    [return: MarshalAs(UnmanagedType.U1)]
    internal static partial bool QueryNext(Query* query, Chunk* chunk);

    [LibraryImport(Library, EntryPoint = "fx_ecs_query_count")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial nuint QueryCount(Query* query);

    [LibraryImport(Library, EntryPoint = "fx_ecs_chunk_optional")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void* ChunkOptional(void* world, Chunk* chunk, ushort id);

    [LibraryImport(Library, EntryPoint = "fx_ecs_each")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus Each(Query* query, void* jobs, nuint grain, delegate* unmanaged[Cdecl]<void*, Chunk*, void> fn, void* context);

    [LibraryImport(Library, EntryPoint = "fx_ecs_archetype_count")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint ArchetypeCount(void* world);

    [LibraryImport(Library, EntryPoint = "fx_ecs_archetype_info_of")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus ArchetypeInfoOf(void* world, uint archetype, ArchetypeInfo* info);

    [LibraryImport(Library, EntryPoint = "fx_ecs_stats_of")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void StatsOf(void* world, Stats* stats);

    [LibraryImport(Library, EntryPoint = "fx_ecs_save")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus Save(void* world, byte** bytes, nuint* length);

    [LibraryImport(Library, EntryPoint = "fx_ecs_free")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Free(void* bytes);

    [LibraryImport(Library, EntryPoint = "fx_ecs_load")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial EcsStatus Load(void* world, byte* bytes, nuint length);

    // The scheduler fx_ecs_each runs on, from the same library.

    [StructLayout(LayoutKind.Sequential)]
    internal struct JobOptions
    {
        internal uint Workers, Capacity, Edges, Flags, SpinUs, Reserved;
        internal nuint StackSize;
        internal void* Alloc, FreeFn, Context;
    }

    [LibraryImport(Library, EntryPoint = "fx_jobs_options_init")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void JobOptionsInit(JobOptions* options);

    [LibraryImport(Library, EntryPoint = "fx_jobs_create")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int JobsCreate(JobOptions* options, void** jobs);

    [LibraryImport(Library, EntryPoint = "fx_jobs_destroy")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void JobsDestroy(void* jobs);

    [LibraryImport(Library, EntryPoint = "fx_jobs_worker_count")]
    [SuppressGCTransition]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint JobsWorkerCount(void* jobs);
}
