"""Isolated DC-reader GPU timestamps, hidden GL context. Not PPR frame timings."""
import ctypes as ct
import ctypes.util
import numpy as np
from OpenGL import GL as g
from OpenGL.GL import shaders

fw=ct.CDLL(ctypes.util.find_library('glfw'))
assert fw.glfwInit()
fw.glfwWindowHint(0x00020004,0)  # GLFW_VISIBLE
fw.glfwCreateWindow.restype=ct.c_void_p
w=fw.glfwCreateWindow(32,32,b'probe timing',None,None)
assert w
fw.glfwMakeContextCurrent(ct.c_void_p(w))
print('GL',g.glGetString(g.GL_RENDERER).decode(),g.glGetString(g.GL_VERSION).decode())

vert='''#version 450 core
void main(){vec2 uv=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(uv*2-1,0,1);}'''
src='''#version 450 core
layout(location=0) out vec4 o;
layout(std430,binding=0) readonly buffer B {uint data[];};
layout(binding=0) uniform sampler2D dc;
uniform float phase;
vec3 point(ivec2 p) {
 uint a=data[STRIDE*(p.x+512*p.y)];
 return vec3(a&511u,(a>>9u)&511u,(a>>18u)&511u)*exp2(float(a>>27u)-24.);
}
vec3 tex(vec2 q){return textureLod(dc,(q+.5)/512.,0.).rgb;}
vec3 shadeProbe(ivec2 p,vec2 direction) {
 int idx=p.x+512*p.y;
 #if MODE==6
 vec3 c=.39894228*point(p);float step=uintBitsToFloat(data[8*idx+1]);float ratio=1.;
 #else
 vec4 z=texelFetch(dc,p,0);vec3 c=.39894228*z.rgb;
 float ratio=1.,step=uintBitsToFloat(data[5*idx+4]&0xffff0000u);
 #endif
 vec2 dir=direction;
 for(int m=0;m<ORDERS;m++){
    for(int s=0;s<2;s++){
       ivec3 b=ivec3((2*m+s)*3)+ivec3(0,1,2);
       vec3 ac;
       for(int ch=0;ch<3;ch++){
          #if MODE==6
          uint word=data[8*idx+2+(b[ch]>>2)];
          #else
          uint word=data[5*idx+(b[ch]>>2)];
          #endif
          ac[ch]=float(bitfieldExtract(int(word),8*(b[ch]&3),8));
       }
       c+=ac*(step*(m==0?ratio:1.)*dir[s]*.56418958/(1.+float((m+1)*(m+1))));
    }
    dir=vec2(dir.x*direction.x-dir.y*direction.y,dir.x*direction.y+dir.y*direction.x);
 }
 return c;
}
vec3 eval(vec2 q){
 ivec2 b=ivec2(floor(q));vec2 f=fract(q);
 #if MODE==0 || MODE==1
 #if MODE==1
 f=f*f*(3.-2.*f);
 #endif
 vec3 v=mix(mix(point(b),point(b+ivec2(1,0)),f.x),
 mix(point(b+ivec2(0,1)),point(b+ivec2(1,1)),f.x),f.y);
 #elif MODE==2 || MODE==8
 vec2 a=-.5*f*(1.-f)*(1.-f), d=-.5*f*f*(1.-f);
 vec2 h=(f+a-2.*d)/(1.-a-d);
 vec3 c=tex(b+h),l=tex(b+vec2(-1,h.y)),r=tex(b+vec2(2,h.y)),u=tex(b+vec2(h.x,-1)),v2=tex(b+vec2(h.x,2));
 vec3 v=(1.-a.x-a.y-d.x-d.y)*c+a.x*l+d.x*r+a.y*u+d.y*v2;
 #if MODE==8
 vec4 lum=textureGather(dc,(q+.5)/512.,3);
 float lo=max(0.,min(min(lum.x,lum.y),min(lum.z,lum.w))*.9995-3e-8);
 float hi=max(max(lum.x,lum.y),max(lum.z,lum.w))*1.0005+3e-8;
 v=max(v,vec3(0));float Y=dot(v,vec3(.2126,.7152,.0722));
 v=Y>0.?v*(clamp(Y,lo,hi)/Y):vec3(lo);
 #else
 vec2 uv=(q+.5)/512.;
 vec4 cr=textureGather(dc,uv,0),cg=textureGather(dc,uv,1),cb=textureGather(dc,uv,2);
 #define LOW(vec) min(min(vec.x,vec.y),min(vec.z,vec.w))
 #define HIGH(vec) max(max(vec.x,vec.y),max(vec.z,vec.w))
 v=clamp(v,vec3(LOW(cr),LOW(cg),LOW(cb)),vec3(HIGH(cr),HIGH(cg),HIGH(cb)));
 #endif
 #elif MODE==3
 float a=-.5*f.y*(1.-f.y)*(1.-f.y),d=-.5*f.y*f.y*(1.-f.y),h=(f.y+a-2.*d)/(1.-a-d);
 vec3 v=(1.-a-d)*tex(b+vec2(f.x,h))+a*tex(b+vec2(f.x,-1))+d*tex(b+vec2(f.x,2));
 #elif MODE==4
 vec2 a=-.5*f*(1.-f)*(1.-f),d=-.5*f*f*(1.-f);
 vec2 weights[4]=vec2[4](a,1.-f-2.*a+d,f+a-2.*d,d);
 vec3 v=vec3(0),lo=vec3(1e10),hi=vec3(-1e10);
 for(int j=0;j<4;++j)for(int i=0;i<4;++i){
   vec3 c=point(b+ivec2(i-1,j-1));v+=weights[i].x*weights[j].y*c;
   if(i>=1&&i<=2&&j>=1&&j<=2){lo=min(lo,c);hi=max(hi,c);}}
 v=clamp(v,lo,hi);
 #elif MODE==5
 vec3 v=tex(q);
 #elif MODE==6 || MODE==7
 vec2 dir=normalize(vec2(.4+sin(.02*gl_FragCoord.x),.5+cos(.03*gl_FragCoord.y)));
 vec3 v=mix(mix(shadeProbe(b,dir),shadeProbe(b+ivec2(1,0),dir),f.x),
 mix(shadeProbe(b+ivec2(0,1),dir),shadeProbe(b+ivec2(1,1),dir),f.x),f.y);
 #endif
 return v;
}
void main(){
 vec2 q=vec2(95,77)+vec2(1,-1)*gl_FragCoord.xy/30.4568+vec2(phase,-phase);
 vec2 displacement=(q-vec2(116,65))*2.;
 vec2 d=.5*displacement*inversesqrt(256.+dot(displacement,displacement));
 vec3 v=eval(q);
 #if LAYERS==4
 v+=eval(q+.33*d)+eval(q+.67*d)+eval(q+d);
 #endif
 o=vec4(v/LAYERS,1);
}'''
W,H=1280,720
rng=np.random.default_rng(2603)
rgb=rng.integers(0,512,(512,512,3),dtype=np.uint32)
dc=rgb[:,:,0] | rgb[:,:,1]<<9 | rgb[:,:,2]<<18 | np.uint32(15<<27)
tex=g.glGenTextures(1)
g.glBindTexture(g.GL_TEXTURE_2D,tex)
rgba=np.concatenate([rgb/512,((rgb/512)@np.array([.2126,.7152,.0722]))[:,:,None]],axis=2).astype(np.float16)
g.glTexImage2D(g.GL_TEXTURE_2D,0,g.GL_RGBA16F,512,512,0,g.GL_RGBA,g.GL_HALF_FLOAT,rgba)
for p in (g.GL_TEXTURE_MIN_FILTER,g.GL_TEXTURE_MAG_FILTER):
    g.glTexParameteri(g.GL_TEXTURE_2D,p,g.GL_LINEAR)
