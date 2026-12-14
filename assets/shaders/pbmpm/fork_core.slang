// Selected ErikSom/pbmpm 859c449 numerical/storage core.
// BSD-3-Clause notice: LICENSE.md. Arithmetic expressions are retained verbatim.
// Engine-only hooks preserve the no-hook conformance order.
struct Hot {
    float px, py, dx, dy; SourceMatrix F, D; float J, logJp, lambda, enabled;
#ifdef PBMPM_ENGINE_PARTICLE_ROWS
    float compaction, solidFraction;
#endif
};
#if defined(PBMPM_ENGINE_PARTICLE_ROWS) && defined(PBMPM_CONFORMANCE_PARTICLE_ROWS)
#error Select exactly one PBMPM particle row ABI
#elif defined(PBMPM_ENGINE_PARTICLE_ROWS)
struct Cold { float mass, volume, material, r, g, b; uint propertyRow; };
#elif defined(PBMPM_CONFORMANCE_PARTICLE_ROWS)
struct Cold { float mass, volume, material, r, g, b; };
#else
#error Explicit PBMPM particle row ABI selection required
#endif
#if (defined(PBMPM_ENGINE_ADAPTERS) || defined(PBMPM_SPARSE_STORAGE)) && !defined(PBMPM_ENGINE_PARTICLE_ROWS)
#error Engine solver and maintenance require the engine particle row ABI
#endif
struct Bucket { uint start, count, x, y; };
ConstantBuffer<Parameters> g_parameters;
#ifdef PBMPM_ENGINE_ADAPTERS
struct RadialForce {
    float centerX, centerY, radius, acceleration;
    float gravityScale, viscosityScale, stepLimit;
    uint padding;
};
ConstantBuffer<RadialForce> g_radial_force;

// Velocity is stored as v*dt in cells. Keep the original value below
// the ceiling. Round inward when normalizing; never mask a nonfinite row.
float2 boundedMotion(float2 motion, float limit) {
    float squared = dot(motion, motion);
    if (squared < limit * limit || !all(isfinite(motion))) return motion;
    if (motion.x == 0.0 || motion.y == 0.0) return clamp(motion, -limit, limit);
    if (!isfinite(squared)) {
        motion /= max(abs(motion.x), abs(motion.y));
        squared = dot(motion, motion);
    }

    return motion * ((limit * 0.9999995) * rsqrt(squared));
}
// Immutable per-substance rows; referenceDensity describes physical inventory
// and deliberately does not rescale the normalized liquid state.
struct MaterialProperties {
    uint substanceId, family;
    float elasticityRatio, elasticRelaxation, liquidRelaxation, liquidViscosity;
    float frictionAngle, plasticity, referenceDensity, sandYieldRatio;
    float cohesion, cap, tension, cohesionHardening, capHardening;
    float solidFraction0, compactionRate, solidExponent, denseEpsilon;
};
StructuredBuffer<MaterialProperties> g_properties;
#define PBMPM_COEFFICIENTS coefficients
#else
#define PBMPM_COEFFICIENTS g_parameters
#endif
RWStructuredBuffer<Hot> g_hot;
StructuredBuffer<Cold> g_cold;
#ifdef PBMPM_ENGINE_ADAPTERS
MaterialProperties particleProperties(uint row) {
    uint index = g_cold[row].propertyRow;
    if (index != 0xffffffffu) return g_properties[index];

    // Explicit profile-only compatibility path for source/Phase A fixtures.
    MaterialProperties result = {0u, uint(g_cold[row].material),
        g_parameters.elasticityRatio, g_parameters.elasticRelaxation,
        g_parameters.liquidRelaxation, g_parameters.liquidViscosity,
        g_parameters.frictionAngle, g_parameters.plasticity, 1.0,
        g_parameters.elasticityRatio, 0.05, 0.2, 0.02, 0.2, 0.5, 0.3, 0.5, 2.0, 0.01};
    return result;
}
#endif
StructuredBuffer<StaticShape> g_shapes;
#ifndef PBMPM_SPARSE_STORAGE
StructuredBuffer<int> g_gridSrc;
RWStructuredBuffer<int> g_gridDst;
RWStructuredBuffer<uint> g_budget;
#endif
RWStructuredBuffer<uint> g_errors;
#ifndef PBMPM_SPARSE_STORAGE
RWStructuredBuffer<uint> g_counts;
RWStructuredBuffer<uint> g_insertCounts;
RWStructuredBuffer<uint> g_starts;
#endif
RWStructuredBuffer<uint> g_rows;
#ifndef PBMPM_SPARSE_STORAGE
RWStructuredBuffer<uint> g_allocator;
RWStructuredBuffer<uint> g_args;
#endif
RWStructuredBuffer<Bucket> g_buckets;
groupshared int s_src[256];
groupshared int s_dst[256];

