set_project("memscope")
set_version("0.1.0")

set_languages("c11", "cxx17")

add_rules("mode.debug", "mode.release")

-- CException package metadata; the runtime targets below do not use it directly.
package("cexception")
    set_homepage("https://github.com")
    set_description("Error handling for ANSI C")
    
    add_urls("https://github.com/throwtheswitch/cexception.git")
    add_deps("meson", "ninja")

    on_install(function (package)
        local configs = {
            "-Ddefault_library=" .. (package:config("shared") and "shared" or "static")
        }

        import("package.tools.meson")
    end)
package_end()

if is_mode("debug") then 
    set_symbols("debug")
    set_optimize("none")
else 
    set_optimize("fastest")
end 

add_requires("yyjson 0.13.0")
add_requires("cexception master")
add_requires("imgui")
add_requires("implot")
add_requires("glfw")

-- Shared library preloaded into the target; it owns interception and tracking.
target("memscope_hook")
    set_kind("shared")
    set_basename("memscope_hook")

    add_files("src/hook/*.c")
    add_files("src/core/*.c")
    add_files("src/report/*.c")

    add_includedirs("include")
    add_packages("cexception")
    add_packages("yyjson")

    add_syslinks("dl", "pthread", "rt")

-- CLI process runner and report serializers.
target("memscope")
    set_kind("binary")

    add_files("src/cli/*.c")
    add_files("src/report/*.c")
    
    add_includedirs("include")
    add_packages("yyjson")
    add_syslinks("pthread", "rt")

-- Interactive live monitor using ImGui/ImPlot and a GLFW OpenGL window.
target("memscope_gui")
    set_kind("binary")
    add_files("src/gui/*.cpp")
    add_includedirs("include")
    add_packages("imgui", "implot", "glfw")
    add_syslinks("GL", "pthread", "rt")

-- Minimal target program used to exercise the interposed allocation functions.
target("allocation_demo")
    set_kind("binary")

    add_files("examples/*.c")

-- Unit and integration fixtures for the allocator tracker and CLI.
target("memscope_tracker_tests")
    set_kind("binary")
    add_files("tests/tracker_test.c", "src/core/tracker.c")
    add_includedirs("include")
    add_syslinks("pthread")

target("memscope_test_target")
    set_kind("binary")
    add_files("tests/integration_target.c")
    add_syslinks("pthread")

target("memscope_live_snapshot_tests")
    set_kind("binary")
    add_files("tests/live_snapshot_test.c")
    add_includedirs("include")
    add_syslinks("pthread", "rt")

target("memscope_test_preload")
    set_kind("shared")
    set_basename("memscope_test_preload")
    add_files("tests/preload_marker.c")