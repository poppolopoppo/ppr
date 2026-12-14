// Experiment only. 32 counter words, then 10 words per published row.
RWStructuredBuffer<int> g_trial;
uint trialBase(uint id) { return 32u + 10u * id; }
float2 trialVector(uint word) {
    return float2(asfloat(g_trial[word]), asfloat(g_trial[word+1u]));
}
void trialStore(uint word, float2 v) {
    g_trial[word]=asint(v.x);
    g_trial[word+1u]=asint(v.y);
}
void trialCount(uint word) {
    int old;
    InterlockedAdd(g_trial[word],1,old);
    if (old == 2147483647) recordError(512u,word,11u,0u);
}
float2 trialKick(uint base) {
    return float2(g_trial[base+7],g_trial[base+8]) / 67108864.0;
}
void trialAdd(uint id, int2 kick) {
    uint base=trialBase(id);
    int degree;
    InterlockedAdd(g_trial[base+9],1,degree);
    if (degree >= 12) {
        recordError(512u,uint(degree+1),12u,id);
        return;
    }
    // 12 * 2^26 fits signed int, even before cancellation.
    InterlockedAdd(g_trial[base+7],kick.x);
    InterlockedAdd(g_trial[base+8],kick.y);
}

void trialPairs(uint lane,uint groupIndex,bool verify) {
    Bucket group=g_buckets[groupIndex];
    if (lane>=group.count) return;
    uint i=g_rows[group.start+lane];
    Cold a=g_cold[i];
    if (a.material!=MaterialLiquid || a.volume!=0.25) return;
    uint base=trialBase(i);
    float2 x=trialVector(base);
    float2 d=trialVector(base+4);
    float2 endI=float2(g_hot[i].px,g_hot[i].py);
    uint counter=a.mass>0.5 ? 16u : 0u;
    if (verify && length(endI-x)>0.5) recordError(512u,0u,13u,i);

    // Any pair able to cross has initial separation <= 1 under the
    // checked half-cell endpoint travel limit. No fixed neighbour list.
    int2 lo=max(int2(0),int2(floor((x-1.0)/6.0)));
    int2 hi=int2(floor((x+1.0)/6.0));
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
            uint other=trialBase(j);
            float2 sep=x-trialVector(other);
            float r2=dot(sep,sep);
            if (r2>1.0) continue;
            Cold b=g_cold[j];
            if (b.material!=MaterialLiquid || b.volume!=0.25 || a.mass!=b.mass ||
                a.propertyRow!=b.propertyRow) continue;
            float hit;
            TerrainFeature feature;
            if (g_environment.hasTerrain!=0u && r2>0 && terrainSweep(x,-sep,i,hit,feature)) continue;

            float distance=sqrt(r2);
            float rc=0.5*(sqrt(a.volume)+sqrt(b.volume));
            uint tie=((i*2654435761u)^(j*2246822519u))>>30;
            float2 normal=distance>0 ? sep/distance :
                (tie<2u ? float2(1,0) : float2(0,1))*(tie%2u==0u ? 1.0 : -1.0);
            float2 relative=d-trialVector(other+4);
            float approach=dot(relative,normal);
            if (verify) {
                float2 after=endI-float2(g_hot[j].px,g_hot[j].py);
                float2 motion=after-sep;
                float t=saturate(-dot(sep,motion)/max(dot(motion,motion),1e-20));
                float closest=length(sep+t*motion);
                if ((distance>0 && dot(after,sep)<0 && closest<rc) ||
                    (distance>rc && length(after)>rc && closest<rc)) {
                    recordError(512u,j,17u,i);
                }
                if (distance<=rc && approach<0 &&
                    dot(relative+trialKick(base)-trialKick(other),normal)>=0) trialCount(counter+6);
                continue;
            }

            float before=dot(trialVector(base+2)-trialVector(other+2),normal);
            if (before<0) {
                uint bin=counter+(distance<=rc ? 2u : 0u);
                trialCount(bin);
                if (approach>=0) {
                    trialCount(bin+1u);
                    if (distance>rc && (asfloat(g_trial[base+6])>1 || asfloat(g_trial[other+6])>1))
                        trialCount(counter+7);
                }
            }
            if (distance>rc) continue;
            trialCount(counter+4);
            if (approach<0) trialCount(counter+5);
            if (length(relative)>0.05) recordError(512u,j,18u,i);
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
            trialAdd(i,impulse);
            trialAdd(j,-impulse);
        }
    }
}
