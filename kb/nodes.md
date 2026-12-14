# Node vocabulary

Generated from Material Maker's own `.mmg` definitions under
`kb/raw/node_defs/` and the structural counts in `kb/stats.json`.
A node type is listed only if it appears in the harvested graphs.
Descriptions are Material Maker's own where available; `UNVERIFIED` marks
types with no definition text. Parameters are the definition's names.

## Aliases and variants

| family | node types | notes |
|---|---|---|
| Blend | `blend`, `blend2` | `blend` is the older 2-input + mask node; `blend2` has multi-input amounts and is the dominant mixer. |
| FBM | `fbm`, `fbm2`, `fbm3`, `fbm4` | Same family; parameter sets and noise modes differ. `fbm2` is the most used. |
| Normal | `normal_map`, `normal_map2` | `normal_map2` dominates; `normal_map` is the older node. |
| AO | `occlusion`, `occlusion2` | `occlusion2` is the common older AO; `hbao` is the modern path. |
| Curvature | `smooth_curvature`, `smooth_curvature2` | `smooth_curvature2` dominates. |
| Transform | `transform`, `transform2` | `transform2` dominates. |
| Uniform | `uniform`, `uniform_greyscale` | Colour vs grayscale constant. |
| Tiling | `tiler`, `tile2x2` | `tiler` places random instances; `tile2x2` builds a 4-image atlas. |
| Scatter | `splatter`, `circle_splatter` | Random scatter vs circle/spiral placement. |
| Material | `material`, `material_tesselated`, `material_export` | `material_tesselated` previews height as displacement; channel ports are the same. |

## Semantic table

Sorted by number of materials that contain the type. `occ` counts all
instances including nested subgraphs. `in → out` uses Material Maker port
types (`f` grayscale, `rgb`, `rgba`, `sdf2d`, ...).

