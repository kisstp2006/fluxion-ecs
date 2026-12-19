// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.InteropServices;
using System.Text;

namespace Fluxion.Ecs;

/// <summary>What a <see cref="SchemaType"/> is. The numbers are the C ABI's (fx_ecs_kind).</summary>
public enum SchemaKind
{
    /// <summary>One byte, 0 or 1.</summary>
    Bool = 0,
    /// <summary>An unsigned integer <see cref="SchemaType.Bits"/> wide, in the smallest of 1, 2, 4, 8 or 16 bytes it fits.</summary>
    UInt = 1,
    /// <summary>A signed integer, laid out as <see cref="UInt"/> is.</summary>
    Int = 2,
    /// <summary>A float of 16, 32 or 64 bits.</summary>
    Float = 3,
    /// <summary>An <see cref="Ecs.EntityId"/>, rewritten when a world is loaded.</summary>
    Entity = 4,
    /// <summary>A tag below the number of members, which are worth 0, 1, 2...</summary>
    Enum = 5,
    /// <summary><see cref="SchemaType.Length"/> elements, one after another.</summary>
    Array = 6,
    /// <summary>Fields in order, each at the next multiple of its alignment.</summary>
    Struct = 7,
}

/// <summary>One field of a struct: its name in a save and its type.</summary>
public readonly record struct SchemaField(string Name, SchemaType Type);

/// <summary>
/// What a component's bytes are: plain data, a tree of these with a struct at its root. A save writes and checks
/// this, and entities inside a component are found by it. Fluxion.Ecs.Generators writes one for every
/// <see cref="ComponentAttribute"/> struct at compile time; the world's core checks it when it is registered.
/// </summary>
public sealed class SchemaType
{
    private SchemaType(SchemaKind kind, int bits = 0, bool signedTag = false, int length = 0, SchemaType? element = null,
                       string[]? members = null, SchemaField[]? fields = null)
    {
        Kind = kind;
        Bits = bits;
        SignedTag = signedTag;
        Length = length;
        Element = element;
        Members = members ?? [];
        Fields = fields ?? [];
    }

    /// <summary>What it is.</summary>
    public SchemaKind Kind { get; }

    /// <summary>An integer's width, a float's, an enum tag's.</summary>
    public int Bits { get; }

    /// <summary>An enum whose tag is signed.</summary>
    public bool SignedTag { get; }

    /// <summary>An array's number of elements.</summary>
    public int Length { get; }

    /// <summary>An array's element.</summary>
    public SchemaType? Element { get; }

    /// <summary>An enum's member names, worth 0, 1, 2...</summary>
    public IReadOnlyList<string> Members { get; }

    /// <summary>A struct's fields, in order.</summary>
    public IReadOnlyList<SchemaField> Fields { get; }

    /// <summary>A struct of no fields: a tag, in no bytes, though C# gives it one.</summary>
    public bool IsTag => Kind == SchemaKind.Struct && Fields.Count == 0;

    /// <summary>One byte, 0 or 1.</summary>
    public static SchemaType Bool { get; } = new(SchemaKind.Bool);

    /// <summary>An <see cref="Ecs.EntityId"/>.</summary>
    public static SchemaType Entity { get; } = new(SchemaKind.Entity);

    /// <summary>An unsigned integer of 1 to 128 bits.</summary>
    public static SchemaType UInt(int bits) => new(SchemaKind.UInt, bits);

    /// <summary>A signed integer of 1 to 128 bits.</summary>
    public static SchemaType Int(int bits) => new(SchemaKind.Int, bits);

    /// <summary>A float of 16, 32 or 64 bits.</summary>
    public static SchemaType Float(int bits) => new(SchemaKind.Float, bits);

    /// <summary>An enum with a tag <paramref name="bits"/> wide and these members, worth 0, 1, 2...</summary>
    public static SchemaType Enum(int bits, bool signedTag, params string[] members) =>
        new(SchemaKind.Enum, bits, signedTag, members: [.. members]);

    /// <summary><paramref name="length"/> of <paramref name="element"/>, one after another.</summary>
    public static SchemaType Array(int length, SchemaType element) => new(SchemaKind.Array, length: length, element: element);

