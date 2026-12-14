// Experiment only. 32 counter words, then 10 words per published row.
RWStructuredBuffer<int> g_contact;
uint contactBase(uint id) { return 32u + 10u * id; }
float2 contactVector(uint word) {
    return float2(asfloat(g_contact[word]), asfloat(g_contact[word+1u]));
}
void contactStore(uint word, float2 v) {
    g_contact[word]=asint(v.x);
    g_contact[word+1u]=asint(v.y);
}
void contactCount(uint word) {
    int old;
    InterlockedAdd(g_contact[word],1,old);
    if (old == 2147483647) recordError(512u,word,11u,0u);
}
float2 contactKick(uint base) {
    return float2(g_contact[base+7],g_contact[base+8]) / 67108864.0;
}
void contactAdd(uint id, int2 kick) {
    uint base=contactBase(id);
    int degree;
    InterlockedAdd(g_contact[base+9],1,degree);
    if (degree >= 12) {
        recordError(512u,uint(degree+1),12u,id);
        return;
    }
    // 12 * 2^26 fits signed int, even before cancellation.
    InterlockedAdd(g_contact[base+7],kick.x);
    InterlockedAdd(g_contact[base+8],kick.y);
}

// Width of the start-of-step candidate disk, independent of the force cutoff.
static const float contactSearchRadius=1.0;
static const float contactRowLimit=0.5;

bool contactExceeds(float2 reach, float budget) {
    // Axis aligned equality is exact. Reject an ambiguous rounded tie off axis.
    if (min(reach.x,reach.y)==0) return max(reach.x,reach.y)>budget;
    return dot(reach,reach)>=budget*budget;
}

