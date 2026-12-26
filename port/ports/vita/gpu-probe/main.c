// Synthetic texture/shader/readback test. No game code or game data.
#include <vitaGL.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/stat.h>
#include <stdio.h>

unsigned int _newlib_heap_size_user = 64u * 1024u * 1024u;
extern SceGxmContext *gxm_context; // Pinned vitaGL context, no public shutdown API.
static FILE *log_file;
static int fail(const char *stage) {
    sceClibPrintf("OR2 GPU PROBE FAIL: %s GL=%x\n",stage,glGetError());
    if(log_file) {fprintf(log_file,"FAIL %s\n",stage);fclose(log_file);}
    sceKernelExitProcess(2);
    return 2;
}
static GLuint shader(GLenum type,const char *source) {
    GLuint s=glCreateShader(type);
    glShaderSource(s,1,&source,NULL);glCompileShader(s);
    GLint ok=0;glGetShaderiv(s,GL_COMPILE_STATUS,&ok);
    if(!ok) {char msg[2048];glGetShaderInfoLog(s,sizeof msg,NULL,msg);sceClibPrintf("Shader: %s\n",msg);return 0;}
    return s;
}
int main(void) {
    sceIoMkdir("ux0:data/outrun2-vita",0777);
    sceIoMkdir("ux0:data/outrun2-vita/state",0777);
    log_file=fopen("ux0:data/outrun2-vita/state/gpu-probe.txt","w");
    sceClibPrintf("OR2 GPU PROBE: initializing vitaGL/GXM\n");
    vglSetCircularPoolSize(4u*1024u*1024u);
    vglSetupRuntimeShaderCompiler(SHARK_OPT_DEFAULT,0,0,0);
    // This installed vitaGL returns a resolution-fallback flag, not success.
    const GLboolean fallback=vglInitWithCustomSizes(0,960,544,32u*1024u*1024u,64u*1024u*1024u,0,0,SCE_GXM_MULTISAMPLE_NONE);
    sceClibPrintf("OR2 GPU PROBE initialized: resolution_fallback=%u\n",fallback);
    const char *vs="void main(float3 aPos,float2 aUv,out float4 pos:POSITION,out float2 uv:TEXCOORD0){pos=float4(aPos,1.0);uv=aUv;}";
    const char *fs="float4 main(float2 uv:TEXCOORD0,uniform sampler2D image):COLOR{return tex2D(image,uv);}";
    GLuint v=shader(GL_CG_VERTEX_SHADER_EXT,vs),f=shader(GL_CG_FRAGMENT_SHADER_EXT,fs);
    if(!v||!f)return fail("compile");
    GLuint p=glCreateProgram();glAttachShader(p,v);glAttachShader(p,f);
    glBindAttribLocation(p,0,"aPos");glBindAttribLocation(p,1,"aUv");glLinkProgram(p);
    GLint linked=0;glGetProgramiv(p,GL_LINK_STATUS,&linked);
    if(!linked)return fail("link");
    glUseProgram(p);
    GLuint tex;glGenTextures(1,&tex);glBindTexture(GL_TEXTURE_2D,tex);
    const unsigned char red[16]={255,0,0,255,255,0,0,255,255,0,0,255,255,0,0,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,red);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glUniform1i(glGetUniformLocation(p,"image"),0);
    const float vertices[]={-0.75f,-0.75f,0,0,0, 0.75f,-0.75f,0,1,0, 0,0.75f,0,0.5f,1};
    glEnableVertexAttribArray(0);glEnableVertexAttribArray(1);
    glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,5*sizeof(float),vertices);
    glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,5*sizeof(float),vertices+3);
    glViewport(0,0,960,544);glDisable(GL_DEPTH_TEST);glDisable(GL_CULL_FACE);
    for(unsigned frame=0;frame<180;++frame) {
        glClearColor(0,0,1,1);glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES,0,3);
#ifndef OR2_GPU_PROBE_VISUAL_ONLY
        if(frame==0) {
            unsigned char center[4]={0},corner[4]={0};
            glReadPixels(480,272,1,1,GL_RGBA,GL_UNSIGNED_BYTE,center);
            glReadPixels(4,4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,corner);
            sceClibPrintf("OR2 GPU PROBE pixels: center=%u,%u,%u corner=%u,%u,%u GL=%x\n",center[0],center[1],center[2],corner[0],corner[1],corner[2],glGetError());
            if(center[0]<240||center[1]>15||center[2]>15||corner[0]>15||corner[1]>15||corner[2]<240)return fail("readback");
        }
#endif
        if(glGetError()!=GL_NO_ERROR)return fail("draw");
        vglSwapBuffers(GL_FALSE);
        sceKernelDelayThread(16667);
    }
#ifdef OR2_GPU_PROBE_VISUAL_ONLY
    const char *result="DRAW COMPLETE: 180 swaps; RAM readback untested; external screenshot validation required";
#else
    const char *result="PASS: compiled Cg vertex/fragment shaders, uploaded texture, verified GPU pixels, 180 swaps";
#endif
    if(log_file){fprintf(log_file,"%s\n",result);fclose(log_file);}
    sceClibPrintf("OR2 GPU PROBE: %s\n",result);
    glFinish();
    const int end=sceGxmEndScene(gxm_context,NULL,NULL);
    if(end<0&&end!=(int)SCE_GXM_ERROR_NOT_WITHIN_SCENE)return fail("end final GXM scene");
    sceGxmFinish(gxm_context);
    if(sceGxmDestroyContext(gxm_context)<0)return fail("destroy GXM context");
    gxm_context=NULL;
    if(sceGxmDisplayQueueFinish()<0||sceGxmTerminate()<0)return fail("GXM drain/termination");
    sceKernelExitProcess(0);return 0;
}
