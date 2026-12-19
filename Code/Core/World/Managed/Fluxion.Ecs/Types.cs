// SPDX-License-Identifier: MIT OR Apache-2.0
namespace Fluxion.Ecs;

/// <summary>What a call into the C core reports. The numbers are the C ABI's.</summary>
public enum EcsStatus
{
    /// <summary>It worked.</summary>
    Ok = 0,
    /// <summary>The world's memory could not be had.</summary>
    OutOfMemory = 1,
    /// <summary>More component types than one world may know (1024).</summary>
    TooManyComponents = 2,
    /// <summary>The entity is not alive.</summary>
    NoSuchEntity = 3,
    /// <summary>A type that describes what a component may not be, a size that is not the type's, a component the
    /// world never gave, the same component twice in one set.</summary>
    InvalidArgument = 4,
    /// <summary>The bytes are not a saved world.</summary>
    NotAWorld = 5,
    /// <summary>A save of a version this build cannot read.</summary>
    UnsupportedVersion = 6,
    /// <summary>A component of this name has a different type here than in the save.</summary>
    ComponentChanged = 7,
    /// <summary>The save has a component this world has not registered.</summary>
    UnknownComponent = 8,
    /// <summary>The save says something that cannot be true of itself.</summary>
    Corrupt = 9,
}

/// <summary>A call into the world failed.</summary>
public sealed class EcsException(EcsStatus status) : Exception(status switch
{
    EcsStatus.OutOfMemory => "out of memory",
    EcsStatus.TooManyComponents => "more component types than one world may know",
    EcsStatus.NoSuchEntity => "the entity is not alive",
    EcsStatus.InvalidArgument => "invalid argument",
    EcsStatus.NotAWorld => "not a saved world",
    EcsStatus.UnsupportedVersion => "a save of a version this build cannot read",
    EcsStatus.ComponentChanged => "a component's type is not the one it was saved with",
    EcsStatus.UnknownComponent => "the save has a component this world does not know",
    EcsStatus.Corrupt => "the save is corrupt",
    _ => $"fluxion_ecs status {(int)status}",
})
{
    /// <summary>The core's status.</summary>
    public EcsStatus Status { get; } = status;

    internal static void Check(EcsStatus status)
    {
        if (status != EcsStatus.Ok) throw new EcsException(status);
    }
}

/// <summary>An entity: an index and a generation, so a handle to one that died reads as dead for ever. The
/// default value is no entity; a component field of this type is rewritten when a world is loaded.</summary>
public readonly record struct EntityId(ulong Value)
{
    /// <summary>No entity.</summary>
    public static EntityId None => default;

    /// <summary>Whether this is no entity.</summary>
    public bool IsNone => Value == 0;

    /// <summary>The slot it lives in.</summary>
    public uint Index => (uint)Value;

    /// <summary>Which life of that slot it is.</summary>
    public uint Generation => (uint)(Value >> 32);
}

/// <summary>What an entity switched off has on it, for every query to pass over. <see cref="Itself"/> says it
/// was switched off itself rather than for being part of something switched off.</summary>
[Component(Name = "World.Inactive", SnakeCaseFields = true)]
public struct Inactive
{
    /// <summary>Switched off itself.</summary>
    public bool Itself;
}

/// <summary>What the world remembers about a component type.</summary>
public readonly record struct ComponentInfo(string Name, ulong Fingerprint, int Size, int Alignment, ushort Other, bool Disabled);

/// <summary>How much a world holds.</summary>
public readonly record struct WorldStats(long Entities, long Archetypes, long Components, long ColumnBytes);

/// <summary>Makes a struct a component: Fluxion.Ecs.Generators describes it from its fields at compile time, its
/// name the full type name unless <see cref="Name"/> gives one.</summary>
[AttributeUsage(AttributeTargets.Struct)]
public sealed class ComponentAttribute : Attribute
{
    /// <summary>What a save is keyed on: unique in the program, stable across runs.</summary>
    public string? Name { get; init; }

    /// <summary>Fields saved as <c>angular_velocity</c> for <c>AngularVelocity</c>: C# names over a save that other
    /// languages wrote.</summary>
    public bool SnakeCaseFields { get; init; }
}

/// <summary>
/// The names a field is saved under. One name renames the field. Several flatten a field whose type is a struct of
/// that many fields of one type into those fields, as a save other languages wrote lays them out:
/// <code>
/// [SavedAs("x", "y")] public Vector2 Position;   // saved as x:f32, y:f32
/// </code>
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
public sealed class SavedAsAttribute(params string[] names) : Attribute
{
    /// <summary>The saved names, in order.</summary>
    public IReadOnlyList<string> Names { get; } = names;
}

/// <summary>Where Fluxion.Ecs.Generators hands over each [Component]'s name and type, worked out at compile time,
/// before the program's first line runs.</summary>
public static class ComponentSchemas
{
    /// <summary>The name and type of <typeparamref name="T"/>; the generator calls this.</summary>
    public static void Add<T>(string name, SchemaType type) where T : unmanaged
    {
        Registered<T>.Name = name;
        Registered<T>.Type = type;
    }

    /// <summary>What the generator gave for <typeparamref name="T"/>, if it gave anything.</summary>
    public static bool TryGet<T>(out string name, out SchemaType type) where T : unmanaged
    {
        name = Registered<T>.Name!;
        type = Registered<T>.Type!;
        return Registered<T>.Type != null;
    }

    private static class Registered<T> where T : unmanaged
    {
        internal static string? Name;
        internal static SchemaType? Type;
    }
}