void contactPairs(uint lane,uint groupIndex,bool verify) {
    Bucket group=g_buckets[groupIndex];
    if (lane>=group.count) return;
    uint i=g_rows[group.start+lane];
    Cold a=g_cold[i];
    if (a.material!=MaterialLiquid || a.volume!=0.25) return;
    uint base=contactBase(i);
    float2 x=contactVector(base);
    float2 d=contactVector(base+4);
    float2 endI=float2(g_hot[i].px,g_hot[i].py);
    uint counter=a.mass>0.5 ? 16u : 0u;
    float contactRadius=sqrt(a.volume);
    float2 lowI=0, highI=0;
    if (verify) {
        lowI=contactVector(base+2);
        highI=float2(asfloat(g_contact[base+6]),asfloat(g_contact[base+9]));
        if (length(endI-x)>contactRowLimit || contactExceeds(max(-lowI,highI),contactRowLimit))
            recordError(512u,0u,13u,i);
    }

    // Audit outside the force search too. Beyond this box even two opposite
    // maximum travels cannot bring centres to the contact distance.
    float reach=verify ? contactRadius+2.0*contactRowLimit : contactSearchRadius;
    int2 lo=int2(max(floor(x-reach),float2(0)))/6;
    int2 hi=int2(ceil(x+reach))/6;
    for (int by=lo.y;by<=hi.y;++by) for (int bx=lo.x;bx<=hi.x;++bx) {
        uint key=uint(by)*g_sparse.bucketColumns+uint(bx);
        if (uint(bx)>=g_sparse.bucketColumns || key>=g_sparse.bucketKeys) continue;
        SparseIndex entry=g_bucketIndex[key];
        if (entry.generation!=g_sparse.generation) continue;
        if (entry.slot>=g_sparse.bucketCapacity) {
            recordError(512u,key,14u,i);
            return;
        }
        SparseBucket bucket=g_activeBuckets[entry.slot];
        if (bucket.key!=key || bucket.rowStart>g_sparse.rows ||
            bucket.count>g_sparse.rows-bucket.rowStart || bucket.count!=bucket.inserted) {
            recordError(512u,key,15u,i);
            return;
        }
        for (uint p=0;p<bucket.count;++p) {
            uint j=g_rows[bucket.rowStart+p];
            if (j>=g_sparse.rows) {
                recordError(512u,key,16u,i);
                return;
            }
            if (j<=i) continue;
            uint other=contactBase(j);
            float2 sep=x-contactVector(other);
            float r2=dot(sep,sep);
            if (any(abs(sep)>reach)) continue;
            if (!verify && r2>contactSearchRadius*contactSearchRadius) continue;
            Cold b=g_cold[j];
            if (b.material!=MaterialLiquid || b.volume!=0.25 || a.mass!=b.mass ||
                a.propertyRow!=b.propertyRow) continue;
            // Before the terrain-link and radial filters: a pair excluded at
            // the start cannot certify its own absence from the swept shell.
            if (verify) {
                float2 lowJ=contactVector(other+2);
                float2 highJ=float2(asfloat(g_contact[other+6]),asfloat(g_contact[other+9]));
                float2 excursion=max(highI-lowJ,highJ-lowI);
                if (contactExceeds(excursion,contactSearchRadius-contactRadius)) {
                    if (recordError(512u,j,18u,i,0xffffffffu)) {
                        contactStore(8,sep); contactStore(10,excursion);
                        contactStore(12,endI-x); contactStore(14,float2(g_hot[j].px,g_hot[j].py)-contactVector(other));
                    }
                }
                if (r2>contactSearchRadius*contactSearchRadius) continue;
            }
            float hit;
            TerrainFeature feature;
            if (g_environment.hasTerrain!=0u && r2>0 && terrainSweep(x,-sep,i,hit,feature)) continue;

            float distance=sqrt(r2);
            float rc=0.5*(sqrt(a.volume)+sqrt(b.volume));
            uint tie=((i*2654435761u)^(j*2246822519u))>>30;
            float2 normal=distance>0 ? sep/distance :
                (tie<2u ? float2(1,0) : float2(0,1))*(tie%2u==0u ? 1.0 : -1.0);
            float2 relative=d-contactVector(other+4);
            float approach=dot(relative,normal);
            if (verify) {
                float2 endJ=float2(g_hot[j].px,g_hot[j].py);
                float2 after=endI-endJ;
                float2 motion=after-sep;
                float t=saturate(-dot(sep,motion)/max(dot(motion,motion),1e-20));
                float closest=length(sep+t*motion);
                // Never apply a grazing tolerance to a reversal of centre order.
                bool crossed=distance>0 && dot(after,sep)<0 && closest<rc;
                float resolution=0;
                if (!crossed && distance>rc && length(after)>rc && closest<rc) {
                    // Two rounded binary32 centres per relative endpoint, each
                    // at most half an ULP. Interpolation is a convex combination.
                    float2 peak=max(max(abs(x),abs(contactVector(other))),max(abs(endI),abs(endJ)));
                    float2 spacing=asfloat(asuint(peak)&0x7f800000u)*exp2(-23.0);
                    // For a fixed clamped t, allow eight binary32 unit roundoffs
                    // for the relative chord evaluation and length near rc.
                    resolution=length(spacing)+8.0*exp2(-24.0);
                    crossed=rc-closest>resolution;
                }
                if (crossed) {
                    if (recordError(512u,j,17u,i,0xffffffffu)) {
                        contactStore(26,float2(closest,rc));
                        contactStore(28,float2(resolution,dot(after,sep)));
                    }
                }
                if (distance<=rc && approach<0 &&
                    dot(relative+contactKick(base)-contactKick(other),normal)>=0) contactCount(counter+6);
                continue;
            }

            float before=dot(contactVector(base+2)-contactVector(other+2),normal);
            if (before<0) {
                uint bin=counter+(distance<=rc ? 2u : 0u);
                contactCount(bin);
                if (approach>=0) {
                    contactCount(bin+1u);
                    if (distance>rc && (asfloat(g_contact[base+6])>1 || asfloat(g_contact[other+6])>1))
                        contactCount(counter+7);
                }
            }
            if (distance>rc) continue;
            contactCount(counter+4);
            if (approach<0) contactCount(counter+5);
            bool heavy=a.mass>0.5;
            float dt=g_parameters.deltaTime;
            float spring=heavy ? 19600.0 : 28000.0;
            float damping=heavy ? 5.6 : 2.0;
            float kick=max(0.0,dt*dt*spring*(rc-distance)-dt*damping*approach);
            if (!isfinite(kick) || kick>1.0) {
                recordError(512u,j,19u,i);
                return;
            }
            int2 impulse=int2(round(67108864.0*kick*normal));
            contactAdd(i,impulse);
            contactAdd(j,-impulse);
        }
    }
}
