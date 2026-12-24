// SPDX-License-Identifier: MIT OR Apache-2.0

const std = @import("std");

const c_flags: []const []const u8 = &.{ "-std=c11", "-Wall", "-Wextra", "-Werror" };
const core_dir = "Code/Core/World/";
const impl_dir = core_dir ++ "Implementation/";
const test_dir = "UnitTests/CoreTest/World/";

const core_sources: []const []const u8 = &.{
    "fluxion_ecs_schema.c",
    "fluxion_ecs_world.c",
    "fluxion_ecs_entity.c",
    "fluxion_ecs_query.c",
    "fluxion_ecs_save.c",
};

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{ .default_target = oldestProcessor(b) });
    const optimize = b.standardOptimizeOption(.{});
    // The core is always optimised: a Debug build of it says nothing.
    const core_optimize: std.lang.Optimize = if (optimize == .debug) .fast else optimize;
    const wasm = target.result.cpu.arch.isWasm();

    const static = coreLibrary(b, target, core_optimize, "fluxion_ecs_static", .static);
    const shared = coreLibrary(b, target, core_optimize, "fluxion_ecs", .dynamic);
    const native = b.step("native", "Build the C core as a static and a shared library, with its headers");
    native.dependOn(&b.addInstallArtifact(static, .{}).step);
    if (!wasm) native.dependOn(&b.addInstallArtifact(shared, .{}).step);
    b.getInstallStep().dependOn(native);

    // zig build test: the C API from C, and a world the Zig library saved.
    const c_test_mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
    includes(b, c_test_mod);
    c_test_mod.addIncludePath(b.dependency("fluxion_jobs", .{}).path("Code/Foundation/Threading"));
    c_test_mod.addCSourceFile(.{ .file = b.path(test_dir ++ "ecs_c.c"), .flags = c_flags });
    c_test_mod.linkLibrary(static);
    const c_test = b.addExecutable(.{ .name = "fluxion-ecs-c-tests", .root_module = c_test_mod });
    const run_c_test = b.addRunArtifact(c_test);
    run_c_test.addFileArg(b.path("Data/UnitTests/World/zig_world.fxwd"));
    run_c_test.expectExitCode(0);
    const test_step = b.step("test", "Run the C API tests, and build the core for a browser");
    test_step.dependOn(&run_c_test.step);
    for ([_]std.Target.Os.Tag{ .freestanding, .wasi }) |os| {
        const page = b.resolveTargetQuery(.{ .cpu_arch = .wasm32, .os_tag = os });
        test_step.dependOn(&coreLibrary(b, page, .small, "fluxion_ecs_page", .static).step);
    }

    // zig build bench [-- --out ecs.json]: spawning, queries, structural
    // changes and saving, timed on worlds filled from a fixed seed.
    const bench_mod = b.createModule(.{ .target = target, .optimize = core_optimize, .link_libc = true });
    includes(b, bench_mod);
    bench_mod.addIncludePath(b.dependency("fluxion_jobs", .{}).path("Code/Foundation/Threading"));
    bench_mod.addCSourceFile(.{ .file = b.path("Tools/Bench/bench.c"), .flags = c_flags });
    bench_mod.linkLibrary(static);
    const bench = b.addExecutable(.{ .name = "fluxion-ecs-bench", .root_module = bench_mod });
    const run_bench = b.addRunArtifact(bench);
    run_bench.addPassthruArgs();
    b.step("bench", "Time spawning, queries, structural changes and saving").dependOn(&run_bench.step);

    // zig build test-c3: the C3 module's tests, against the static library.
    const c3c = b.option([]const u8, "c3c", "Path to the C3 compiler (c3c)") orelse "c3c";
    const c3 = b.addSystemCommand(&.{ c3c, "compile-test", "--test-quiet" });
    c3.addFileArg2(b.path(core_dir ++ "C3/fluxion_ecs.c3"), .{ .make_absolute = true });
    c3.addFileArg2(b.path(test_dir ++ "fluxion_ecs_test.c3"), .{ .make_absolute = true });
    c3.addArg("-l");
    c3.addFileArg2(static.getEmittedBin(), .{ .make_absolute = true });
    if (target.result.os.tag == .windows) c3.addArgs(&.{ "-l", "kernel32" });
    c3.addArg("--obj-out");
    _ = c3.addOutputDirectoryArg2("c3-obj", .{ .make_absolute = true });
    c3.addArg("-o");
    _ = c3.addOutputFileArg2("fluxion-ecs-c3-tests", .{ .make_absolute = true });
    const c3_scratch = b.addWriteFiles();
    _ = c3_scratch.add("README", "c3c working directory");
    c3.setCwd(c3_scratch.getDirectory());
    b.step("test-c3", "Run the C3 module's tests").dependOn(&c3.step);

    // zig build test-managed: the C# layer against the shared library.
    const dotnet = b.option([]const u8, "dotnet", "Path to the .NET SDK's dotnet") orelse "dotnet";
    const managed = b.addSystemCommand(&.{ dotnet, "run", "--project" });
    managed.addFileArg(b.path(test_dir ++ "Fluxion.Ecs.Tests/Fluxion.Ecs.Tests.csproj"));
    managed.addArgs(&.{ "--configuration", "Release" });
    managed.addDirectoryArg2(shared.getEmittedBin().dirname(), .{ .prefix = "--property:FluxionEcsNativeDir=", .make_absolute = true });
    // The world the Zig library saved, which the C# layer makes again to the byte.
    managed.addArg("--");
    managed.addFileArg2(b.path("Data/UnitTests/World/zig_world.fxwd"), .{ .make_absolute = true });
    b.step("test-managed", "Run the C# layer's tests (.NET 10)").dependOn(&managed.step);
    // zig build test-aot: the same compiled ahead of time, as the engine is, with
    // every component type from Fluxion.Ecs.Generators.
    const publish = b.addSystemCommand(&.{ dotnet, "publish", "--configuration", "Release", "--use-current-runtime", "--property:PublishAot=true" });
    publish.addFileArg(b.path(test_dir ++ "Fluxion.Ecs.Tests/Fluxion.Ecs.Tests.csproj"));
    publish.addDirectoryArg2(shared.getEmittedBin().dirname(), .{ .prefix = "--property:FluxionEcsNativeDir=", .make_absolute = true });
    const published = publish.addOutputDirectoryArg2("aot", .{ .prefix = "--output=", .make_absolute = true });
    // Zig sees only the project file, not the C# beside it: dotnet decides what changed.
    publish.has_side_effects = true;
    const run_aot = std.Build.Step.Run.create(b, "run the C# tests ahead of time");
    run_aot.addFileArg(published.path(b, if (target.result.os.tag == .windows) "Fluxion.Ecs.Tests.exe" else "Fluxion.Ecs.Tests"));
    run_aot.addFileArg(b.path("Data/UnitTests/World/zig_world.fxwd"));
    run_aot.has_side_effects = true;
    b.step("test-aot", "Run the C# layer's tests compiled ahead of time (NativeAOT)").dependOn(&run_aot.step);
}

