// SPDX-License-Identifier: BSL-1.0
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace Fluxion.Ecs;

/// <summary>A component type's name and schema, worked out once per type: the <see cref="ComponentAttribute"/>'s
/// where it has one, otherwise the full type name and the fields in order.</summary>
internal static class ComponentType<T> where T : unmanaged
{
    internal static readonly string Name;
    internal static readonly string Schema;
    /// <summary>No fields: a tag, in no bytes, though C# gives it one.</summary>
    internal static readonly bool IsTag;

    static ComponentType()
    {
        var given = typeof(T).GetCustomAttribute<ComponentAttribute>();
        Name = given?.Name ?? typeof(T).FullName!.Replace('+', '.');
        Schema = given?.Schema ?? Schemas.Of(typeof(T));
        IsTag = Schema == "struct{}";
    }
}

/// <summary>Fluxion Data's description of a struct, laid out as C lays it out, which is how C# lays out a
/// sequential struct of these fields.</summary>
internal static class Schemas
{
    internal static string Of(Type type)
    {
        var text = new StringBuilder();
        Write(text, type, 0);
        return text.ToString();
    }

    private static readonly Dictionary<Type, string> Scalars = new()
    {
        [typeof(bool)] = "bool", [typeof(byte)] = "u8", [typeof(sbyte)] = "i8", [typeof(ushort)] = "u16", [typeof(short)] = "i16",
        [typeof(char)] = "u16", [typeof(uint)] = "u32", [typeof(int)] = "i32", [typeof(ulong)] = "u64", [typeof(long)] = "i64",
        [typeof(UInt128)] = "u128", [typeof(Int128)] = "i128", [typeof(Half)] = "f16", [typeof(float)] = "f32", [typeof(double)] = "f64",
        [typeof(Entity)] = "entity",
    };

    private static void Write(StringBuilder text, Type type, int depth)
    {
        if (depth > 32) throw new NotSupportedException($"{type} nests too deeply to be a component");
        if (Scalars.TryGetValue(type, out var scalar))
        {
            text.Append(scalar);
            return;
        }
        if (type.IsEnum)
        {
            // Members are 0, 1, 2... in the format, so the enum must be too.
            var values = Enum.GetValuesAsUnderlyingType(type);
            var names = Enum.GetNames(type);
            for (var i = 0; i < values.Length; i++)
                if (Convert.ToInt64(values.GetValue(i)) != i)
                    throw new NotSupportedException($"{type}'s members must be 0, 1, 2... to be a component's");
            text.Append("enum(").Append(Scalars[Enum.GetUnderlyingType(type)]).Append("){").AppendJoin(',', names).Append('}');
            return;
        }
        if (type.GetCustomAttribute<InlineArrayAttribute>() is { } inline)
        {
            text.Append('[').Append(inline.Length).Append(']');
            Write(text, Fields(type)[0].FieldType, depth + 1);
            return;
        }
        if (!type.IsValueType || type.IsPrimitive || type.IsPointer || type.StructLayoutAttribute?.Value == LayoutKind.Explicit)
            throw new NotSupportedException($"{type} is not plain data with a schema: give it a [Component(Schema = ...)]");
        text.Append("struct{");
        var first = true;
        foreach (var field in Fields(type))
        {
            if (!first) text.Append(',');
            first = false;
            // An auto-property's field is named for the property.
            var name = field.Name.StartsWith('<') ? field.Name[1..field.Name.IndexOf('>')] : field.Name;
            text.Append(name).Append(':');
            if (field.GetCustomAttribute<FixedBufferAttribute>() is { } buffer)
            {
                text.Append('[').Append(buffer.Length).Append(']');
                Write(text, buffer.ElementType, depth + 1);
            }
            else Write(text, field.FieldType, depth + 1);
        }
        text.Append('}');
    }

    /// <summary>The instance fields in the order they are declared, which is the order they are laid out in.</summary>
    private static FieldInfo[] Fields(Type type) =>
        type.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic).OrderBy(f => f.MetadataToken).ToArray();
}
