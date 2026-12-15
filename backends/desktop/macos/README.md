# Fusion desktop shell — macOS (future)

**Status: no code yet. Future roadmap** (user direction:
Android focus, Mac/Windows later). Nothing here is claimed
or implied to work.

Planned shape, when scheduled: an AppKit window shell
consuming the same DL v2 display list through the portable
vertex builder (`../../common/fusion_dl_vertex.hpp`), with
Metal presentation (MSL port of the same DL shader the
GLES/Vulkan/WebGPU backends share) or MoltenVK over the
shared Vulkan core — decision to make with proof on a real
Mac, not before. Shaped text would use CoreText as the
platform shaper, mirroring Android Paint / browser Canvas2D.
