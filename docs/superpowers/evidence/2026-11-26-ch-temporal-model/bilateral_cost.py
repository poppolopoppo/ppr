"""Isolated GL guide build and 512² immutable-input DC pass, not a frame time."""
import ctypes as ct
import ctypes.util

import numpy as np
from OpenGL import GL as gl
from OpenGL.GL import shaders

from bilateral_grid import ROOT, Y, filtered, guides
import buried


BUILD = """
layout(std430,binding=0) readonly buffer Materials { uint mat[]; };
layout(std430,binding=1) readonly buffer Exposure { uint expword[]; };
layout(std430,binding=2) writeonly buffer Guides { uint guide[]; };
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    int centre = 2*p.x+2048*p.y;
    uint material = mat[centre]&65535u;
    bool eligible = material != 0u, pinned = false;
    float distanceSum = 0;
    for (int j=0;j<2;++j) for (int i=0;i<2;++i) {
        int k=centre+1024*j+i;
        uint w=expword[k];
        ivec2 offset=ivec2(bitfieldExtract(int(w),0,11),bitfieldExtract(int(w),11,11));
        eligible = eligible && ((mat[k]&65535u)==material) && (w&(1u<<26))!=0u && any(notEqual(offset,ivec2(0)));
        pinned = pinned || ((w>>22)&15u)!=0u;
        distanceSum += length(vec2(offset));
    }
    guide[p.x+512*p.y]=eligible ? material | (uint(roundEven(2*distanceSum))<<16) | (uint(pinned)<<31) : 0u;
}
"""

FILTER = """
layout(std430,binding=2) readonly buffer Guides { uint guide[]; };
layout(std430,binding=3) readonly buffer DC { uvec2 dc[]; };
layout(std430,binding=4) writeonly buffer Out { uvec2 dst[]; };
vec3 decode(uvec2 t) { return vec3(unpackHalf2x16(t.x),unpackHalf2x16(t.y).x); }
void main() {
    ivec2 p=ivec2(gl_GlobalInvocationID.xy);
    int k=p.x+512*p.y;
    uint g=guide[k], m=g&65535u;
    uvec2 c=dc[k];
    if (m==0u || g>>31!=0u) { dst[k]=c; return; }
    vec3 sum=decode(c);
    float weights=1.;
    for (int j=-1;j<=1;++j) for (int i=-1;i<=1;++i) {
        if (i==0 && j==0) continue;
        ivec2 q=p+ivec2(i,j);
        if (any(lessThan(q,ivec2(0))) || any(greaterThanEqual(q,ivec2(512)))) continue;
        int n=k+i+512*j;
        uint h=guide[n];
        if ((h&65535u)!=m) continue;
        if (i!=0 && j!=0 && ((guide[k+i]&65535u)!=m || (guide[k+512*j]&65535u)!=m)) continue;
        float d=(float((h>>16)&32767u)-float(g>>16))/16.;
        float w=exp(-.5*(float(i*i+j*j)+d*d));
        sum+=w*decode(dc[n]); weights+=w;
    }
    vec3 v=sum/weights;
    float peak=max(v.r,max(v.g,v.b));
    float quantum=exp2(clamp(floor(log2(max(peak,1e-30)/511.5))+25.,0.,31.)-24.);
    v=floor(v/quantum+.5)*quantum;
    dst[k]=uvec2(packHalf2x16(v.rg),packHalf2x16(vec2(v.b,dot(v,vec3(.2126,.7152,.0722)))));
}
"""


def main():
    fw = ct.CDLL(ctypes.util.find_library("glfw"))
    assert fw.glfwInit()
    fw.glfwWindowHint(0x00020004,0)
    fw.glfwCreateWindow.restype = ct.c_void_p
    window = fw.glfwCreateWindow(32,32,b"bilateral cost",None,None)
    assert window
    fw.glfwMakeContextCurrent(ct.c_void_p(window))
    print(gl.glGetString(gl.GL_RENDERER).decode())
    programs = [shaders.compileProgram(shaders.compileShader(
        "#version 450 core\nlayout(local_size_x=8,local_size_y=8) in;\n"+body,gl.GL_COMPUTE_SHADER))
        for body in (BUILD,FILTER)]
    query = int(np.asarray(gl.glGenQueries(1)).item())
    buffers = gl.glGenBuffers(5)
    native,flags,probes = buried.parse(ROOT/"out/diagnostics/hrc-opaque-native/nw-seal-native-and-ch.txt")
    yc,xc = np.indices((1024,1024)) % 16
    yp,xp = np.indices((512,512)) % 8
    source = np.ones((512,512,4),np.float16)
    source[:,:,:3] = probes[yp%4,xp%4]
    source[:,:,3] = source[:,:,:3] @ Y
    for mode in ("open","seals","dense"):
        exposed = np.where((xc<9)&(yc<9), flags[yc%9,xc%9], 0)
        if mode == "open":
            exposed.fill(0)
        if mode == "dense":
            exposed.fill((1<<26) + 8)
        data = [np.where(exposed!=0,3,0).astype("I"), exposed.astype("I"),
                np.zeros((512,512),"I"), source, np.zeros_like(source)]
        for i,(buf,a) in enumerate(zip(buffers,data)):
            gl.glBindBuffer(gl.GL_SHADER_STORAGE_BUFFER,buf)
            gl.glBufferData(gl.GL_SHADER_STORAGE_BUFFER,a.nbytes,a,gl.GL_DYNAMIC_DRAW)
            gl.glBindBufferBase(gl.GL_SHADER_STORAGE_BUFFER,i,buf)
        times = []
        for iteration in range(66):
            row = []
            for prog in programs:
                gl.glUseProgram(prog)
                gl.glBeginQuery(gl.GL_TIME_ELAPSED,query)
                gl.glDispatchCompute(64,64,1)
                gl.glMemoryBarrier(gl.GL_SHADER_STORAGE_BARRIER_BIT)
                gl.glEndQuery(gl.GL_TIME_ELAPSED)
                row.append(gl.glGetQueryObjectuiv(query,gl.GL_QUERY_RESULT)/1e6)
            if iteration>=16:
                times.append(row)
        if mode in ("seals","open"):
            gl.glMemoryBarrier(gl.GL_BUFFER_UPDATE_BARRIER_BIT)
            gl.glBindBuffer(gl.GL_SHADER_STORAGE_BUFFER,buffers[-1])
            actual = np.frombuffer(gl.glGetBufferSubData(gl.GL_SHADER_STORAGE_BUFFER,0,source.nbytes),
                                   np.float16).reshape(source.shape)
            if mode == "open":
                np.testing.assert_array_equal(actual,source)
            else:
                expected=buried.hdrq(filtered(probes[:4,:4],guides(flags),"distance"))
                np.testing.assert_allclose(actual[:4,:4,:3],expected,atol=.001,rtol=.002)
        print(mode,"guide + filter medians; paired sum p25/50/75 ms",
              *(f"{n:.5f}" for n in (*np.median(times,axis=0),*np.percentile(np.sum(times,axis=1),[25,50,75]))))
    fw.glfwTerminate()


if __name__ == "__main__":
    main()
