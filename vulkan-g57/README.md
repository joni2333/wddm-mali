# Vulkan for the Mali-G57 (experimental)

PanVK for Valhall v9 (MediaTek MT6789, Mali-G57 MC2) on this repository's
libdrm shim, built by `.github/workflows/vulkan-g57.yml`.

The source is the community port
[JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) of Mesa
27.0.0-devel at commit `f43437501d8cd8c0733327adaf87d818d86ce64b`. It targets
Arm's Android kernel driver; its DRM Panfrost path is what runs here, and that
path is untested on v9. Mesa is under the MIT licence.

Patches, applied in order:

| Patch | Content |
|---|---|
| `0001` | Windows build of the Panfrost compiler and libraries, ported from `mesa-patches/` |
| `0002` | PanVK on Windows, ported from `mesa-patches/vulkan/` |
| `0003` | The emulated kernel driver as a G57, for the test on the build runner |
| `0004` | Varying flags as unsigned bitfields (MSVC reads signed enum bitfields) |
| `0005` | The NIR validation report in `C:\mali\log` |
| `0006` | Geometry shader lowering: the else value before its `if` |
| `0007` | Present: frames read from cached pages, only with `T20_VK_KOPIE=neu` (slower so far) |
| `0008` | Test switches `T20_PAN=nofpk,latez` for block artefacts (off by default) |

`clc-stubs/` stands in for the shader compilers on Windows: a Linux job
compiles the shaders, the Windows job copies them.

The design is the one of [docs/VULKAN.md](../docs/VULKAN.md), built for ARM64
and x64. On a Mali-G57 MC2 (MT6789) the ARM64 build passes `vkprobe`: fences,
events, a buffer fill and copy, an image clear and a window. Nothing more has
been run on a real GPU.
