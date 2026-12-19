// SPDX-License-Identifier: MIT OR Apache-2.0
// Every struct marked [Component] gets its name and its type written at
// compile time, as code that builds a Fluxion.Ecs.SchemaType, and handed to
// the world by a module initializer: no reflection when the program runs, so
// it runs compiled ahead of time.
using System.Collections.Generic;
using System.Collections.Immutable;
using System.Linq;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;

namespace Fluxion.Ecs.Generators;

[Generator(LanguageNames.CSharp)]
public sealed class ComponentGenerator : IIncrementalGenerator
{
    private const string AttributeName = "Fluxion.Ecs.ComponentAttribute";
    private const string SavedAsName = "Fluxion.Ecs.SavedAsAttribute";
    private const string InlineArrayName = "System.Runtime.CompilerServices.InlineArrayAttribute";
    private const string StructLayoutName = "System.Runtime.InteropServices.StructLayoutAttribute";
    private const string EntityName = "Fluxion.Ecs.EntityId";
    private const string SchemaType = "global::Fluxion.Ecs.SchemaType";
    private const string SchemaField = "global::Fluxion.Ecs.SchemaField";
    /// <summary>LayoutKind.Explicit's value.</summary>
    private const int ExplicitLayout = 2;
    private const int BitsPerByte = 8;
    /// <summary>How deep structs may nest in one another, as the C core allows.</summary>
    private const int MaxDepth = 32;

    private static readonly DiagnosticDescriptor NotPlainData = new(
        "FXECS001", "Not a component", "{0} is not plain data a component can hold: {1}",
        "Fluxion.Ecs", DiagnosticSeverity.Error, isEnabledByDefault: true);

    private sealed record Component(string TypeName, string? Name, string? Schema, string? Problem, Location? Where);

    public void Initialize(IncrementalGeneratorInitializationContext context)
    {
        var components = context.SyntaxProvider.ForAttributeWithMetadataName(AttributeName,
            static (node, _) => node is Microsoft.CodeAnalysis.CSharp.Syntax.StructDeclarationSyntax,
            static (attributed, _) => Describe((INamedTypeSymbol)attributed.TargetSymbol, attributed.Attributes[0]));
        context.RegisterSourceOutput(components.Collect(), Emit);
    }

    private static Component Describe(INamedTypeSymbol type, AttributeData attribute)
    {
        string? givenName = null;
        var snakeCase = false;
        foreach (var argument in attribute.NamedArguments)
        {
            if (argument.Key == "Name") givenName = argument.Value.Value as string;
            else if (argument.Key == "SnakeCaseFields") snakeCase = argument.Value.Value is true;
        }
        var typeName = type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
        var where = type.Locations.FirstOrDefault();
        if (type.IsGenericType) return new(typeName, null, null, "a generic struct has no one type", where);
        for (var outer = type; outer != null; outer = outer.ContainingType)
            if (outer.DeclaredAccessibility is Accessibility.Private or Accessibility.Protected or Accessibility.ProtectedAndInternal)
                return new(typeName, null, null, $"{outer.Name} is not reachable from the registration; make it internal or public", where);
        var code = new StringBuilder();
        var problem = Write(code, type, snakeCase, depth: 0);
        return new(typeName, givenName ?? FullName(type), problem == null ? code.ToString() : null, problem, where);
    }

    /// <summary>What <c>Type.FullName</c> gives, a nested type's <c>+</c> made a dot.</summary>
    private static string FullName(INamedTypeSymbol type)
    {
        var parts = new List<string>();
        for (ISymbol? symbol = type; symbol is INamedTypeSymbol named; symbol = named.ContainingType) parts.Insert(0, named.MetadataName);
        var space = type.ContainingNamespace;
        return space == null || space.IsGlobalNamespace ? string.Join(".", parts) : space.ToDisplayString() + "." + string.Join(".", parts);
    }

