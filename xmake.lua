-- Wasteland Wardrobe: F4SE transmog plugin for Fallout 4 (CommonLibF4 + Address Library).
-- Fallout 4 OG 1.10.163, NG 1.10.984 and AE 1.11.x. The version is set in src/version.h.
-- Needs CommonLibF4 (Dear-Modding-FO4 fork) at lib/commonlibf4 (CI checks it out at a pinned commit).
set_xmakever("3.0.0")

set_project("WastelandWardrobe")
set_version("2.15.0")
set_arch("x64")
set_languages("c++23")
set_encodings("utf-8")

add_rules("mode.release", "mode.releasedbg")
set_defaultmode("release")

includes("lib/commonlibf4")

add_requires("nlohmann_json")

target("WastelandWardrobe", function()
    set_kind("shared")
    add_deps("commonlibf4")
    add_packages("nlohmann_json")
    add_defines("NDEBUG")
    add_files("src/*.cpp")
    add_files("res/version.rc")
    add_includedirs("src")
    add_syslinks("user32", "advapi32")
end)
