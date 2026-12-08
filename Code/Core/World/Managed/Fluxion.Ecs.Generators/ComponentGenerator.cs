// SPDX-License-Identifier: BSL-1.0
// Every struct marked [Component] gets its name and schema written at compile
// time, the same text the reflection path in Fluxion.Ecs makes, and handed to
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
    private const string InlineArrayName = "System.Runtime.CompilerServices.InlineArrayAttribute";
    private const string EntityName = "Fluxion.Ecs.Entity";
    /// <summary>How deep structs may nest in one another, as the reflection path allows.</summary>
    private const int MaxDepth = 32;

    private static readonly DiagnosticDescriptor NotPlainData = new(
        "FXECS001", "Not a component", "{0} is not plain data with a schema: {1}; give it [Component(Schema = ...)]",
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
        string? givenName = null, givenSchema = null;
        var snakeCase = false;
        foreach (var argument in attribute.NamedArguments)
        {
            if (argument.Key == "Name") givenName = argument.Value.Value as string;
            else if (argument.Key == "Schema") givenSchema = argument.Value.Value as string;
            else if (argument.Key == "SnakeCaseFields") snakeCase = argument.Value.Value is true;
        }
        var typeName = type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
        var where = type.Locations.FirstOrDefault();
        if (type.IsGenericType) return new(typeName, null, null, "a generic struct has no one schema", where);
        for (var outer = type; outer != null; outer = outer.ContainingType)
            if (outer.DeclaredAccessibility is Accessibility.Private or Accessibility.Protected or Accessibility.ProtectedAndInternal)
                return new(typeName, null, null, $"{outer.Name} is not reachable from the registration; make it internal or public", where);
        var name = givenName ?? FullName(type);
        if (givenSchema != null) return new(typeName, name, givenSchema, null, where);
        var text = new StringBuilder();
        var problem = Write(text, type, snakeCase, depth: 0);
        return new(typeName, name, problem == null ? text.ToString() : null, problem, where);
    }

    /// <summary>What <c>Type.FullName</c> gives, a nested type's <c>+</c> made a dot.</summary>
    private static string FullName(INamedTypeSymbol type)
    {
        var parts = new List<string>();
        for (ISymbol? symbol = type; symbol is INamedTypeSymbol named; symbol = named.ContainingType) parts.Insert(0, named.MetadataName);
        var space = type.ContainingNamespace;
        return space == null || space.IsGlobalNamespace ? string.Join(".", parts) : space.ToDisplayString() + "." + string.Join(".", parts);
    }

    /// <summary>The schema of <paramref name="type"/> into <paramref name="text"/>, or why it has none.</summary>
    private static string? Write(StringBuilder text, ITypeSymbol type, bool snakeCase, int depth)
    {
        if (depth > MaxDepth) return "it nests too deeply";
        if (Scalar(type) is { } scalar)
        {
            text.Append(scalar);
            return null;
        }
        if (type is not INamedTypeSymbol named || !type.IsValueType) return $"{type.ToDisplayString()} is not a value type";
        if (named.TypeKind == TypeKind.Enum) return WriteEnum(text, named);
        if (named.GetAttributes().FirstOrDefault(attribute => attribute.AttributeClass?.ToDisplayString() == InlineArrayName) is { } inline)
        {
            text.Append('[').Append(inline.ConstructorArguments[0].Value).Append(']');
            return Write(text, Fields(named).First().Type, snakeCase, depth + 1);
        }
        if (named.SpecialType != SpecialType.None) return $"{type.ToDisplayString()} has no schema";
        if (named.GetAttributes().Any(attribute => attribute.AttributeClass?.ToDisplayString() == "System.Runtime.InteropServices.StructLayoutAttribute"
                                                    && attribute.ConstructorArguments.Length > 0 && attribute.ConstructorArguments[0].Value is 2))
            return $"{type.ToDisplayString()} has an explicit layout";
        text.Append("struct{");
        var first = true;
        foreach (var field in Fields(named))
        {
            if (!first) text.Append(',');
            first = false;
            var fieldName = field.AssociatedSymbol?.Name ?? field.Name;
            text.Append(snakeCase ? SnakeCase(fieldName) : fieldName).Append(':');
            if (field.IsFixedSizeBuffer)
            {
                text.Append('[').Append(field.FixedSize).Append(']');
                if (Write(text, ((IPointerTypeSymbol)field.Type).PointedAtType, snakeCase, depth + 1) is { } inner) return inner;
            }
            else if (Write(text, field.Type, snakeCase, depth + 1) is { } inner) return inner;
        }
        text.Append('}');
        return null;
    }

    /// <summary>An enum whose members are 0, 1, 2... as the format numbers them.</summary>
    private static string? WriteEnum(StringBuilder text, INamedTypeSymbol type)
    {
        var members = type.GetMembers().OfType<IFieldSymbol>().Where(field => field.HasConstantValue)
                          .OrderBy(field => System.Convert.ToInt64(field.ConstantValue)).ToList();
        for (var expected = 0; expected < members.Count; expected++)
            if (System.Convert.ToInt64(members[expected].ConstantValue) != expected) return $"{type.ToDisplayString()}'s members must be 0, 1, 2...";
        text.Append("enum(").Append(Scalar(type.EnumUnderlyingType!)).Append("){").Append(string.Join(",", members.Select(field => field.Name))).Append('}');
        return null;
    }

    /// <summary>The instance fields in declaration order, an auto-property's own field among them.</summary>
    private static IEnumerable<IFieldSymbol> Fields(INamedTypeSymbol type) =>
        type.GetMembers().OfType<IFieldSymbol>().Where(field => !field.IsStatic && !field.IsConst);

    private static string? Scalar(ITypeSymbol type) => type.SpecialType switch
    {
        SpecialType.System_Boolean => "bool",
        SpecialType.System_Byte => "u8",
        SpecialType.System_SByte => "i8",
        SpecialType.System_UInt16 or SpecialType.System_Char => "u16",
        SpecialType.System_Int16 => "i16",
        SpecialType.System_UInt32 => "u32",
        SpecialType.System_Int32 => "i32",
        SpecialType.System_UInt64 => "u64",
        SpecialType.System_Int64 => "i64",
        SpecialType.System_Single => "f32",
        SpecialType.System_Double => "f64",
        _ => type.ToDisplayString() switch
        {
            "System.UInt128" => "u128",
            "System.Int128" => "i128",
            "System.Half" => "f16",
            EntityName => "entity",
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
        source.AppendLine("// <auto-generated/> by Fluxion.Ecs.Generators: each [Component]'s name and schema.");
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
                  .Append(SymbolDisplay.FormatLiteral(component.Schema!, quote: true)).AppendLine(");");
        }
        source.AppendLine("    }");
        source.AppendLine("}");
        context.AddSource("ComponentRegistration.g.cs", source.ToString());
    }
}