Particle loadParticle(uint row) {
    Hot h = g_hot[row];
    Cold c = g_cold[row];
    Particle p = {h.px,h.py,h.dx,h.dy,h.F,h.D,h.J,c.mass,c.material,c.volume,h.lambda,h.logJp,c.r,c.g,c.b,h.enabled,0.0,0.3};
#ifdef PBMPM_ENGINE_PARTICLE_ROWS
    p.compaction = h.compaction;
    p.solidFraction = h.solidFraction;
#endif

    return p;
}

void saveParticle(uint row, Particle p) {
    Hot h = {p.positionX,p.positionY,p.displacementX,p.displacementY,p.deformationGradient,
        p.deformationDisplacement,p.liquidDensity,p.logJp,p.lambda,p.enabled
#ifdef PBMPM_ENGINE_PARTICLE_ROWS
        ,p.compaction,p.solidFraction
#endif
    };
    g_hot[row] = h;
}

int checkedEncode(float value, uint row, uint field) {
    float scaled = value*float(g_parameters.fixedPointMultiplier);
    if (!isfinite(scaled) || scaled<=-2147483648.0 || scaled>=2147483648.0) {
        fail(2u,row,field); return 0;
    }

    return int(scaled);
}

// WGSL2026-10-21 section15.7.6: finite f32-to-i32 endpoints must also be
// representable as f32. Only the nonaccumulating source node stores use this.
// Scatter retains checkedEncode and its separate absolute-sum proof below.
int checkedEncodeNode(float value, uint node, uint field) {
    float scaled = value*float(g_parameters.fixedPointMultiplier);
    if (!isfinite(scaled)) {
        failNode(node,field);
        return 0;
    }

    return int(clamp(scaled,-2147483648.0,2147483520.0));
}

float decodeWord(int value) { return float(value)/float(g_parameters.fixedPointMultiplier); }

#ifndef PBMPM_SPARSE_STORAGE
void scatterChecked(uint localAddress, uint globalAddress, float value, uint row, uint field) {
    int encoded = checkedEncode(value,row,field);
    uint magnitude = uint(encoded<0 ? -encoded : encoded);
    uint before;
    InterlockedAdd(g_budget[globalAddress],0u,before);
    for (;;) {
        if (magnitude>0x7fffffffu-before) {
#ifdef PBMPM_ENGINE_ADAPTERS
            recordError(4u,globalAddress/4u,field,row);
#else
            fail(4u,row,field);
#endif
            return;
        }

        uint observed;
        InterlockedCompareExchange(g_budget[globalAddress],before,before+magnitude,observed);
        if (observed==before) break;
        before=observed;
    }

    // Global absolute reservation precedes the local signed sum. Every shared
    // subset and the eventual global merge are bounded by the same INT_MAX proof.
    InterlockedAdd(s_dst[localAddress],encoded);
}
#endif