/// The headers the core and everything over it include: its own, Fluxion
/// Id's, Data's and Jobs', and the Fluxion Foundation's, with its stand-ins
/// for a C library where a browser build has none.
fn includes(b: *std.Build, m: *std.Build.Module) void {
    m.addIncludePath(b.path(core_dir));
    const foundation = b.dependency("fluxion_foundation", .{});
    m.addIncludePath(foundation.path("Code/Foundation/Basics"));
    m.addIncludePath(foundation.path("Code/Foundation/Testing"));
    m.addIncludePath(b.dependency("fluxion_id", .{}).path("Code/Foundation/Ids"));
    if (m.resolved_target.?.result.os.tag == .freestanding) m.addIncludePath(foundation.path("Code/Foundation/Basics/freestanding"));
}

fn coreLibrary(
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.lang.Optimize,
    name: []const u8,
    linkage: std.builtin.LinkMode,
) *std.Build.Step.Compile {
    const shared = linkage == .dynamic;
    const m = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = target.result.os.tag != .freestanding, .pic = true });
    includes(b, m);
    const data = b.dependency("fluxion_data", .{});
    const jobs = b.dependency("fluxion_jobs", .{});
    m.addIncludePath(data.path("Code/Foundation/Serialization"));
    m.addIncludePath(jobs.path("Code/Foundation/Threading"));
    const flags: []const []const u8 = if (shared) c_flags ++ &[_][]const u8{ "-DFX_ECS_SHARED", "-DFX_ECS_BUILD" } else c_flags;
    m.addCSourceFiles(.{ .root = b.path(impl_dir), .files = core_sources, .flags = flags });
    // The format's rules and the scheduler travel inside: one library to link.
    m.addCSourceFile(.{ .file = data.path("Code/Foundation/Serialization/Implementation/fluxion_data.c"), .flags = c_flags });
    // A shared build exports the scheduler too, so a C# program makes the one
    // fx_ecs_each runs on from the same library.
    const jobs_flags: []const []const u8 = if (shared) c_flags ++ &[_][]const u8{ "-DFX_JOBS_SHARED", "-DFX_JOBS_BUILD" } else c_flags;
    m.addCSourceFile(.{ .file = jobs.path("Code/Foundation/Threading/Implementation/fluxion_jobs.c"), .flags = jobs_flags });
    const lib = b.addLibrary(.{ .name = name, .linkage = linkage, .root_module = m });
    // Its stack probes (__chkstk_ms on Windows) come from compiler-rt, which a
    // C3 or C program linking the static library would not otherwise have.
    if (!shared) lib.bundle_compiler_rt = true;
    lib.installHeader(b.path(core_dir ++ "fluxion_ecs.h"), "fluxion_ecs.h");
    lib.installHeader(b.dependency("fluxion_foundation", .{}).path("Code/Foundation/Basics/fluxion_basics.h"), "fluxion_basics.h");
    return lib;
}

/// The oldest processor the library runs on, stated so that it does not depend
/// on the building computer's own: x86-64-v3 (AVX2 and FMA), as the games
/// compiled ahead of time are for. `-Dcpu` names another. A computer of another
/// kind builds for itself.
fn oldestProcessor(b: *std.Build) std.Target.Query {
    if (b.graph.host.result.cpu.arch != .x86_64) return .{};
    return .{ .cpu_model = .{ .explicit = &std.Target.x86.cpu.x86_64_v3 } };
}
