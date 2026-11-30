# Granted exception — release-r3

Seed 11, SDXL-Turbo at 4 steps and guidance 1.0. The gate thresholds are
unchanged; the failures below remain in the QA record. This exception binds
to the DDS SHA-256 listed for each asset and expires with those bytes.

- textures measured: 196 of 196
- failing assets: 65
- failing rows: 235

| role | gate | rows |
|---|---|---:|
| colour | `bilinear_edge_p99` | 75 |
| colour | `trilinear_edge_p99` | 53 |
| normal | `angular_p99` | 21 |
| normal | `angular_rms` | 15 |
| surface | `bilinear_edge_p99` | 45 |
| surface | `roughness_p99` | 15 |
| surface | `trilinear_edge_p99` | 11 |

## Assets and their worst ratio to the limit

| asset | worst ratio |
|---|---:|
| `texture_color_textures_background_frontier_caverns_png` | 4.59× |
| `texture_color_textures_background_lighting_showcase_caverns_png` | 4.44× |
| `texture_color_textures_background_hollows_formations_png` | 3.84× |
| `texture_color_textures_background_frontier_formations_png` | 3.71× |
| `texture_color_textures_background_lighting_showcase_formations_png` | 3.64× |
| `texture_color_textures_background_frontier_backwall_png` | 3.61× |
| `texture_color_textures_background_lighting_showcase_backwall_png` | 3.10× |
| `texture_color_textures_background_hollows_backwall_png` | 2.76× |
| `texture_color_textures_pumice_png` | 2.47× |
| `texture_color_textures_background_hollows_caverns_png` | 2.47× |
| `arh_crystal` | 2.09× |
| `texture_color_textures_anhydrite_png` | 1.95× |
| `arh_fluorite` | 1.75× |
| `texture_color_textures_salt_png` | 1.63× |
| `arh_ruby` | 1.53× |
| `texture_color_textures_calcite_png` | 1.46× |
| `arh_conglomerate` | 1.44× |
| `texture_color_textures_gypsum_png` | 1.42× |
| `texture_color_textures_snow_png` | 1.39× |
| `arh_breccia` | 1.31× |
| `arh_dolomite` | 1.31× |
| `arh_tuff` | 1.31× |
| `texture_color_textures_ice_png` | 1.31× |
| `texture_color_textures_sand_png` | 1.29× |
| `arh_slime` | 1.28× |
| `arh_diamond` | 1.26× |
| `arh_dirt` | 1.24× |
| `arh_laterite` | 1.24× |
| `arh_clear_quartz` | 1.23× |
| `arh_chalk` | 1.23× |
| `arh_sandstone` | 1.21× |
| `arh_limestone` | 1.19× |
| `texture_normal_textures_snow_normal_png` | 1.14× |
| `arh_clay` | 1.13× |
| `arh_sulfur` | 1.13× |
| `texture_normal_textures_sulfur_normal_png` | 1.12× |
| `texture_color_textures_regolith_png` | 1.11× |
| `texture_color_textures_sandstone_png` | 1.11× |
| `arh_basalt` | 1.11× |
| `texture_normal_textures_emerald_normal_png` | 1.10× |
| `arh_glass` | 1.09× |
| `arh_masonry` | 1.09× |
| `texture_normal_textures_fluorite_normal_png` | 1.09× |
| `texture_normal_textures_azurite_normal_png` | 1.08× |
| `texture_normal_textures_clear_quartz_normal_png` | 1.08× |
| `arh_algae` | 1.08× |
| `arh_bedrock` | 1.08× |
| `texture_normal_textures_diamond_normal_png` | 1.08× |
| `texture_normal_textures_crystal_normal_png` | 1.07× |
| `arh_obsidian` | 1.06× |
| `arh_copper_ore` | 1.06× |
| `arh_shale` | 1.06× |
| `arh_anhydrite` | 1.06× |
| `texture_normal_textures_sand_normal_png` | 1.06× |
| `texture_color_textures_chalk_png` | 1.05× |
| `texture_normal_textures_ruby_normal_png` | 1.05× |
| `bay_pipe_h_normal` | 1.05× |
| `bay_pipe_v_normal` | 1.05× |
| `arh_granite` | 1.05× |
| `arh_phosphorite` | 1.05× |
| `arh_azurite` | 1.03× |
| `arh_calcite` | 1.03× |
| `arh_copper` | 1.03× |
| `texture_normal_textures_rust_normal_png` | 1.02× |
| `texture_color_textures_magma_png` | 1.01× |
