"""Disposable Linux/Vulkan quadrature trial. Run from the checkout; pass a fresh output directory."""
from pathlib import Path
import shutil
import subprocess
import sys

game = Path("out/build/clang-rel/game").resolve()
out = Path(sys.argv[1]).resolve()
out.mkdir(exist_ok=False)
for name in ("textures", "fonts", "meshes", "worldgen", "lighting"):
    (out / name).symlink_to(game / name, target_is_directory=True)
shutil.copy2(game / "app.game", out)
shutil.copytree(game / "shaders", out / "shaders")

shader = out / "shaders/grid_tiles.slang"
text = shader.read_text()
assert text.count("corner < 4u") == text.count("particleDensityQuadratureOffset(corner)") == 2
assert text.count("weight *= 0.25;") == 1
text = text.replace("corner < 4u", "corner < 16u")
text = text.replace("particleDensityQuadratureOffset(corner)",
                    "(float2(corner & 3u, corner >> 2u) - 1.5) * 0.25")
shader.write_text(text.replace("weight *= 0.25;", "weight *= 0.0625;"))
for entry in ("fragmentParticleSurfaceSelect", "fragmentParticleSurfaceAccumulate"):
    subprocess.run(["slangc", shader, "-entry", entry, "-stage", "fragment",
                    "-target", "spirv", "-o", out / (entry + ".spv")], check=True)