SvdResult forkSvd(SourceMatrix m) {
    float E=(m.c0x+m.c1y)*0.5, F=(m.c0x-m.c1y)*0.5;
    float G=(m.c0y+m.c1x)*0.5, H=(m.c0y-m.c1x)*0.5;
    float Q=sqrt(E*E+H*H), R=sqrt(F*F+G*G);
    float a1=F==0 && G==0 ? 0.0 : atan2(G,F);
    float a2=E==0 && H==0 ? 0.0 : atan2(H,E);
    SvdResult result={rotation((a2+a1)*0.5),float2(Q+R,Q-R),rotation((a2-a1)*0.5)};
    return result;
}

Particle constraint(Particle p
#ifdef PBMPM_ENGINE_ADAPTERS
    , uint row
#endif
) {
#ifdef PBMPM_ENGINE_ADAPTERS
    MaterialProperties coefficients = particleProperties(row);
    if (p.material == MaterialLiquid) coefficients.liquidViscosity *= g_radial_force.viscosityScale;
#endif
    SourceMatrix D = p.deformationDisplacement;
    if (p.material == MaterialLiquid) {
        SourceMatrix deviatoric = scale(add(D, transposed(D)), -1.0);
        D = add(D, scale(deviatoric, PBMPM_COEFFICIENTS.liquidViscosity * 0.5));

        float alpha = 0.5 * (1.0 / p.liquidDensity - trace(D) - 1.0);
        D = add(D, scale(identity(), PBMPM_COEFFICIENTS.liquidRelaxation * alpha));
    } else if (p.material == MaterialElastic || p.material == MaterialVisco || p.material == MaterialSand
#ifdef PBMPM_ENGINE_ADAPTERS
        || p.material == MaterialCohesive || p.material == MaterialCompacting
#endif
    ) {
        SourceMatrix F = product(add(identity(), D), p.deformationGradient);
        SvdResult decomposition = forkSvd(F);
        bool sand = p.material == MaterialSand;
#ifdef PBMPM_ENGINE_ADAPTERS
        bool calibrated = p.material == MaterialCohesive || p.material == MaterialCompacting;
        if (calibrated) {
            // Constraint-target coupling in calibration space, not a stress
            // derivation. Freeze history AND its strength during this projection;
            // only integration may advance C/phi.
            float C = p.compaction;
            float phi = p.solidFraction;
            uint rejection = calibratedReturn(decomposition.Sigma, C, phi, p.logJp, coefficients, false);
            if (rejection != 0u) {
                rejectCalibrated(rejection, row, decomposition.Sigma, C, phi, p.logJp, coefficients, false);
                return p;
            }
        }
#endif
        if (sand && p.logJp == 0.0) {
            decomposition.Sigma = clamp(decomposition.Sigma, float2(1.0), float2(1000.0));
        }

        float df = determinant(F);
        float cdf = clamp(abs(df), 0.1, sand ? 1.0 : 1000.0);
        SourceMatrix Q = scale(F, 1.0 / (sign(df) * sqrt(cdf)));
        SourceMatrix target = sand
#ifdef PBMPM_ENGINE_ADAPTERS
                                  || calibrated
#endif
                                  ? product(product(decomposition.U, diagonal(decomposition.Sigma)), decomposition.Vt)
                                  : product(decomposition.U, decomposition.Vt);
        target = add(scale(target, PBMPM_COEFFICIENTS.elasticityRatio), scale(Q, 1.0 - PBMPM_COEFFICIENTS.elasticityRatio));
        SourceMatrix difference = subtract(subtract(product(target, inverted(p.deformationGradient)), identity()), D);
        D = add(D, scale(difference, PBMPM_COEFFICIENTS.elasticRelaxation));

        if (sand) {
            SourceMatrix deviatoric = scale(add(D, transposed(D)), -1.0);
            D = add(D, scale(deviatoric, PBMPM_COEFFICIENTS.liquidViscosity * 0.5));
        }
    }

    p.deformationDisplacement = D;
    return p;
}

