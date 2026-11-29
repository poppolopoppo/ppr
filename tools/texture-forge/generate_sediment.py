import numpy as np
import cv2
import os

def evaluate_texture_quality(height, albedo, ao):
    """
    Evaluates visual metrics (edge contrast, frequency distribution, dynamic range)
    to simulate artistic direction matching during the refinement loop.
    """
    # 1. Edge sharpness & micro-detail variance (Sobel magnitude)
    grad_x = cv2.Sobel(height, cv2.CV_64F, 1, 0, ksize=3)
    grad_y = cv2.Sobel(height, cv2.CV_64F, 0, 1, ksize=3)
    edge_magnitude = np.sqrt(grad_x**2 + grad_y**2)
    edge_score = np.mean(edge_magnitude) * 100.0

    # 2. Albedo dynamic range & contrast
    albedo_gray = cv2.cvtColor(albedo, cv2.COLOR_RGB2GRAY)
    contrast_score = np.std(albedo_gray)

    # 3. Cavity occlusion balance
    ao_score = np.mean(ao)

    # Combined fitness score (higher means richer detail and better contrast)
    fitness = (edge_score * 0.4) + (contrast_score * 0.4) + ((1.0 - abs(ao_score - 0.6)) * 50.0 * 0.2)
    return fitness, edge_score, contrast_score

def generate_sediment_pass(size=1024, seed=1337, warp_strength=45.0, facet_power=1.6):
    """Generates a single pass of the reworked faceted sediment PBR texture set."""
    np.random.seed(seed)

    # 1. Organic Domain Warping Field (breaks mathematical grid symmetry)
    y, x = np.ogrid[:size, :size]
    noise_x = np.random.randn(size, size)
    noise_y = np.random.randn(size, size)
    warp_x = cv2.GaussianBlur(noise_x, (51, 51), 0) * warp_strength
    warp_y = cv2.GaussianBlur(noise_y, (51, 51), 0) * warp_strength

    grid_x = x[..., None] + warp_x[..., None]
    grid_y = y[..., None] + warp_y[..., None]

    # 2. Multi-octave faceted cellular noise (Voronoi with power shaping)
    num_cells = 240
    points = np.random.rand(num_cells, 2) * size

    grid_x_flat = grid_x % size
    grid_y_flat = grid_y % size

    dists = np.sqrt((grid_x_flat - points[:, 0])**2 + (grid_y_flat - points[:, 1])**2)
    min_dists = np.min(dists, axis=2)

    max_r = size / np.sqrt(num_cells) * 0.95
    norm_dist = np.clip(min_dists / max_r, 0, 1)

    # Faceted height shaping: power curve creates flat crowns and sharp boundary ridges
    height = 1.0 - np.power(norm_dist, facet_power)
    height = np.clip(height, 0, 1)

    # Secondary micro-facet pitting
    num_cells_sec = 480
    points_sec = np.random.rand(num_cells_sec, 2) * size
    dists_sec = np.sqrt((grid_x_flat - points_sec[:, 0])**2 + (grid_y_flat - points_sec[:, 1])**2)
    min_dists_sec = np.min(dists_sec, axis=2)
    height_sec = (1.0 - np.power(np.clip(min_dists_sec / (max_r * 0.5), 0, 1), 1.2)) * 0.3

    height = np.maximum(height, height_sec)
    height = cv2.GaussianBlur(height, (3, 3), 0)

    # 3. Tangent Space Normal Map
    strength = 3.5
    grad_x = cv2.Sobel(height, cv2.CV_64F, 1, 0, ksize=3)
    grad_y = cv2.Sobel(height, cv2.CV_64F, 0, 1, ksize=3)
    nz = 1.0 / strength
    norm = np.sqrt(grad_x**2 + grad_y**2 + nz**2)
    nx, ny, nz_comp = -grad_x / norm, -grad_y / norm, nz / norm

    normal_map = np.zeros((size, size, 3), dtype=np.uint8)
    normal_map[..., 0] = np.clip((nx * 0.5 + 0.5) * 255, 0, 255).astype(np.uint8)
    normal_map[..., 1] = np.clip((ny * 0.5 + 0.5) * 255, 0, 255).astype(np.uint8)
    normal_map[..., 2] = np.clip((nz_comp * 0.5 + 0.5) * 255, 0, 255).astype(np.uint8)

    # 4. Precision Cavity / Edge Occlusion Mask
    mean_h = cv2.boxFilter(height, -1, (17, 17))
    ao = np.clip(1.0 - (mean_h - height) * 3.8, 0.0, 1.0)

    # 5. Stylized Albedo Palette Mapping (4-Stop Rich Earth Ramp)
    c_shadow = np.array([0.10, 0.06, 0.03])  # Deep crevice chocolate
    c_earth  = np.array([0.52, 0.30, 0.12])  # Terracotta body
    c_ochre  = np.array([0.84, 0.58, 0.20])  # Warm golden ochre
    c_peak   = np.array([0.98, 0.88, 0.56])  # Pale stone rim highlight

    light_factor = np.clip(height * 0.42 + ny * 0.38 + ao * 0.2, 0, 1)
    albedo = np.zeros((size, size, 3), dtype=float)

    mask1 = light_factor < 0.33
    mask2 = (light_factor >= 0.33) & (light_factor < 0.66)
    mask3 = light_factor >= 0.66

    t1 = light_factor[mask1] / 0.33
    for c in range(3):
        albedo[..., c][mask1] = c_shadow[c] * (1 - t1) + c_earth[c] * t1

    t2 = (light_factor[mask2] - 0.33) / 0.33
    for c in range(3):
        albedo[..., c][mask2] = c_earth[c] * (1 - t2) + c_ochre[c] * t2

    t3 = (light_factor[mask3] - 0.66) / 0.34
    for c in range(3):
        albedo[..., c][mask3] = c_ochre[c] * (1 - t3) + c_peak[c] * t3

    # Micro-grain breakup
    grain = np.random.normal(1.0, 0.04, (size, size))
    for c in range(3):
        albedo[..., c] *= grain

    albedo *= (0.28 + 0.72 * ao[..., None])
    albedo = np.clip(albedo * 255, 0, 255).astype(np.uint8)

    return albedo, normal_map, height, ao