bufs={}
for stride in [5,6,8]:
    a=rng.integers(0,2**32,(512,512,stride),dtype=np.uint32)
    if stride!=5: a[:,:,0]=dc
    if stride==8: a[:,:,1]=np.float32(.0005).view('u4');a[:,:,6]&=65535;a[:,:,7]=0
    if stride==5: a[:,:,4]=(a[:,:,4]&65535) | (np.float32(.0005).view('u4')&0xffff0000)
    buff=g.glGenBuffers(1);g.glBindBuffer(g.GL_SHADER_STORAGE_BUFFER,buff)
    g.glBufferData(g.GL_SHADER_STORAGE_BUFFER,a.nbytes,a,g.GL_STATIC_DRAW)
    bufs[stride]=buff
fbo=g.glGenFramebuffers(1);g.glBindFramebuffer(g.GL_FRAMEBUFFER,fbo)
rbo=g.glGenRenderbuffers(1);g.glBindRenderbuffer(g.GL_RENDERBUFFER,rbo)
g.glRenderbufferStorage(g.GL_RENDERBUFFER,g.GL_RGBA16F,W,H)
g.glFramebufferRenderbuffer(g.GL_FRAMEBUFFER,g.GL_COLOR_ATTACHMENT0,g.GL_RENDERBUFFER,rbo)
assert g.glCheckFramebufferStatus(g.GL_FRAMEBUFFER)==g.GL_FRAMEBUFFER_COMPLETE
g.glBindVertexArray(g.glGenVertexArrays(1));g.glViewport(0,0,W,H)
arms=[('baseline32',0,8),('linear24',0,6),('hermite24',1,6),('cubic24',4,6),
      ('cross5texture',2,6),('vertical3texture',3,6),('singletexture',5,6),('cross6texture',8,6)]