#ifdef PBMPM_ENGINE_ADAPTERS
// Match the existing integration singular-value band [0.1, 10000]. Merely
// bounding exp to FLT_MAX is insufficient: reconstruction sums products and
// forkSvd squares matrix components. This band keeps those operations far below
// FLT_MAX and avoids near-zero reconstructed determinants. It is a numerical
// projection bound, not an extra yield surface or a guarantee for arbitrary D.
float2 boundedProjectionExp(float2 projected) {
    return clamp(exp(clamp(projected, float2(log(0.1)), float2(log(10000.0)))),
                 float2(0.1), float2(10000.0));
}

// ------------------------------------------------------------------
// adapter-only calibration-space cap and shear returns
// ------------------------------------------------------------------

// H is the legacy sand reservoir. New-family admission requires H=0 and
// this return leaves it zero; C and phi are separate irreversible histories.
// No stress mapping or dissipation claim is implied by these projections.
// Flag-8 witness fields (22/23 also name the semantic C/phi words):
// 22 C domain; 23 phi domain; 24 projected exponent domain (exp(projected));
// 25 ellipse ratio/radicand; 26 cohesive cap D; 27 singular values; 28 legacy H;
// 29 trial trace t; 30 trial deviatoric norm n; 31 friction denominator;
// 32 reserved; 33 input porosity cap D; 34 phi increment;
// 35 strength phi; 36 reserved; 37 updated porous cap D;
// 38 cohesion c/shear edge; 39 projection divisor n. Zero means accepted.
uint calibratedReturn(inout float2 sigma, inout float C, inout float phi,
                      float H, MaterialProperties a, bool updateHistory = true) {
    if (!all(isfinite(sigma)) || any(sigma <= 0.0)) return 27u;
    if (H != 0.0) return 28u;
    if (!isfinite(C) || C < 0.0) return 22u;

    bool porous = a.family == uint(MaterialCompacting);
    float phiDense = 1.0-a.denseEpsilon;
    // Four FP32 relative epsilons cover a few ulps from the dense subtraction,
    // division and history update. This is a rounding band, not extra porosity.
    float denseTolerance = 4.0 * 1.1920928955078125e-7 * phiDense;
    if (!isfinite(phi) || phi < a.solidFraction0 ||
        phi > phiDense + (porous ? denseTolerance : 0.0)) return 23u;

    float2 e = log(sigma);
    float trial = e.x + e.y + H;
    float2 dev = e - trial*0.5;
    float n = length(dev);
    float sine = sin(a.frictionAngle / 180.0 * 3.14159);
    float denominator = 3.0-sine;
    if (!isfinite(trial)) return 29u;
    if (!isfinite(n)) return 30u;
    if (!isfinite(denominator) || denominator <= 0.0) return 31u;

    float alpha = sqrt(2.0/3.0)*2.0*sine/denominator;
    float cohesion = a.cohesion;
    float cap = a.cap;
    // Fixed solid content gives V_dense/V = phi/phiDense. Porosity, not
    // the exponent band, bounds compression: t >= log(phi/phiDense).
    float maxCap = log(phiDense/phi);
    if (!isfinite(maxCap)) return 33u;
    float nextC = C;
    float nextPhi = phi;
    float returned = min(trial, a.tension);
    bool dense = porous && (phi >= phiDense-denseTolerance || maxCap <= 0.0);
    if (!porous) {
        cap += a.capHardening*C;
        if (!isfinite(cap) || cap <= 0.0) return 26u;

        cap = min(cap, maxCap);
        returned = max(returned, -cap);
        if (updateHistory) nextC = max(C, -min(returned, 0.0));
        cohesion += a.cohesionHardening*nextC;
    } else {
        if (updateHistory) nextPhi = min(nextPhi, phiDense);

        if (!dense) {
            cap = maxCap;

            returned = max(returned, -cap);
            if (updateHistory) {
                // Exact bounded relaxation of remaining compactable porosity:
                // phi' = phi + (phiMax-phi)*(1-exp(-beta*plasticCompression)).
                // Sustained load approaches phiMax; no finite step overshoots.
                // A positive rate-product overflow means complete saturation,
                // not an undefined history update (exp(-infinity) is zero).
                float remaining = (1.0-a.denseEpsilon)-phi;
                float increment = remaining * (1.0-exp(-a.compactionRate*max(0.0, returned-trial)));
                if (!isfinite(increment)) return 34u;

                nextPhi = clamp(phi+increment, a.solidFraction0, 1.0-a.denseEpsilon);
            }
        }

        cap = log(phiDense/nextPhi);
        if (!isfinite(cap)) return 37u;

        dense = dense || nextPhi >= phiDense-denseTolerance || cap <= 0.0;
        float strengthPhi = dense ? phiDense : nextPhi;
        if (!isfinite(strengthPhi) || strengthPhi <= 0.0 || strengthPhi >= 1.0) return 35u;

        // pow on a positive base <=1 with nonnegative finite exponent cannot overflow.
        cohesion *= pow(strengthPhi, a.solidExponent);
        if (dense) cap = 0.0;

        // Re-evaluate after history commits: D_eff tends to zero at phiDense.
        // The dense cone permits shear but refuses further volume compression.
        returned = max(returned, -cap);
    }

    float edge = alpha*max(-returned, 0.0)+cohesion;
    if (!isfinite(cohesion) || !isfinite(edge) || edge < 0.0) return 38u;

    if (porous && !dense && returned <= 0.0) {
        // The cap denominator is guarded above, before this division.
        float ratio = -returned/cap;
        if (!isfinite(ratio)) return 25u;

        // Yield-surface membership belongs to the return, not admission.
        // The axial cap has already projected returned; division can still
        // round its boundary ratio above one. Project the ratio before squaring,
        // equivalently to sqrt(max(0, 1-ratio*ratio)) for a finite nonnegative ratio.
        float projectedRatio = min(ratio, 1.0);
        float radicand = 1.0-projectedRatio*projectedRatio;
        if (!isfinite(radicand) || radicand < 0.0) return 25u;

        edge *= sqrt(radicand);
    }

    if (n > edge) {
        if (!isfinite(n) || n <= 0.0) return 39u;

        dev *= edge/n;
    }

    float2 projected = dev + returned*0.5;
    // The exponent band is only a numerical backstop. A physical return still
    // outside it is a defect, reported rather than silently changing its volume.
    if (!all(isfinite(projected)) || any(projected < float2(log(0.1))) ||
        any(projected > float2(log(10000.0)))) return 24u;

    sigma = boundedProjectionExp(projected);
    C = nextC;
    phi = nextPhi;
    return 0u;
}
#endif
Particle integration(Particle p, uint row) {
#ifdef PBMPM_ENGINE_ADAPTERS
    MaterialProperties coefficients = particleProperties(row);
#endif
    if (p.material == MaterialLiquid) {
        p.liquidDensity *= trace(p.deformationDisplacement) + 1.0;
        p.liquidDensity = max(p.liquidDensity, 0.05);
    } else {
#ifdef PBMPM_ENGINE_ADAPTERS
        // Adapter-only operand snapshot: rejecting a derived operand leaves this
        // particle's step state unchanged. The source path keeps its arithmetic.
        SourceMatrix stepGradient = p.deformationGradient;
        float stepLogJp = p.logJp;
#endif
        p.deformationGradient = product(add(identity(), p.deformationDisplacement), p.deformationGradient);
        SvdResult decomposition = forkSvd(p.deformationGradient);
        bool calibrated = false;
#ifdef PBMPM_ENGINE_ADAPTERS
        calibrated = p.material == MaterialCohesive || p.material == MaterialCompacting;
        if (calibrated) {
            uint rejection = calibratedReturn(decomposition.Sigma, p.compaction, p.solidFraction, p.logJp, coefficients);
            if (rejection != 0u) {
                p.deformationGradient = stepGradient;
                rejectCalibrated(rejection, row, decomposition.Sigma, p.compaction, p.solidFraction, p.logJp, coefficients, true);
                return p;
            }
        }
#endif
        if (!calibrated) decomposition.Sigma = clamp(decomposition.Sigma, float2(0.1), float2(10000.0));
        if (p.material == MaterialSand) {
            float sinPhi = sin(PBMPM_COEFFICIENTS.frictionAngle / 180.0 * 3.14159);
            float alpha = sqrt(2.0 / 3.0) * 2.0 * sinPhi / (3.0 - sinPhi);
            float2 eDiag = log(max(abs(decomposition.Sigma), float2(1e-6)));
            float traceE = eDiag.x + eDiag.y + p.logJp;
            float2 eHat = eDiag - traceE / 2.0;
            float frobenius = length(eHat);
            if (traceE >= 0.0) {
                decomposition.Sigma = float2(1.0);
                p.logJp = 0.5 * traceE;
            } else {
                p.logJp = 0.0;
#ifdef PBMPM_ENGINE_ADAPTERS
                // Compatibility calibration, not a Lamé modulus ratio.
                float deltaGamma = frobenius + (coefficients.sandYieldRatio + 1.0) * traceE * alpha;
#else
                float deltaGamma = frobenius + (g_parameters.elasticityRatio + 1.0) * traceE * alpha;
#endif
#ifdef PBMPM_ENGINE_ADAPTERS
                // Reject NaN before the branch can silently bypass projection.
                if (!isfinite(deltaGamma)) {
                    p.deformationGradient = stepGradient;
                    p.logJp = stepLogJp;
                    recordError(8u, 0xffffffffu, 17u, row);
                    return p;
                }
#endif
                if (deltaGamma > 0.0) {
#ifdef PBMPM_ENGINE_ADAPTERS
                    // The projection divides by the deviatoric norm and then
                    // exponentiates that ratio. A huge but finite logJp can make
                    // length() overflow; an unusable divisor still rejects.
                    if (!isfinite(frobenius) || frobenius == 0.0) {
                        p.deformationGradient = stepGradient;
                        p.logJp = stepLogJp;
                        recordError(8u, 0xffffffffu, 17u, row);
                        return p;
                    }

                    float projectedX = eDiag.x - deltaGamma / frobenius * (eDiag.x - traceE * 0.5);
                    float projectedY = eDiag.y - deltaGamma / frobenius * (eDiag.y - traceE * 0.5);
                    if (!isfinite(projectedX) || !isfinite(projectedY)) {
                        p.deformationGradient = stepGradient;
                        p.logJp = stepLogJp;
                        recordError(8u, 0xffffffffu, 17u, row);
                        return p;
                    }

                    decomposition.Sigma = boundedProjectionExp(float2(projectedX, projectedY));
#else
                    decomposition.Sigma = exp(eDiag - deltaGamma / frobenius * (eDiag - traceE * 0.5));
#endif
                }
            }
        } else if (p.material == MaterialVisco) {
            float yieldSurface = exp(1.0 - PBMPM_COEFFICIENTS.plasticity);
            float J = decomposition.Sigma.x * decomposition.Sigma.y;
#ifdef PBMPM_ENGINE_ADAPTERS
            // Profile admission already bounds yieldSurface; a nonfinite or
            // vanishing derived operand still has no usable plastic state.
            if (!isfinite(yieldSurface) || yieldSurface <= 0.0 || !isfinite(J) || J == 0.0) {
                p.deformationGradient = stepGradient;
                recordError(8u, 0xffffffffu, 16u, row);
                return p;
            }

            if (!isfinite(1.0 / yieldSurface)) {
                p.deformationGradient = stepGradient;
                recordError(8u, 0xffffffffu, 16u, row);
                return p;
            }
#endif
            decomposition.Sigma = clamp(decomposition.Sigma, float2(1.0 / yieldSurface), float2(yieldSurface));
            float newJ = decomposition.Sigma.x * decomposition.Sigma.y;
#ifdef PBMPM_ENGINE_ADAPTERS
            // The denominator must exist, but J/newJ need not fit in float:
            // log(sigma) + (log(J)-log(newJ))/2 evaluates the same scaling
            // without overflowing that intermediate quotient.
            if (!isfinite(newJ) || newJ == 0.0) {
                p.deformationGradient = stepGradient;
                recordError(8u, 0xffffffffu, 16u, row);
                return p;
            }

            decomposition.Sigma = boundedProjectionExp(log(decomposition.Sigma) + 0.5 * (log(J) - log(newJ)));
#else
            decomposition.Sigma *= sqrt(J / newJ);
#endif
        }

        p.deformationGradient = product(product(decomposition.U, diagonal(decomposition.Sigma)), decomposition.Vt);
    }

    float2 transport=float2(p.displacementX,p.displacementY);
#if defined(PBMPM_ENGINE_ADAPTERS) && !defined(PBMPM_EXPERIMENTAL_CONTACT)
    transport=boundedMotion(transport,g_radial_force.stepLimit);
#endif
#ifndef PBMPM_EXPERIMENTAL_CONTACT
    float2 position=float2(p.positionX,p.positionY)+transport;
#ifdef PBMPM_ENGINE_ADAPTERS
    // Reject before any terrain/stencil index conversion; no stabilization.
    if (!all(isfinite(position))) {
        recordError(8u,0xffffffffu,0xffffffffu,row);
        return p;
    }
#endif
#endif
    float2 d=transport;
    d.y-=float(g_parameters.gridHeight)*g_parameters.gravityStrength*g_parameters.deltaTime*g_parameters.deltaTime;
#ifdef PBMPM_ENGINE_ADAPTERS
    // The source/no-force path retains its arithmetic. Acceleration enters only
    // integration (iteration1), after gather and before endpoint constraints.
    if (g_radial_force.acceleration != 0.0) {
        float2 offset = float2(p.positionX, p.positionY) - float2(g_radial_force.centerX, g_radial_force.centerY);
        float squaredDistance = dot(offset, offset);
        if (squaredDistance > 0.0 && squaredDistance < g_radial_force.radius * g_radial_force.radius) {
            float distance = sqrt(squaredDistance);
            float falloff = 1.0 - distance / g_radial_force.radius;
            float stepAcceleration = g_radial_force.acceleration * g_parameters.deltaTime * g_parameters.deltaTime;
            float2 impulse = (offset / distance) * (falloff * falloff * stepAcceleration);
#ifdef PBMPM_EXPERIMENTAL_CONTACT
            d += impulse;
#else
            d += boundedMotion(impulse, 0.5 * g_radial_force.stepLimit);
#endif
        }
    }
#endif

#ifdef PBMPM_EXPERIMENTAL_CONTACT
    // Both PIC carry and the swept endpoint start from the same free leg.
    // Constraint corrections must not be truncated back into geometry.
    transport=boundedMotion(d,g_radial_force.stepLimit);
    d=transport;
    float2 position=float2(p.positionX,p.positionY)+transport;
    if (!all(isfinite(position))) {
        recordError(8u,0xffffffffu,0xffffffffu,row);
        return p;
    }
#endif
    for (uint i=0;i<g_parameters.shapeCount;++i) {
        Contact contact=collide(g_shapes[i],position);
        if (contact.collides) d-=contact.penetration*contact.normal;
    }

#ifdef PBMPM_ENGINE_ADAPTERS
    // Terrain transport/recovery is geometric and must not enter F/D/J or be
    // added to next-step motion. The no-adapter conformance path is unchanged.
    engineEndpointContacts(float2(p.positionX,p.positionY),transport,position,d,row);
#ifndef PBMPM_EXPERIMENTAL_CONTACT
    d=boundedMotion(d,g_radial_force.stepLimit);
#endif
#endif
    position=guardian(position,uint2(g_parameters.gridWidth,g_parameters.gridHeight),3.0);
#ifdef PBMPM_ENGINE_ADAPTERS
    terrainValidatePosition(position,row);
#endif
    p.positionX=position.x; p.positionY=position.y; p.displacementX=d.x; p.displacementY=d.y;
    return p;
}