    /// <summary>A struct of these fields, in order.</summary>
    public static SchemaType Struct(params SchemaField[] fields) => new(SchemaKind.Struct, fields: [.. fields]);
}

/// <summary>A component type's name and type, as Fluxion.Ecs.Generators handed them over.</summary>
internal static class ComponentType<T> where T : unmanaged
{
    internal static readonly string? Name;
    internal static readonly SchemaType? Schema;
    internal static readonly bool IsTag;

    static ComponentType()
    {
        if (!ComponentSchemas.TryGet<T>(out var name, out var schema)) return;
        (Name, Schema, IsTag) = (name, schema, schema.IsTag);
    }
}

/// <summary>
/// A <see cref="SchemaType"/> laid out as the C core reads it, in one block of native memory: the nodes, then the
/// fields, then the member names' pointers, then the names. Lives for the one call that registers it.
/// </summary>
internal sealed unsafe class NativeSchema : IDisposable
{
    private byte* _block;
    private Native.Type* _nextType;
    private Native.Field* _nextField;
    private byte** _nextMember;
    private byte* _nextText;

    internal NativeSchema(SchemaType schema)
    {
        int types = 0, fields = 0, members = 0, textBytes = 0;
        Count(schema, ref types, ref fields, ref members, ref textBytes);
        var typeBytes = types * sizeof(Native.Type);
        var fieldBytes = fields * sizeof(Native.Field);
        var memberBytes = members * sizeof(byte*);
        _block = (byte*)NativeMemory.AllocZeroed((nuint)(typeBytes + fieldBytes + memberBytes + textBytes));
        _nextType = (Native.Type*)_block;
        _nextField = (Native.Field*)(_block + typeBytes);
        _nextMember = (byte**)(_block + typeBytes + fieldBytes);
        _nextText = _block + typeBytes + fieldBytes + memberBytes;
        Root = Write(schema);
    }

    /// <summary>The tree's root, for fx_ecs_component_desc.</summary>
    internal Native.Type* Root { get; }

    public void Dispose()
    {
        NativeMemory.Free(_block);
        _block = null;
    }

    private static void Count(SchemaType type, ref int types, ref int fields, ref int members, ref int textBytes)
    {
        types++;
        if (type.Element is { } element) Count(element, ref types, ref fields, ref members, ref textBytes);
        foreach (var member in type.Members)
        {
            members++;
            textBytes += Encoding.UTF8.GetByteCount(member) + 1;
        }
        foreach (var field in type.Fields)
        {
            fields++;
            textBytes += Encoding.UTF8.GetByteCount(field.Name) + 1;
            Count(field.Type, ref types, ref fields, ref members, ref textBytes);
        }
    }

    private Native.Type* Write(SchemaType type)
    {
        var node = _nextType++;
        *node = new Native.Type
        {
            Kind = type.Kind, Bits = (uint)type.Bits, SignedTag = type.SignedTag ? (byte)1 : (byte)0,
            Count = (uint)(type.Kind switch
            {
                SchemaKind.Array => type.Length,
                SchemaKind.Enum => type.Members.Count,
                SchemaKind.Struct => type.Fields.Count,
                _ => 0,
            }),
        };
        if (type.Element is { } element) node->Element = Write(element);
        if (type.Members.Count > 0)
        {
            node->Members = _nextMember;
            foreach (var member in type.Members) *_nextMember++ = Text(member);
        }
        if (type.Fields.Count > 0)
        {
            // The fields lie side by side; a field's own type may add more after them.
            var first = _nextField;
            _nextField += type.Fields.Count;
            node->Fields = first;
            for (var index = 0; index < type.Fields.Count; index++)
                first[index] = new Native.Field { Name = Text(type.Fields[index].Name), Type = Write(type.Fields[index].Type) };
        }
        return node;
    }

    /// <summary>The text, nul-terminated, in the block.</summary>
    private byte* Text(string text)
    {
        var start = _nextText;
        var length = Encoding.UTF8.GetByteCount(text);
        Encoding.UTF8.GetBytes(text, new Span<byte>(start, length));
        start[length] = 0;
        _nextText += length + 1;
        return start;
    }
}
