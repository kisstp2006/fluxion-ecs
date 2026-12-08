// SPDX-License-Identifier: BSL-1.0
using System.Diagnostics.CodeAnalysis;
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
        if (ComponentSchemas.TryGet<T>(out Name, out Schema))
        {
            IsTag = Schema == "struct{}";
            return;
        }
        if (!RuntimeFeature.IsDynamicCodeSupported)
            throw new NotSupportedException($"{typeof(T)} needs [Component] to be a component of a program compiled ahead of time, " +
                                            "where Fluxion.Ecs.Generators writes its schema");
        var given = typeof(T).GetCustomAttribute<ComponentAttribute>();
        Name = given?.Name ?? typeof(T).FullName!.Replace('+', '.');
        Schema = given?.Schema ?? Schemas.Of(typeof(T), given?.SnakeCaseFields ?? false);
        IsTag = Schema == "struct{}";
    }
}

/// <summary>Fluxion Data's description of a struct, laid out as C lays it out, which is how C# lays out a
/// sequential struct of these fields. Reflection, for a program run on the JIT; one compiled ahead of time gets the
/// same text from Fluxion.Ecs.Generators.</summary>
internal static class Schemas
{
    private const int MaxDepth = 32;

    internal static string Of(Type type, bool snakeCase = false)
    {
        var text = new StringBuilder();
        Write(text, type, snakeCase, 0);
        return text.ToString();
    }

    private static readonly Dictionary<Type, string> Scalars = new()
    {
        [typeof(bool)] = "bool", [typeof(byte)] = "u8", [typeof(sbyte)] = "i8", [typeof(ushort)] = "u16", [typeof(short)] = "i16",
        [typeof(char)] = "u16", [typeof(uint)] = "u32", [typeof(int)] = "i32", [typeof(ulong)] = "u64", [typeof(long)] = "i64",
        [typeof(UInt128)] = "u128", [typeof(Int128)] = "i128", [typeof(Half)] = "f16", [typeof(float)] = "f32", [typeof(double)] = "f64",
        [typeof(Entity)] = "entity",
    };

    private static void Write(StringBuilder text, Type type, bool snakeCase, int depth)
    {
        if (depth > MaxDepth) throw new NotSupportedException($"{type} nests too deeply to be a component");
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
            Write(text, Fields(type)[0].FieldType, snakeCase, depth + 1);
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
            text.Append(snakeCase ? SnakeCase(name) : name).Append(':');
            if (field.GetCustomAttribute<FixedBufferAttribute>() is { } buffer)
            {
                text.Append('[').Append(buffer.Length).Append(']');
                Write(text, buffer.ElementType, snakeCase, depth + 1);
            }
            else Write(text, field.FieldType, snakeCase, depth + 1);
        }
        text.Append('}');
    }

    /// <summary>The instance fields in the order they are declared, which is the order they are laid out in.</summary>
    [UnconditionalSuppressMessage("Trimming", "IL2070", Justification = "Runs on the JIT only: compiled ahead of time, a component's schema is generated.")]
    private static FieldInfo[] Fields(Type type) =>
        type.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic).OrderBy(f => f.MetadataToken).ToArray();

    /// <summary><c>AngularVelocity</c> as <c>angular_velocity</c>, as Fluxion.Ecs.Generators writes it.</summary>
    internal static string SnakeCase(string name)
    {
        var text = new StringBuilder(name.Length + 4);
        for (var index = 0; index < name.Length; index++)
        {
            var letter = name[index];
            if (char.IsUpper(letter))
            {
                var afterLower = index > 0 && (char.IsLower(name[index - 1]) || char.IsDigit(name[index - 1]));
                var endsAcronym = index > 0 && char.IsUpper(name[index - 1]) && index + 1 < name.Length && char.IsLower(name[index + 1]);
                if (afterLower || endsAcronym) text.Append('_');
                text.Append(char.ToLowerInvariant(letter));
            }
            else text.Append(letter);
        }
        return text.ToString();
    }
}