    /// <summary>The code that builds <paramref name="type"/>'s SchemaType into <paramref name="code"/>, or why it has
    /// none.</summary>
    private static string? Write(StringBuilder code, ITypeSymbol type, bool snakeCase, int depth)
    {
        if (depth > MaxDepth) return "it nests too deeply";
        if (Scalar(type) is { } scalar)
        {
            code.Append(scalar);
            return null;
        }
        if (type is not INamedTypeSymbol named || !type.IsValueType) return $"{type.ToDisplayString()} is not a value type";
        if (named.TypeKind == TypeKind.Enum) return WriteEnum(code, named);
        if (Attribute(named, InlineArrayName) is { } inline)
        {
            code.Append(SchemaType).Append(".Array(").Append(inline.ConstructorArguments[0].Value).Append(", ");
            if (Write(code, Fields(named).First().Type, snakeCase, depth + 1) is { } inner) return inner;
            code.Append(')');
            return null;
        }
        if (named.SpecialType != SpecialType.None) return $"{type.ToDisplayString()} has no type a save knows";
        if (Attribute(named, StructLayoutName) is { ConstructorArguments.Length: > 0 } layout && layout.ConstructorArguments[0].Value is ExplicitLayout)
            return $"{type.ToDisplayString()} has an explicit layout";
        code.Append(SchemaType).Append(".Struct(");
        var first = true;
        foreach (var field in Fields(named))
        {
            var fieldName = NameOf(field);
            var savedAs = SavedAs(field);
            if (savedAs is { Count: > 1 })
            {
                if (WriteFlattened(code, field, savedAs, ref first) is { } flattened) return flattened;
                continue;
            }
            if (!first) code.Append(", ");
            first = false;
            var savedName = savedAs is { Count: 1 } ? savedAs[0] : snakeCase ? SnakeCase(fieldName) : fieldName;
            code.Append("new ").Append(SchemaField).Append('(').Append(SymbolDisplay.FormatLiteral(savedName, quote: true)).Append(", ");
            if (field.IsFixedSizeBuffer)
            {
                code.Append(SchemaType).Append(".Array(").Append(field.FixedSize).Append(", ");
                if (Write(code, ((IPointerTypeSymbol)field.Type).PointedAtType, snakeCase, depth + 1) is { } inner) return inner;
                code.Append(')');
            }
            else if (Write(code, field.Type, snakeCase, depth + 1) is { } inner) return inner;
            code.Append(')');
        }
        code.Append(')');
        return null;
    }

    /// <summary>A field of a struct type whose fields are all of one scalar type, written as that many fields under
    /// the saved names.</summary>
    private static string? WriteFlattened(StringBuilder code, IFieldSymbol field, IReadOnlyList<string> names, ref bool first)
    {
        var fieldName = NameOf(field);
        if (field.Type is not INamedTypeSymbol { TypeKind: TypeKind.Struct } parts || Scalar(field.Type) != null)
            return $"[SavedAs] with {names.Count} names on {fieldName} needs a struct of {names.Count} fields of one type";
        var inner = Fields(parts).ToList();
        if (inner.Count != names.Count || inner.Any(part => part.IsFixedSizeBuffer)
            || inner.Select(part => Scalar(part.Type)).Distinct().Count() != 1 || Scalar(inner[0].Type) is not { } scalar)
            return $"[SavedAs] with {names.Count} names on {fieldName} needs a struct of {names.Count} fields of one type";
        foreach (var name in names)
        {
            if (!first) code.Append(", ");
            first = false;
            code.Append("new ").Append(SchemaField).Append('(').Append(SymbolDisplay.FormatLiteral(name, quote: true)).Append(", ").Append(scalar).Append(')');
        }
        return null;
    }

    /// <summary>A field's name in code: an auto-property's, also a record struct's, for its hidden field.</summary>
    private static string NameOf(IFieldSymbol field)
    {
        if (field.AssociatedSymbol is { } property) return property.Name;
        const string Hidden = ">k__BackingField";
        return field.Name.StartsWith("<") && field.Name.EndsWith(Hidden) ? field.Name.Substring(1, field.Name.Length - 1 - Hidden.Length) : field.Name;
    }

    /// <summary>The names [SavedAs] gives a field, on the field or on the property it is the field of.</summary>
    private static IReadOnlyList<string>? SavedAs(IFieldSymbol field)
    {
        var attribute = Attribute(field, SavedAsName) ?? (field.AssociatedSymbol is { } property ? Attribute(property, SavedAsName) : null);
        if (attribute is not { ConstructorArguments.Length: 1 }) return null;
        return attribute.ConstructorArguments[0].Values.Select(name => (string)name.Value!).ToList();
    }

    private static AttributeData? Attribute(ISymbol symbol, string name) =>
        symbol.GetAttributes().FirstOrDefault(attribute => attribute.AttributeClass?.ToDisplayString() == name);