| type | mats | description | in → out | key params |
|---|---:|---|---|---|
| `colorize` | 198 | Remaps a grayscale image to a custom gradient | `f` → `rgba` | gradient |
| `invert` | 181 | A filter that inverts the R, G, and B channels of its input while keeping the A channel unchanged | `rgba` → `rgba` |  |
| `remote` | 167 | exposed parameter proxy | — | widgets link paramN to inner controls |
| `ios` | 164 | subgraph input/output boundary | — | ports define names/types |
| `graph` | 164 | inline subgraph instance | — | nested graph; paramN via remote widgets |
| `transform2` | 162 | Translates, rotates and scales its input | `rgba,f,f,f,f,f` → `rgba` | mode, rotate, scale_x, scale_y, translate_x, translate_y |
| `buffer` | 160 | intermediate render buffer | — | size is a power-of-two exponent |
| `tones` | 151 | Levels/tones remap: in_min/in_mid/in_max to out_min/out_max. | `rgba` → `rgba` | in_max, in_mid, in_min, out_max, out_min |
| `shape` | 150 | Draws a white shape on a black background | `f,f` → `f` | edge, radius, shape, sides |
| `gaussian_blur` | 148 | Separable Gaussian blur. | `` → `` | param0, param1, param2, param3 |
| `blend2` | 147 | Blends its input, using an optional mask | `rgba,rgba,f` → `rgba` | amount1, blend_type1 |
| `normal_map2` | 147 | Generates a tangent-space normal map from a height map. | `` → `` | buffer, param2, size, strength |
| `reroute` | 142 | connection routing only | — | no effect |
| `warp` | 142 | Warps its input according to a heightmap | `rgba,f,f` → `rgba` | amount, eps, mode |
| `tiler` | 142 | Tiles several occurences of an input image while adding randomness. | `f,f` → `f,rgb,rgb,rgb` | fixed_offset, inputs, offset, overlap, rotate, scale, scale_x, scale_y, tx, ty |
| `blend` | 137 | Blends its input, using an optional mask | `rgba,rgba,f` → `rgba` | amount, blend_type |
| `fbm2` | 136 | Generates a noise made of several octaves of a simple noise | `f` → `f` | folds, iterations, noise, offset, persistence, scale_x, scale_y |
| `smooth_curvature2` | 134 | Smooth curvature from a height map. | `` → `` | param0, param1, param2, param3, param4 |
| `math` | 127 | Performs a math operation using its inputs or parameter values | `f,f` → `f` | clamp, default_in1, default_in2, op |
| `shader` | 124 | custom GLSL shader node | — | shader_model defines inputs/outputs/params |
| `tones_step` | 123 | Emphasizes dark/light tones around a value with a width. | `rgba` → `rgba` | invert, value, width |
| `uniform` | 120 | Draws a uniform image | `` → `rgba` | color |
| `gradient` | 117 | Generates a gradient ramp image with repeat/rotation. | `` → `rgba` | gradient, mirror, repeat, rotate |
| `material` | 109 | static PBR material output | — | albedo/metallic/roughness/emission/normal/ao/height ports |
| `multi_warp` | 104 | Warps an input by the derivative of a second height map, iteratively. | `` → `` | param0, param1, param2, param3 |
| `auto_tones` | 100 | Finds input min/max and tone-maps to the full 0..1 range. | `` → `` | size |
| `occlusion2` | 100 | Generates an ambient-occlusion map from a height map. | `` → `` | param0, param1, param2, param3 |
| `uniform_greyscale` | 99 | Draws a uniform grayscale image | `` → `f` | color |
| `comment` | 98 | editor annotation | — | no effect |
| `smooth_curvature` | 93 | Smooth curvature from a height map. | `` → `` | param0, param2 |
| `material_tesselated` | 86 | static PBR output with displacement preview | — | same channel ports |
| `fill_to_gradient2` | 82 | A fill companion node that generated an gradients on each filled area | `fill` → `rgba` | grad, layers, mode, r_offset, r_rotate, rotate |
| `combine` | 77 | Combines 4 grayscale inputs into an RGBA image | `f,f,f,f` → `rgba` |  |
| `decompose` | 73 | Decomposes an RGBA input into 4 grayscale images | `rgba` → `f,f,f,f` |  |
| `dirt` | 72 | Composite dirt/noise generator. | `` → `` | d_scale, param0, param1 |
| `tonality` | 71 | Remaps a grayscale image tonality using a curve | `f` → `f` | curve |
| `voronoi2` | 64 | Generates several images from a tileable voronoi noise | `` → `f,f,fill` | intensity, randomness, scale_x, scale_y, stretch_x, stretch_y |
| `switch` | 63 | selects one of several inputs | — | boolean/enum switch |
| `fbm` | 62 | Generates a noise made of several octaves of a simple noise | `` → `f` | folds, iterations, noise, persistence, scale_x, scale_y |
| `adjust_hsv` | 62 | Adjusts the Hue, Saturation and Value of its input | `rgba` → `rgba` | hue, saturation, value |
| `edge_detect` | 61 | An edge detect filter that detects edges along all directions and draws them in white on a black background | `rgb` → `f` | size, threshold, width |
| `mirror` | 60 | Mirrors its input while applying an offset from the center | `rgba` → `rgba` | direction, flip_sides, offset |
| `hbao` | 60 | Horizon-based ambience occlusion from a height map. | `` → `` | param0, param1, param2, param3, param4, param5 |
| `normal_map_convert` | 60 | Convert a normal map between OpenGL (default) and DirectX formats | `rgb` → `rgb` | op |
| `remap` | 57 | Remaps a grayscale image for use as an input map for Advanced Tiler nodes | `f` → `f` | max, min, step |
| `sphere` | 56 | Generates depth of a 3D Sphere | `` → `f` | cx, cy, normalized, r |
| `brightness_contrast` | 54 | Adjusts the Brightness and Contrast of its input | `rgba` → `rgba` | brightness, contrast |
| `dilate` | 52 | Dilates the white areas of a mask, using the colors of an optional input | `` → `` | param0, param1, param2, param3, param4 |
| `bevel` | 52 | Adds an edge bevel to a mask using a custom curve. | `` → `` | bevel, distance, size |
| `fbm3` | 51 | Generates a noise made of several octaves of a simple noise | `f` → `f` | folds, iterations, noise, offset, persistence, scale_x, scale_y |
| `tones_range` | 50 | Outputs the tone range around a specified value, | `f` → `f` | contrast, invert, value, width |
| `rotate` | 48 | Rotates its input | `rgba` → `rgba` | cx, cy, rotate |
| `custom_uv` | 47 | Remaps an Input image using a custom UV map. | `rgba,rgb` → `rgba` | inputs, rotate, scale, sx, sy, variations |
| `normal_map` | 45 | Generates a tangent-space normal map from a height map (older variant). | `` → `` | param0, param1, param2, param4 |
| `fill_to_random_grey2` | 43 | A fill companion node that fills each area with a random grayscale value | `fill` → `f` | edgecolor |
| `fill_to_random_color2` | 43 | A fill companion node that fills each area with a random color | `fill` → `rgb` | edgecolor |
| `fast_blur` | 42 | Approximated Gaussian blur. | `` → `` | param0, param1, param2, param3 |
| `alter_hsv` | 41 | Alters the Hue, Saturation and Value of its input using 3 map inputs | `rgba,f,f,f` → `rgba` | all, hue, saturation, value |
| `crystal` | 40 | Generates a crystal like pattern out of Voronoi noise | `` → `` | param0, param1 |
| `slope_blur` | 40 | Applies a blur effect on its input, following slopes of an input height map | `` → `` | param0, param1 |
| `tile2x2` | 38 | Places 4 input images into a single output to create an atlas of 4 images. Chaining Tile 2x2 nodes can be useful to create 16 images atlases. Atlases are used by remapping nodes such as CustomUV, Tiler and Splatter. | `rgba,rgba,rgba,rgba` → `rgba` |  |
| `bricks3` | 38 | Generates different bricks patterns, with many useful outputs. | `f,f,f` → `f,fill,fill` | bevel, columns, corner, mortar, pattern, repeat, round, row_offset, rows |
| `sdshow` | 34 | Creates a grayscale image from a shape described as a 2D Signed Distance Function | `sdf2d` → `f` | base, bevel |
| `perlin` | 34 | Generates several octaves of grayscale value noise | `` → `f` | iterations, persistence, scale_x, scale_y |
| `circle_splatter` | 31 | Spreads several occurences of an input image in a circle or spiral pattern. | `f,f` → `f,rgb,rgb` | count, i_rotate, i_scale, inputs, radius, rings, rotate, scale, scale_x, scale_y |
| `fill2` | 31 | Fills areas enclosed by white outlines. | `` → `` | adjust, remove_edges, size |
| `scale` | 30 | Scales its input | `rgba` → `rgba` | cx, cy, scale_x, scale_y |
| `noise_anisotropic` | 29 | Generates x-axis interpolated value noise | `` → `f` | interpolation, scale_x, scale_y, smoothness |
| `binary_smooth` | 27 | Smoothes the outline of a mask | `` → `` | bevel, offset, size, smooth |
| `transform` | 24 | Translates, rotates and scales its input | `rgba,f,f,f,f,f` → `rgba` | repeat, rotate, scale_x, scale_y, translate_x, translate_y |
| `quantize` | 22 | Quantizes the red, green and blue channels of its input | `rgba` → `rgba` | steps |
| `sdbox` | 21 | A rectangle described as a signed distance function | `` → `sdf2d` | cx, cy, h, w |
| `tiler_advanced` | 21 | Tiles several occurences of an input image while adding randomness. | `f,f,rgba,rgba,f,f,f,f,f` → `f,rgba,rgba,rgb` | inputs, overlap, rotate, scale_x, scale_y, translate_x, translate_y, tx, ty, variations |
| `directional_warp` | 20 | Warps an image towards a specified direction | `rgba,f,f` → `rgba` | angle, strength |
| `tones_map` | 20 | Maps linearly an input tones interval to an output tones interval. | `rgba` → `rgba` | in_max, in_min, out_max, out_min |
| `anisotropic_kuwahara` | 20 | Edge-preserving anisotropic Kuwahara smoothing. | `` → `` | eccentricity, resolution, sharpness, size, uniformity |
| `fill_from_colors` | 20 | Fills areas defined by different colors in its input | `` → `` | size |
| `translate` | 19 | Translates its input | `rgba` → `rgba` | translate_x, translate_y |
| `sdcircle` | 19 | A circle described as a signed distance function | `` → `sdf2d` | cx, cy, r |
| `greyscale` | 19 | Converts its input into grayscale | `rgb` → `f` | mode |
| `fill` | 18 | Fills areas defined by white outlines of its input | `` → `` | param0, param1 |
| `splatter` | 17 | Scatters random instances of an input with random scale/rotation. | `f,f` → `f,rgb,rgb,rgb` | count, inputs, rotate, scale, scale_x, scale_y, value, variations |
| `circle_map` | 16 | Maps its input into a circle | `rgba` → `rgba` | radius, repeat |
| `raymarching` | 16 | Raymarches a 3D object (described as signed distance function with optional color index) to render a heightmap, a normal map and a color index map. | `sdf3dc` → `f,rgb,f` |  |
| `fill_to_uv2` | 16 | A fill companion node that generated an UV map that follows each filled area | `fill` → `rgb` | mode |
| `fbm4` | 15 | Generates a noise made of several octaves of a simple noise | `f` → `f` | folds, iterations, noise, offset, persistence, scale_x, scale_y |
| `iterate_buffer` | 15 | feedback/iteration buffer | — | repeats a graph N times |
| `emboss` | 15 | Creates highlights and shadows from an input heightmap | `` → `` | param0, param1, param2, param3 |
| `voronoi` | 15 | Generates several images from a tileable voronoi noise | `` → `f,f,rgb,rgba` | intensity, randomness, scale_x, scale_y, stretch_x, stretch_y |
| `sdf3d_rotate` | 14 | Rotates its input 3D object described as a signed distance function. | `sdf3dc` → `sdf3dc` | ax, ay, az |
| `clouds_noise` | 13 | Composite cloud noise generator. | `` → `` | n_scale, param0, param1 |
| `pattern` | 13 | Generates pattern from common waveform shapes | `` → `f` | mix, x_scale, x_wave, y_scale, y_wave |
| `scratches` | 13 | Draws white scratches on a black background | `` → `f` | angle, layers, length, randomness, waviness, width |
| `sdf3d_translate` | 12 | Translates its input 3D object described as a signed distance function. | `sdf3dc` → `sdf3dc` | x, y, z |
| `variations_greyscale` | 12 | Generates variations for its input | `f` → `f` | v1, v2, v3, v4, v5 |
| `directional_noise` | 12 | A node to generates various composite directional noises | `` → `` | n_scale, param0, param1 |
| `fast_blur_shader` | 12 | UNVERIFIED | `rgba` → `rgba,rgba,rgba` | quality, sigma, strength |
| `pack_1x32_to_2x16` | 12 | UNVERIFIED | `f` → `rgb` |  |
| `pack_2x16_to_1x32` | 12 | UNVERIFIED | `rgb` → `f` |  |
| `sdrotate` | 10 | Rotates its input shape described as a signed distance function | `sdf2d` → `sdf2d` | a |
| `swirl` | 10 | Applies a swirl to its input | `rgba` → `rgba` | angle, cx, cy, radius, tile |
| `sdroundedshape` | 10 | Dilates an input shape into a rounded shape | `sdf2d` → `sdf2d` | r |
| `fill_to_uv` | 10 | A fill companion node that generated an UV map that follows each filled area | `rgba` → `rgb` | mode |
| `wavelet_noise2` | 10 | Generates several octaves of grayscale wavelet noise | `` → `f` | frequency, iterations, offset, persistence, scale_x, scale_y, type |
| `randomize` | 10 | Takes a set of RGB color ids as input and generates a new set of random values. | `rgb` → `rgb` |  |
| `radial_gradient` | 9 | Radial Gradient | `` → `rgba` | gradient, mirror, repeat |
| `sdannularshape` | 9 | Creates an annular shape from a shape described as a signed distance function | `sdf2d` → `sdf2d` | r, ripples |
| `directional_blur` | 9 | Applies a directional gaussian blur to its input | `` → `` | param0, param1, param2, param3 |
| `warp_dilation2` | 9 | Warp its input following a heightmap, pointing a given angle from the slope. | `` → `` | a, angle, d, param0, s |
| `noise_white` | 9 | Generates white noise in a given resolution | `` → `f` | size |
| `tile2x2_variations` | 9 | Places 4 input images into a single output to create an atlas of 4 images. Chaining Tile 2x2 nodes can be useful to create 16 images atlases. Atlases are used by remapping nodes such as CustomUV, Tiler and Splatter. | `rgba` → `rgba` |  |
| `sdboolean` | 8 | Performs a boolean operation (union, intersection or difference) between two shapes | `sdf2d,sdf2d` → `sdf2d` | op |
| `fill_to_color2` | 8 | A fill companion node that fills each area with a color taken from a color map image | `fill,rgba` → `rgba` | edgecolor |
| `fill_to_random_color` | 8 | A fill companion node that fills each area with a random color | `rgba` → `rgb` | edgecolor |
| `fill_to_size2` | 8 | A fill companion node that fills each area with a grayscale value that depends on its size | `fill` → `f` | formula |
| `sharpen` | 8 | Sharpens it input image | `rgb` → `rgb` | size |
| `height_to_angle` | 8 | Generates an angle map to be used by Advances Tiler nodes from a heightmap | `f` → `f` | angle |
| `sdtranslate` | 7 | Translates its input shape described as signed distance function | `sdf2d` → `sdf2d` | x, y |
| `sdf3d_boolean` | 7 | Performs a boolean operation (union, intersection or difference) between two shapes | `sdf3dc,sdf3dc` → `sdf3dc` | op |
| `math_v3` | 7 | Performs a math operation using its inputs or parameter values | `rgb,rgb` → `rgb` | clamp, d_in1_x, d_in1_y, d_in1_z, d_in2_x, d_in2_y, d_in2_z, op |
| `shard_fbm` | 7 | Generates noise made of several octaves of shard noise | `f,f` → `f` | folds, iter, off, per, sharp, sx, sy |
| `bricks_uneven3_2` | 7 | Generates an uneven bricks pattern in rows. | `f,f,f` → `f,fill,fill` | bevel, corner, iterations, min_size, mortar, round, rows |
| `optional` | 6 | UNVERIFIED | `rgba` → `rgba` | d |
| `sdscalexy` | 6 | Scales in a non uniform way its input shape described as a signed distance function | `sdf2d` → `sdf2d` | s, sx, sy |
| `curve` | 6 | Quadratic bezier curve with image mapping | `rgba` → `rgba` | ax, ay, bx, by, cx, cy, repeat, width |
| `make_tileable` | 6 | Creates a tileable version of its input image by moving different parts around to hide seams. | `rgba` → `rgba` | w |
| `sdline2` | 6 | A line or a capsule shape described as a signed distance function | `f` → `sdf2d` | ax, ay, bx, by, r |
| `classic_kuwahara` | 6 | Simple edge-preserving smoothing filter | `` → `` | buffer, resolution, size |
| `sdmorph` | 6 | Morphs between 2 input shapes | `sdf2d,sdf2d` → `sdf2d` | amount |
| `image` | 6 | raster image source | — | loads an image |
| `occlusion` | 6 | Generates an ambient occlusion map from a height map | `` → `` | param0, param2 |
| `make_tileable_square` | 6 | Creates a tileable version of its input image by moving different parts around to hide seams. | `` → `` | fw |
| `material_dynamic` | 6 | PBR material with shader-generated maps, which enables creation of animated, resolution independent or non-repetitive materials | `rgb,f,f,rgb,rgb,f,f,f` → `` | albedo_color, ao, depth_scale, emission_energy, flags_transparent, metallic, normal, roughness |
| `sdf3d_extrusion` | 5 | Extrudes its 2D input shape along the Y axis | `sdf2d` → `sdf3d` | d |
| `fill_to_gradient` | 5 | A fill companion node that generated an gradients on each filled area | `rgba` → `rgba` | grad, layers, mode, r_offset, r_rotate, rotate |
| `sdf3d_box` | 5 | Generates a rounded box as a signed distance function | `` → `sdf3d` | r, sx, sy, sz |
| `sdsmoothboolean` | 5 | Performs a smooth boolean operation (union, intersection or difference) between two shapes | `sdf2d,sdf2d` → `sdf2d` | k, op |
| `sdf` | 5 | signed-distance-function builder | — | SDF graph |
| `sdngon` | 5 | An n-gon described as a signed distance function | `` → `sdf2d` | cx, cy, n, r, rot |
| `mwf_mix` | 5 | Combines the outputs of several mapped base materials, keeping the "highest" material | `f,rgb,rgb,rgb,rgb` → `f,rgb,rgb,rgb,rgb` |  |
| `sdpolygon` | 5 | A polygon as a signed distance function | `` → `sdf2d` | polygon |
| `fill_to_random_grey` | 5 | A fill companion node that fills each area with a random grayscale value | `rgba` → `f` | edgecolor |
| `sdrhombus` | 5 | A rhombus described as a signed distance function | `` → `sdf2d` | cx, cy, h, w |
| `shear` | 5 | Performs a shear stress transform on its input | `rgba` → `rgba` | amount, center, direction |
| `wavelet_noise` | 5 | Generates several octaves of grayscale wavelet noise | `` → `f` | frequency, iterations, offset, persistence, scale_x, scale_y, type |
| `material_export` | 5 | legacy material output | — | same channel ports |
| `sdscale` | 4 | Scales its input shape described as a signed distance function | `sdf2d` → `sdf2d` | s |
| `profile` | 4 | Generates profile as a grayscale image from specified gradient | `f` → `f` | gradient, style, width |
| `export` | 4 | export helper | — | declares export targets |
| `sdf3d_repeat` | 4 | Repeats its input shape on a grid. This node does not support overlapping between instances. | `sdf3dc` → `sdf3dc` | r, rx, ry, variations |
| `fill_to_random_color3` | 4 | A fill companion node that fills each area with a random color | `fill` → `rgb` | edgecolor |
| `sdf3d_cylinder` | 4 | Generates a cylinder as a signed distance function | `` → `sdf3d` | axis, l, r |
| `bricks` | 4 | Generates different bricks patterns, with many useful outputs. | `f,f,f` → `f,rgb,f,f,rgb,rgb,f` | bevel, columns, corner, mortar, pattern, repeat, round, row_offset, rows |
| `bricks_uneven2_2` | 4 | Generates an uneven bricks pattern. | `f,f,f` → `f,fill,fill` | bevel, corner, iterations, min_size, mortar, randomness, round |
| `morphology2` | 4 | Applies a morphology dilation or erosion on its input | `` → `` | distance, operation, resolution |
| `bricks2` | 4 | Generates different bricks patterns, with many useful outputs. | `f,f,f` → `f,rgba,rgba` | bevel, columns, corner, mortar, pattern, repeat, round, row_offset, rows |
| `circular_gradient` | 4 | Circular Gradient | `` → `rgba` | gradient, mirror, repeat |
| `colormap` | 4 | Colorizes a grayscale image by sampling colors from a row or column in another image | `f,rgba` → `rgba` | direction, offset |
| `denoiser` | 4 | Fast spatial deNoise filter, with circular gaussian kernel. | `` → `` | param0, param1, param2, param3 |
| `perlin_color` | 4 | Generates several octaves of color value noise | `` → `rgb` | iterations, persistence, scale_x, scale_y |
| `sdf3d_sphere` | 4 | Generates a sphere as a signed distance function | `` → `sdf3d` | r |
| `sdf3d_torus` | 4 | Generates a torus as a signed distance function | `` → `sdf3d` | R, axis, r |
| `sdf3d_scale` | 3 | Scales its input 3D object described as a signed distance function. | `sdf3dc` → `sdf3dc` | s |
| `sdf3d_smoothboolean` | 3 | Performs a smooth boolean operation (union, intersection or difference) between two shapes | `sdf3dc,sdf3dc` → `sdf3dc` | k, op |
| `sdf3d_rounded` | 3 | Dilates an input shape into a rounded shape | `sdf3dc` → `sdf3dc` | r |
| `sdf3d_morph` | 3 | Morphs between 2 input shapes | `sdf3d,sdf3d` → `sdf3d` | amount |
| `sdvesica` | 3 | A vesica described as a signed distance function | `` → `sdf2d` | cx, cy, d, r |
| `text` | 3 | text image source | — | renders text |
| `color_noise` | 3 | Generates a grid made of random color squares | `` → `rgb` | size |
| `noise` | 3 | Generates a grid made of black and white squares | `f` → `f` | density, size |
| `sdarc` | 3 | An arc as a signed distance function | `` → `sdf2d` | a1, a2, r1, r2 |
| `sdf3d_capsule2` | 3 | Generates a capsule as a signed distance functioni | `f` → `sdf3d` | axis, l, r |
| `bricks_uneven` | 3 | Generates an uneven bricks pattern. | `f,f,f` → `f,rgb,f,f,rgb,rgb,f` | bevel, corner, iterations, min_size, mortar, randomness, round |
| `custom_uv2` | 3 | Remaps an Input image using a custom UV map. | `rgba,rgb` → `rgba` | inputs, mode, rotate, scale, sx, sy, variations |
| `material_unlit` | 3 | Simple unlit material | `rgba` → `` | blend |
| `sine_wave` | 3 | Draws a grayscale sine wave pattern | `` → `f` | amplitude, frequency, phase |
| `portal` | 2 | graph link | — | connects distant graph regions |
| `sdf3d_scale_xyz` | 2 | Scales its input 3D object described as a signed distance function in a non uniform way. | `sdf3dc` → `sdf3dc` | s, sx, sy, sz |
| `pixelize` | 2 | Creates a pixelated image from its input, and also quantifies the colors with optional dithering. | `rgb` → `rgb` | c, d, x, y |
| `sdf3d_boolean_v` | 2 | Performs boolean operation(s) (union, intersection or difference) between two or more shapes | `sdf3dc,sdf3dc` → `sdf3dc` | op1 |
| `sdboolean_v` | 2 | Performs boolean operation(s) (union, intersection or difference) between two or more shapes | `sdf2d,sdf2d` → `sdf2d` | op1 |
| `sdcirclerepeat` | 2 | Repeats its input shape around a circle | `sdf2d` → `sdf2d` | c, variations |
| `sdf3d_circle_repeat` | 2 | Repeats its input shape around a circle | `sdf3dc` → `sdf3dc` | c, variations |
| `splatter_color` | 2 | Spreads several occurences of an input image randomly. | `rgba,f` → `rgba` | count, opacity, rotate, scale, scale_x, scale_y, select_inputs, variations |
| `warp_dilation` | 2 | UNVERIFIED | `` → `` | a, d, mode, s |
| `bricks_uneven2` | 2 | Generates an uneven bricks pattern. | `f,f,f` → `f,rgba,rgba` | bevel, corner, iterations, min_size, mortar, randomness, round |
| `bricks_uneven4` | 2 | Generates an uneven bricks pattern using a different algorithm than Uneven Bricks. | `f,f,f` → `f,fill,fill` | bevel, corner, mortar, randomness, round, x, y |
| `cairo` | 2 | Draws a grayscale Cairo tiles pattern | `` → `f,fill` | angle, round, sx, sy |
| `generalized_kuwahara` | 2 | Edge-preserving smoothing filter | `` → `` | buffer, resolution, size |
| `normal_blend` | 2 | UNVERIFIED | `rgb,rgb,f` → `rgb` | amount |
| `runes` | 2 | Generates a grid filled with random runes | `` → `f` | columns, rows |
| `sd_mask_to_sdf` | 2 | Generates a signed distance image from an image mask | `` → `` | param0, param1, param2, param3 |
| `sdf3d_fbm` | 2 | Adds FBM noise to a base 3D SDF shape | `sdf3d` → `sdf3d` | iterations, mode, scaling, smoothness |
| `sdf3d_revolution` | 2 | Revolves its input 2D shape around the Z axis | `sdf2d` → `sdf3d` | d |
| `sdroundedbox` | 2 | A rounded box described as a signed distance function | `` → `sdf2d` | bottom_left, bottom_right, center_x, center_y, height, top_left, top_right, width |
| `sdroundedcross` | 2 | A rounded cross described as a signed distance function | `` → `sdf2d` | cx, cy, height, width |
| `smooth_minmax` | 2 | Performs a smooth minimum/maximum math operation between its inputs | `f,f` → `f` | clamp, default_in1, default_in2, k, op |
| `spherize` | 2 | Distorts an image as if it was wrapped around a sphere | `rgba` → `rgba,f,f` | a, cx, cy, r |
| `truchet` | 2 | Generates a truchet pattern | `` → `f` | shape, size |
| `slope_blur2` | 1 | Applies a blur effect on its input, following slopes of an input height map | `` → `` | param0, param1, param2 |
| `tex3d_colorize` | 1 | Remaps a grayscale 3D texture to a custom gradient | `tex3d` → `tex3d` | g |
| `sdf3d_color` | 1 | Assigns a color index to a 3D object | `sdf3d` → `sdf3dc` | c |
| `tex3d_select_shape` | 1 | Selects a 3D texture inside, and another outside a shape. This can be used to map several textures into a single 3D scene. | `tex3d,tex3d,sdf3d` → `tex3d` | d |
| `polycurve` | 1 | Multi-point curve with image mapping | `rgba,f` → `rgba` | curve, ends, repeat, width |
| `tex3d_blend` | 1 | Blends its 3D texture inputs, using an optional mask | `tex3d,tex3d,tex3d` → `tex3d` | amount, blend_type |
| `gaussian_blur_hq` | 1 | Applies a high-quality gaussian blur on its input | `` → `` | param0, param1, param2, param3, param4 |
| `supersample` | 1 | A filter that samples sub-pixel details to make them visible | `rgba` → `rgba` | count, size, width |
| `clouds_noise2` | 1 | A node to generate various composite cloud noises | `` → `` | n_scale, param0, param1 |
| `distort` | 1 | Distorts its input | `rgba` → `rgba` | lattice |
| `fill_to_position2` | 1 | A fill companion node that fills each area with a grayscale value that depends on its position | `fill` → `f` | axis |
| `circle_splatter_color` | 1 | Spreads several occurences of an input image in a circle or spiral pattern. | `rgba,f` → `rgba` | count, i_rotate, i_scale, opacity, radius, rings, rotate, scale, scale_x, scale_y |
| `dilate_pass_2` | 1 | UNVERIFIED — no definition file | — | — |
| `dilate_pass_3` | 1 | UNVERIFIED — no definition file | — | — |
| `noise2` | 1 | Generates a grid made of black and white squares | `f` → `f` | density, size |
| `normal_blend2` | 1 | Blends normal maps using an optional mask | `rgb,rgb,f` → `rgb` | amount1 |
| `slope` | 1 | Dilates the white areas of a mask, using the colors of an optional input | `` → `` | length, size, slope |
| `spiral_gradient` | 1 | Spiral Gradient | `` → `rgba` | amount, gradient, mirror, perspective, use_perspective |
| `arc_pavement` | 1 | Draws a white shape on a black background | `` → `f,rgb,rgb` | bevel, bricks, mortar, repeat, rows |
| `beehive2` | 1 | Draws a grayscale hexagonal tiles pattern | `` → `f,fill` | sx, sy |
| `box` | 1 | Generates depth of a 3D Box | `` → `f` | cx, cy, cz, rx, ry, rz, sx, sy, sz |
| `compare` | 1 | UNVERIFIED | `rgba,rgba` → `f` |  |
| `custom_tiles` | 1 | Generates a custom tiles pattern, whose shape is defined by an SDF input. | `sdf2d,f,f` → `f,fill` | bevel, columns, mirror, mortar, row_offset, rows |
| `debug` | 1 | preview/debug node | — | inspection only |
| `emboss2` | 1 | Creates highlights and shadows from an input heightmap | `` → `` | param0, param1, param2, param3, param4 |
| `fill_to_size` | 1 | A fill companion node that fills each area with a grayscale value that depends on its size | `rgba` → `f` | formula |
| `height_to_offset` | 1 | Generates an offset map to be used by Advanced Tiler nodes from a heightmap | `f` → `f,f` | target |
| `iching` | 1 | This node generates a grid of random I Ching hexagrams. | `` → `f` | columns, rows |
| `material_raymarching` | 1 | Raymarched surface defined using a Signed Distance Function with albedo, metallic and roughness | `sdf3dc,tex3d,tex3d_gs,tex3d_gs,tex3d` → `` | flip_y |
| `mesh` | 1 | Outputs several mesh patterns | `f` → `f,f,f` | diagonal, shape, tiling |
| `mwf_output` | 1 | Converts a workflow mapped material (from an Apply Map or a Mix node) for a Material node | `` → `` | param0, param2 |
| `sdcross` | 1 | A cross described as a signed distance function | `` → `sdf2d` | bx, by, cx, cy, r |
| `sdf3d_elongation` | 1 | Elongates its input | `sdf3dc` → `sdf3dc` | x, y, z |
| `sdf3d_solid_angle` | 1 | Generates a solid angle as a signed distance field | `` → `sdf3d` | a, r |
| `sdline` | 1 | A line or a capsule shape described as a signed distance function | `` → `sdf2d` | ax, ay, bx, by, profile, r |
| `sdrepeat` | 1 | Repeats its input shape on a grid. This node does not support overlapping between instances. | `sdf2d` → `sdf2d` | r, rx, ry, variations |
| `sdroundedx` | 1 | A Rounded X described as a signed distance function | `` → `sdf2d` | cx, cy, r, w |
| `sdsmoothboolean_v` | 1 | Performs smooth boolean operations (union, intersection or difference) between two or more shapes | `sdf2d,sdf2d` → `sdf2d` | k1, op1 |
| `skewed_bricks` | 1 | Generates running bond bricks patterns where the vertical cuts are skewed. | `f,f,f` → `f,rgb,rgb,fill,fill` | bevel, columns, corner, mortar, offset, randomness, round, rows |
| `splines` | 1 | Draws splines | `rgba,rgba,rgba` → `rgba` | splines |
| `tex3d_apply2` | 1 | Applies 3D textures to a rendered 3D signed distance function scene. | `f,f,tex3d` → `rgb` |  |
| `tex3d_fbm_2` | 1 | Generates a 3D noise made of several octaves of a simple noise | `` → `tex3d_gs` | iterations, noise, persistence, scale_x, scale_y, scale_z |
| `tex3d_rotate` | 1 | Rotates a 3D texture | `tex3d` → `tex3d` | ax, ay, az |
| `tex3d_translate` | 1 | A node that translates a 3D texture | `tex3d` → `tex3d` | x, y, z |
| `tiler_color` | 1 | Tiles several occurences of an input image while adding randomness. | `rgba,f` → `rgba,rgb` | fixed_offset, offset, opacity, overlap, rotate, scale, scale_x, scale_y, select_inputs, tx |
| `weave2` | 1 | Generates a simple weave pattern | `f` → `f,f,f` | columns, rows, stitch, width_x, width_y |

## Custom embedded types

`website:<id>` nodes are community-authored node types embedded in individual
graphs. They have no repository definition and are treated as opaque custom
subgraphs. They are not used as canonical nodes in cards.

| type | materials | occurrences | example material ids |
|---|---:|---:|---|
| `website:822` | 2 | 2 |  |
| `website:962` | 2 | 2 |  |
| `website:732` | 1 | 3 |  |
| `website:926` | 1 | 3 |  |
| `website:753` | 1 | 1 |  |
| `website:868` | 1 | 1 |  |

## Reading notes

- A definition's `shader_model.name` is the human name (for example `FBM Noise`), while the node type is the file basename (`fbm2`).
- Ports are ordered as listed by the definition; `.ptex` connections use zero-based indices.
- `paramN` on `graph`/`remote` instances is not a real parameter name; resolve it through the nested graph's `widgets`.
- `material` and `material_tesselated` are outputs, not effects. Ports 0–6 map to albedo, metallic, roughness, emission, normal, AO, height.
- Do not infer a node's behaviour from its instance name (`graph_2`, `blend_7`). Use its `type`.
