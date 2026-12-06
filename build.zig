// SPDX-License-Identifier: BSD-3-Clause

const std = @import("std");

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    const mod = module(b, target, optimize, .exported);

    // zig build test
    const tests = b.addTest(.{ .name = "fluxion-ecs-tests", .root_module = mod });
    const test_step = b.step("test", "Run the library test suite");
    test_step.dependOn(&b.addRunArtifact(tests).step);

    // zig build example
    const example_mod = b.createModule(.{
        .root_source_file = b.path("examples/demo.zig"),
        .target = target,
        .optimize = optimize,
        .imports = &.{.{ .name = "fluxion_ecs", .module = mod }},
    });
    const example = b.addExecutable(.{ .name = "fluxion-ecs-demo", .root_module = example_mod });
    b.installArtifact(example);

    const run_example = b.addRunArtifact(example);
    run_example.step.dependOn(b.getInstallStep());
    run_example.addPassthruArgs();
    b.step("example", "Build and run the demo program").dependOn(&run_example.step);

    test_step.dependOn(&b.addRunArtifact(b.addTest(.{
        .name = "fluxion-ecs-demo-tests",
        .root_module = example_mod,
    })).step);

    // zig build bench [-- --out ecs.json]: spawning, queries, structural
    // changes and saving, timed on worlds filled from a fixed seed. Always
    // optimised: a debug build's timings say nothing.
    const bench_mod = b.createModule(.{
        .root_source_file = b.path("bench/bench.zig"),
        .target = target,
        .optimize = if (optimize == .debug) .fast else optimize,
        .imports = &.{.{ .name = "fluxion_ecs", .module = module(b, target, if (optimize == .debug) .fast else optimize, .private) }},
    });
    const bench = b.addExecutable(.{ .name = "fluxion-ecs-bench", .root_module = bench_mod });
    const run_bench = b.addRunArtifact(bench);
    run_bench.addPassthruArgs();
    b.step("bench", "Time spawning, queries, structural changes and saving").dependOn(&run_bench.step);

    // zig build web -> zig-out/web
    //
    // The same world, in a browser: no threads, so the scheduler has no
    // workers and the page's frame callback drives it. Built for
    // wasm32-freestanding whatever -Dtarget says, because that is the only
    // target a browser loads.
    const wasm_target = b.resolveTargetQuery(.{ .cpu_arch = .wasm32, .os_tag = .freestanding });
    const wasm_mod = module(b, wasm_target, .small, .private);
    const web_mod = b.createModule(.{
        .root_source_file = b.path("examples/web.zig"),
        .target = wasm_target,
        .optimize = .small,
        .imports = &.{.{ .name = "fluxion_ecs", .module = wasm_mod }},
    });
    const web = b.addExecutable(.{ .name = "fluxion-ecs-web", .root_module = web_mod });
    web.entry = .disabled;
    web.rdynamic = true;

    const web_step = b.step("web", "Build the browser example into zig-out/web");
    web_step.dependOn(&b.addInstallArtifact(web, .{
        .dest_dir = .{ .override = .{ .custom = "web" } },
    }).step);
    web_step.dependOn(&b.addInstallFile(b.path("examples/web/index.html"), "web/index.html").step);

    // The browser build is part of the test step: a change that breaks the
    // no-thread path should fail here, not in a browser later.
    test_step.dependOn(web_step);

    // zig build docs -> zig-out/docs
    const docs_lib = b.addLibrary(.{ .name = "fluxion-ecs", .root_module = mod });
    b.step("docs", "Generate API documentation into zig-out/docs").dependOn(&b.addInstallDirectory(.{
        .source_dir = docs_lib.getEmittedDocs(),
        .install_dir = .prefix,
        .install_subdir = "docs",
    }).step);
}

/// The importable module, for one target. Consumers do:
///   const ecs = @import("fluxion_ecs");
fn module(
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.lang.Optimize,
    /// `.private` for the browser example's, which is built for wasm whatever
    /// the target and must not take the name a consumer - one built for a
    /// browser too - asks for.
    kind: enum { exported, private },
) *std.Build.Module {
    const ident = b.dependency("fluxion_id", .{ .target = target, .optimize = optimize });
    const memory = b.dependency("fluxion_mem", .{ .target = target, .optimize = optimize });
    const data = b.dependency("fluxion_data", .{ .target = target, .optimize = optimize });
    const jobs = b.dependency("fluxion_jobs", .{ .target = target, .optimize = optimize });

    const options: std.Build.Module.CreateOptions = .{
        .root_source_file = b.path("src/root.zig"),
        .target = target,
        .optimize = optimize,
        .imports = &.{
            .{ .name = "fluxion_id", .module = ident.module("fluxion_id") },
            .{ .name = "fluxion_mem", .module = memory.module("fluxion_mem") },
            .{ .name = "fluxion_data", .module = data.module("fluxion_data") },
            .{ .name = "fluxion_jobs", .module = jobs.module("fluxion_jobs") },
        },
    };
    return if (kind == .exported) b.addModule("fluxion_ecs", options) else b.createModule(options);
}