    /// <summary>An enum whose members are 0, 1, 2... as the format numbers them.</summary>
    private static string? WriteEnum(StringBuilder code, INamedTypeSymbol type)
    {
        var members = type.GetMembers().OfType<IFieldSymbol>().Where(field => field.HasConstantValue)
                          .OrderBy(field => System.Convert.ToInt64(field.ConstantValue)).ToList();
        for (var expected = 0; expected < members.Count; expected++)
            if (System.Convert.ToInt64(members[expected].ConstantValue) != expected) return $"{type.ToDisplayString()}'s members must be 0, 1, 2...";
        var tag = type.EnumUnderlyingType!;
        var signed = tag.SpecialType is SpecialType.System_SByte or SpecialType.System_Int16 or SpecialType.System_Int32 or SpecialType.System_Int64;
        code.Append(SchemaType).Append(".Enum(").Append(SizeOf(tag) * BitsPerByte).Append(", ").Append(signed ? "true" : "false");
        foreach (var member in members) code.Append(", ").Append(SymbolDisplay.FormatLiteral(member.Name, quote: true));
        code.Append(')');
        return null;
    }

    private static int SizeOf(ITypeSymbol integer) => integer.SpecialType switch
    {
        SpecialType.System_Byte or SpecialType.System_SByte => 1,
        SpecialType.System_UInt16 or SpecialType.System_Int16 => 2,
        SpecialType.System_UInt32 or SpecialType.System_Int32 => 4,
        _ => 8,
    };

    /// <summary>The instance fields in declaration order, an auto-property's own field among them.</summary>
    private static IEnumerable<IFieldSymbol> Fields(INamedTypeSymbol type) =>
        type.GetMembers().OfType<IFieldSymbol>().Where(field => !field.IsStatic && !field.IsConst);

    private static string? Scalar(ITypeSymbol type) => type.SpecialType switch
    {
        SpecialType.System_Boolean => SchemaType + ".Bool",
        SpecialType.System_Byte => SchemaType + ".UInt(8)",
        SpecialType.System_SByte => SchemaType + ".Int(8)",
        SpecialType.System_UInt16 or SpecialType.System_Char => SchemaType + ".UInt(16)",
        SpecialType.System_Int16 => SchemaType + ".Int(16)",
        SpecialType.System_UInt32 => SchemaType + ".UInt(32)",
        SpecialType.System_Int32 => SchemaType + ".Int(32)",
        SpecialType.System_UInt64 => SchemaType + ".UInt(64)",
        SpecialType.System_Int64 => SchemaType + ".Int(64)",
        SpecialType.System_Single => SchemaType + ".Float(32)",
        SpecialType.System_Double => SchemaType + ".Float(64)",
        _ => type.ToDisplayString() switch
        {
            "System.UInt128" => SchemaType + ".UInt(128)",
            "System.Int128" => SchemaType + ".Int(128)",
            "System.Half" => SchemaType + ".Float(16)",
            EntityName => SchemaType + ".Entity",
            _ => null,
        },
    };

    /// <summary><c>AngularVelocity</c> as <c>angular_velocity</c>: the names the engine's saves have.</summary>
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

    private static void Emit(SourceProductionContext context, ImmutableArray<Component> components)
    {
        if (components.IsDefaultOrEmpty) return;
        var source = new StringBuilder();
        source.AppendLine("// <auto-generated/> by Fluxion.Ecs.Generators: each [Component]'s name and type.");
        source.AppendLine("namespace Fluxion.Ecs.Generated;");
        source.AppendLine("file static class ComponentRegistration");
        source.AppendLine("{");
        source.AppendLine("    [global::System.Runtime.CompilerServices.ModuleInitializer]");
        source.AppendLine("    internal static void Register()");
        source.AppendLine("    {");
        foreach (var component in components)
        {
            if (component.Problem != null)
            {
                context.ReportDiagnostic(Diagnostic.Create(NotPlainData, component.Where, component.TypeName, component.Problem));
                continue;
            }
            source.Append("        global::Fluxion.Ecs.ComponentSchemas.Add<").Append(component.TypeName).Append(">(")
                  .Append(SymbolDisplay.FormatLiteral(component.Name!, quote: true)).Append(", ")
                  .Append(component.Schema).AppendLine(");");
        }
        source.AppendLine("    }");
        source.AppendLine("}");
        context.AddSource("ComponentRegistration.g.cs", source.ToString());
    }
}
