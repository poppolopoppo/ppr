"""Isolated GL timestamp: fixed six-cell proxy shell, 4 taps, 8 FP16 bins.
Not HRC trace, Vulkan, presentation, change detection or a frame benchmark.
"""
import ctypes as ct
import ctypes.util

import numpy as np
from OpenGL import GL as gl
from OpenGL.GL import shaders

from publication_model import offsets, projected


def matrices(offset, radius):
    origin=offset+4*np.floor(-offset/4)
    u,v=-origin/4
    edges=(np.arange(9)-1)*np.pi/4
    matrices=[]
    for j in (0,1):
        for i in (0,1):
            p=origin+4*np.array([i,j])
            a=np.unwrap(projected(edges,p,radius))
            w=sum(np.maximum(0,np.minimum(a[1:]+k,edges[1:,None])-np.maximum(a[:-1]+k,edges[:-1,None]))
                  for k in (-2*np.pi,0,2*np.pi))/(np.pi/4)
            matrices.append(w*(u if i else 1-u)*(v if j else 1-v))
    return np.array(matrices,dtype="f")


def main():
    fw=ct.CDLL(ctypes.util.find_library("glfw"))
    assert fw.glfwInit()
    fw.glfwWindowHint(0x00020004,0)
    fw.glfwCreateWindow.restype=ct.c_void_p
    window=fw.glfwCreateWindow(32,32,b"publication test",None,None)
    assert window
    fw.glfwMakeContextCurrent(ct.c_void_p(window))
    print(gl.glGetString(gl.GL_RENDERER).decode(),gl.glGetString(gl.GL_VERSION).decode())
    src="""#version 450 core
layout(local_size_x=64) in;
layout(std430,binding=0) readonly buffer Fresh {uvec2 inputBins[];};
layout(std430,binding=1) readonly buffer Prev {uvec2 history[];};
layout(std430,binding=2) writeonly buffer Next {uvec2 result[];};
uniform float weights[256];
uniform ivec2 base;
vec3 decode(uvec2 w){return vec3(unpackHalf2x16(w.x),unpackHalf2x16(w.y).x);}
void main(){
 int probe=int(gl_GlobalInvocationID.x), target=int(gl_GlobalInvocationID.z), address=target*65536+probe;
 ivec2 xy=ivec2(probe%256,probe/256);
 vec3 v=vec3(0.);
 for(int t=0;t<4;++t){
   ivec2 p=clamp(xy+base+ivec2(t%2,t/2),ivec2(0),ivec2(255));
   for(int s=0;s<8;++s){
     float w=weights[(t*8+target)*8+s];
     if(w>0.)v+=w*decode(inputBins[s*65536+p.y*256+p.x]);
   }
 }
 v=mix(v,decode(history[address]),.25);
 result[address]=uvec2(packHalf2x16(v.xy),packHalf2x16(vec2(v.z,0.)));
}"""
    prog=shaders.compileProgram(shaders.compileShader(src,gl.GL_COMPUTE_SHADER))
    gl.glUseProgram(prog)
    rng=np.random.default_rng(42)
    data=rng.random((8,256,256,4)).astype(np.float16)
    buffers=gl.glGenBuffers(3)
    for i,b in enumerate(buffers):
        gl.glBindBuffer(gl.GL_SHADER_STORAGE_BUFFER,b)
        gl.glBufferData(gl.GL_SHADER_STORAGE_BUFFER,data.nbytes,data,gl.GL_DYNAMIC_DRAW)
        gl.glBindBufferBase(gl.GL_SHADER_STORAGE_BUFFER,i,b)
    query=int(np.asarray(gl.glGenQueries(1)).item())
    loc=gl.glGetUniformLocation(prog,"weights[0]")
    timings={r:[] for r in (6,np.inf)}
    for t in range(80):
        delta=offsets()[t%16]
        for radius in ((6,np.inf) if t%2==0 else (np.inf,6)):
            W=matrices(delta,radius)
            gl.glUniform1fv(loc,256,W.ravel())
            base=np.floor(-delta/4).astype(int)
            gl.glUniform2i(gl.glGetUniformLocation(prog,"base"),*base)
            gl.glBeginQuery(gl.GL_TIME_ELAPSED,query)
            for _ in range(4):
                gl.glDispatchCompute(1024,1,8)
                gl.glMemoryBarrier(gl.GL_SHADER_STORAGE_BARRIER_BIT)
            gl.glEndQuery(gl.GL_TIME_ELAPSED)
            ns=gl.glGetQueryObjectuiv(query,gl.GL_QUERY_RESULT)
            if t>=16:
                timings[radius].append(ns/4e6)
            if t==0:
                ref=.25*data[:,128,128,:3].astype(float)
                for k in range(4):
                    ref+=.75*W[k]@data[:,128+base[1]+k//2,128+base[0]+k%2,:3].astype(float)
                for s in range(8):
                    raw=gl.glGetBufferSubData(gl.GL_SHADER_STORAGE_BUFFER,(s*65536+128*256+128)*8,8)
                    assert np.max(abs(np.frombuffer(raw,np.float16)[:3]-ref[s]))<.001
    for r,v in timings.items():
        print("radius, isolated ms p25/50/75/95, sd",r,np.round(np.percentile(v,[25,50,75,95]),5),round(np.std(v),5))
    fw.glfwTerminate()


if __name__=="__main__":
    main()