runs={}
for layers in (1,4):
    for name,mode,stride in arms+([('fullOld',6,8),('fullC',7,5)] if layers==1 else []):
        code=src.replace('#version 450 core',f'#version 450 core\n#define MODE {mode}\n#define STRIDE {stride}\n#define LAYERS {layers}\n#define ORDERS {4 if mode==6 else 3}')
        prog=shaders.compileProgram(shaders.compileShader(vert,g.GL_VERTEX_SHADER),
                                    shaders.compileShader(code,g.GL_FRAGMENT_SHADER))
        runs[f'{layers}:{name}']=(prog,stride,g.glGetUniformLocation(prog,'phase'))
query=int(np.array(g.glGenQueries(1)).item())
def batch(name,t):
    prog,stride,loc=runs[name]
    g.glUseProgram(prog);g.glBindBufferBase(g.GL_SHADER_STORAGE_BUFFER,0,bufs[stride])
    g.glUniform1f(loc,float((t%9)/9))
    g.glDrawArrays(g.GL_TRIANGLES,0,3)
    g.glBeginQuery(g.GL_TIME_ELAPSED,query)
    for _ in range(12): g.glDrawArrays(g.GL_TRIANGLES,0,3)
    g.glEndQuery(g.GL_TIME_ELAPSED)
    return int(g.glGetQueryObjectuiv(query,g.GL_QUERY_RESULT))/12e6
results={n:[] for n in runs}
for t in range(20):
    for n in rng.permutation(list(runs)):
        v=batch(n,t)
        if t>=4: results[n].append(v)
print('1280x720 1 or 4 DC evaluations/pixel; 16 randomized blocks; ms q25 median q75; paired median delta vs baseline')
for n,v in results.items():
    ref='1:fullOld' if 'full' in n else n[:2]+'baseline32'
    print(n,*(f'{x:.6f}' for x in [*np.quantile(v,[.25,.5,.75]),np.median(np.subtract(v,results[ref]))]))
fw.glfwTerminate()
