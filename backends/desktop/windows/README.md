# Fusion desktop shell — Windows (future)

**Status: no code yet. Future roadmap** (user direction:
Android focus, Mac/Windows later). Nothing here is claimed
or implied to work.

Planned shape, when scheduled: a Win32 window shell
consuming the same DL v2 display list through the portable
vertex builder (`../../common/fusion_dl_vertex.hpp`), with
DirectX 12 presentation (HLSL port of the same DL shader
the GLES/Vulkan/WebGPU backends share) or Vulkan over the
shared core (`VK_KHR_win32_surface`) — decision to make with
proof on a real Windows machine, not before. Shaped text
would use DirectWrite as the platform shaper, mirroring
Android Paint / browser Canvas2D.
