import os

Import("env")


# Ensure framework USB library (USBHostMSC -> USBMSCFS.h) can resolve FS.h cleanly
framework_dir = env.PioPlatform().get_package_dir("framework-arduinoespressif32")
if framework_dir:
    fs_inc = os.path.join(framework_dir, "libraries", "FS", "src")
    if os.path.isdir(fs_inc):
        env.Append(CPPPATH=[fs_inc])


def _workaround_gcc14_pack_ice(env, node):
    # Work around xtensa-esp-elf GCC 14.2.0 IRA segfault in ESP_TF pack.cc under -O2
    p = node.srcnode().get_path().replace("\\", "/")
    if not p.endswith("/tensorflow/lite/micro/kernels/pack.cc"):
        return node
    ccflags = env.get("CCFLAGS", [])
    if "-O2" not in ccflags:
        return node
    pack_env = env.Clone()
    pack_env.Replace(CCFLAGS=[f for f in ccflags if f != "-O2"] + ["-Os"])
    return pack_env.Object(target=node.get_abspath() + ".o", source=node)[0]


env.AddBuildMiddleware(_workaround_gcc14_pack_ice)