if __name__ == "__main__":
    print("--- Starting Procedural Sediment Iteration Loop ---")

    target_fitness = 75.0
    max_iterations = 5
    best_fitness = -1.0
    best_assets = None

    # Automated refinement loop simulating Codex harness evaluation
    for iteration in range(1, max_iterations + 1):
        # Vary parameters slightly across iterations to zero in on optimal stylized detail
        current_warp = 40.0 + (iteration * 3.5)
        current_power = 1.5 + (iteration * 0.05)
        seed = 1337 + iteration * 17

        print(f"Iteration {iteration}/{max_iterations} (Warp: {current_warp:.1f}, Power: {current_power:.2f})...")
        albedo, normal, height, ao = generate_sediment_pass(size=1024, seed=seed, warp_strength=current_warp, facet_power=current_power)

        fitness, edge_s, contrast_s = evaluate_texture_quality(height, albedo, ao)
        print(f"  -> Evaluated Fitness Score: {fitness:.2f} (Edge: {edge_s:.1f}, Contrast: {contrast_s:.1f})")

        if fitness > best_fitness:
            best_fitness = fitness
            best_assets = (albedo, normal, height, ao)
            print(f"  -> New best asset profile captured!")

        if fitness >= target_fitness:
            print(f"Target artistic fidelity reached at iteration {iteration}!")
            break

    # Export final best asset set
    out_albedo, out_normal, out_height, out_ao = best_assets
    cv2.imwrite('sediment_albedo_production.png', cv2.cvtColor(out_albedo, cv2.COLOR_RGB2BGR))
    cv2.imwrite('sediment_normal_production.png', cv2.cvtColor(out_normal, cv2.COLOR_RGB2BGR))
    cv2.imwrite('sediment_height_production.png', (out_height * 255).astype(np.uint8))
    cv2.imwrite('sediment_ao_production.png', (out_ao * 255).astype(np.uint8))

    print("\nProduction PBR textures successfully generated and saved:")
    print("  * sediment_albedo_production.png")
    print("  * sediment_normal_production.png")
    print("  * sediment_height_production.png")
    print("  * sediment_ao_production.png")
