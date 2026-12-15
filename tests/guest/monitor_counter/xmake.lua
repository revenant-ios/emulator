set_project("emulatormonitorcounter")
set_version("0.0.1")
local root = os.getenv("REVENANT_ROOT") or error("REVENANT_ROOT names a revenant checkout")
includes(path.join(root, "pin.lua"))
set_config("apple_minimum", "6.0")
if toolchain_ready() then
    toolchain_include("apple-ios")
    toolchain_include("emulate")
end
set_allowedplats("iphoneos")
set_allowedarchs("iphoneos|armv7")
set_defaultplat("iphoneos")
set_defaultarchs("iphoneos|armv7")

target("monitorcounter")
    add_rules("revenant::daemon")
    add_files("monitor_counter.c")
    set_values("revenant.version", "1.0")
    set_values("revenant.control", "control")
