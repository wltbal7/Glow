add_rules("mode.debug", "mode.release")

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

option("target_type")
    set_default("server")
    set_showmenu(true)
    set_values("server", "client")
option_end()

add_requires("levilamina 26.60.8", {configs = {target_type = (get_config("target_type") or "server")}})
add_requires("levibuildscript")

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

local glow_version = "1.3.0"

target("Glow")
    set_version(glow_version)
    add_defines('GLOW_VERSION="' .. glow_version .. '"')
    add_defines('GLOW_TARGET_TYPE="' .. (get_config("target_type") or "server") .. '"')
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker", {
        modVersion = glow_version,
        modPlatform = get_config("target_type") or "server"
    })
    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1")
        set_exceptions("none") -- To avoid conflicts with /EHa.
        add_cxflags("/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296", "/w45263", "/w44738", "/w45204")
        add_cxflags(
            "/EHs",
            "-Wno-microsoft-cast",
            "-Wno-invalid-offsetof",
            "-Wno-c++2b-extensions",
            "-Wno-microsoft-include",
            "-Wno-overloaded-virtual",
            "-Wno-ignored-qualifiers",
            "-Wno-missing-field-initializers",
            "-Wno-potentially-evaluated-expression",
            "-Wno-pragma-system-header-outside-header",
            {tools = {"clang_cl"}}
        )
        add_shflags("/PDBALTPATH:Glow.pdb", {force = true})
        set_toolchains("clang-cl")
    end
    add_packages("levilamina")
    set_kind("shared")
    add_defines("GLOW_EXPORT_API")
    set_languages("c++20")
    set_symbols("debug")
    add_headerfiles("include/**.h", "src/**.h")
    add_files("src/core/**.cpp", "src/host/**.cpp", "src/mod/**.cpp")
    add_includedirs("src", "include")
    add_syslinks("winsqlite3")
    if is_config("target_type", "client") then
        add_defines("GLOW_CLIENT")
        add_syslinks("d3d12")
        add_includedirs("src-client")
        add_headerfiles("src-client/**.h", "src-client/**.inc")
        add_files("src-client/**.cpp")
    else
        add_defines("GLOW_SERVER")
        add_includedirs("src-server")
        add_headerfiles("src-server/**.h")
        add_files("src-server/**.cpp")
    end
