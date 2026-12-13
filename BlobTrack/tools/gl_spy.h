#pragma once
// Force-included (clang -include) into src/BlobTrackPlugin.cpp by
// tools/run_tests.sh ONLY -- never into the bundle. It reroutes every GL call
// that can make the CPU wait for the GPU through a recorder in
// tools/test_blobtrack.cpp, so the test can prove the render path never
// stalls: glReadPixels only ever into a pixel-pack buffer from our own FBO,
// fences only ever polled with a zero timeout, no glFinish, no query reads,
// no glGetTexImage. The plugin source is unchanged by it.
#include <OpenGL/gl3.h>

struct GlSpyCounters
{
	int readPixels          = 0;
	int readPixelsNoPbo     = 0;// would copy synchronously into client memory
	int readPixelsDefaultFb = 0;// would read the host's / window's framebuffer
	int clientWaits         = 0;
	int clientWaitsBlocking = 0;// timeout > 0: an actual wait
	int waitSyncs           = 0;
	int finishes            = 0;
	int queryReads          = 0;
	int getTexImages        = 0;
	int maps                = 0;
	// Vbrizgane napake (le test): naslednjih N klicev vrne nullptr, da test
	// dokaže, da plugin napako prešteje in zapiše, namesto da tiho izgine.
	int failNextMaps   = 0;
	int failNextFences = 0;
	// Vbrizgano zaostajanje GPU (le test): vsaka N-ta sličica, ki poll-a
	// ograje (prvi klic s GL_SYNC_FLUSH_COMMANDS_BIT začne sličico), dobi na
	// vse svoje poll-e GL_TIMEOUT_EXPIRED, kot da GPU še ni gotov. 0 = izklop.
	int  notReadyEveryN    = 0;
	int  pollFrames        = 0;
	bool pollFrameNotReady = false;
	// Vbrizgan GPU, ki je stalno fenceLatencyFrames sličic zadaj (le test):
	// ograja, ustvarjena v sličici f, je signalizirana šele od sličice
	// f + fenceLatencyFrames naprej. Sličice šteje harness (++frame v
	// Harness::Frame). 0 = izklop.
	int  fenceLatencyFrames = 0;
	long frame              = 0;
};
GlSpyCounters& GlSpy();

void   SpyReadPixels( GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* data );
GLenum SpyClientWaitSync( GLsync sync, GLbitfield flags, GLuint64 timeout );
void   SpyWaitSync( GLsync sync, GLbitfield flags, GLuint64 timeout );
void   SpyFinish();
void   SpyGetQueryObjectui64v( GLuint id, GLenum pname, GLuint64* params );
void   SpyGetQueryObjectuiv( GLuint id, GLenum pname, GLuint* params );
void   SpyGetTexImage( GLenum target, GLint level, GLenum format, GLenum type, void* pixels );
void*  SpyMapBufferRange( GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access );
GLsync SpyFenceSync( GLenum condition, GLbitfield flags );

#define glReadPixels SpyReadPixels
#define glClientWaitSync SpyClientWaitSync
#define glWaitSync SpyWaitSync
#define glFinish SpyFinish
#define glGetQueryObjectui64v SpyGetQueryObjectui64v
#define glGetQueryObjectuiv SpyGetQueryObjectuiv
#define glGetTexImage SpyGetTexImage
#define glMapBufferRange SpyMapBufferRange
#define glFenceSync SpyFenceSync
