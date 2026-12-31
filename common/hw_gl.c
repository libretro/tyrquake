/*
 * OpenGL device of the hardware rasteriser (hw_render.h).
 *
 * One device, three ways of shading, chosen by the 'tyrquake_gl_mode'
 * core option when the context comes up:
 *
 *   fixed  OpenGL 1.x fixed function: two texture units combined by the
 *          texture environment.  No liquid warp and no gamma: what the
 *          pipeline can do.
 *   arb2   ARB_vertex_program / ARB_fragment_program assembly.
 *   glsl   GLSL, as version 1.10 on a compatibility context or 3.30 on
 *          a core profile one.
 *
 * Programs are assembled and linked in context_reset, never at a draw.
 * No GL library is linked and no GL header is needed: entry points come
 * from the frontend's get_proc_address.
 */

#include "hw_render.h"
#include "quakedef.h"
#include "sys.h"

#ifdef RHI_HAVE_OPENGL

#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <libretro.h>

extern retro_environment_t environ_cb;
extern retro_log_printf_t  log_cb;

#if defined(_WIN32) && !defined(_WIN64)
#define GLAPIENTRY __stdcall
#else
#define GLAPIENTRY
#endif

typedef unsigned int  GLenum;
typedef unsigned int  GLuint;
typedef int           GLint;
typedef int           GLsizei;
typedef unsigned int  GLbitfield;
typedef float         GLfloat;
typedef double        GLdouble;
typedef unsigned char GLboolean;
typedef char          GLchar;
typedef ptrdiff_t     GLsizeiptr;

#define GL_TRIANGLES 0x0004
#define GL_LESS 0x0201
#define GL_EQUAL 0x0202
#define GL_LEQUAL 0x0203
#define GL_GREATER 0x0204
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_BACK 0x0405
#define GL_CW 0x0900
#define GL_CCW 0x0901
#define GL_CULL_FACE 0x0B44
#ifndef GL_ONE
#define GL_ONE 1
#endif
#define GL_DEPTH_TEST 0x0B71
#define GL_ALPHA_TEST 0x0BC0
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_TEXTURE_2D 0x0DE1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_MODELVIEW 0x1700
#define GL_PROJECTION 0x1701
#define GL_TEXTURE 0x1702
#define GL_RGBA 0x1908
#define GL_MODULATE 0x2100
#define GL_REPLACE 0x1E01
#define GL_TEXTURE_ENV 0x2300
#define GL_TEXTURE_ENV_MODE 0x2200
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_NEAREST_MIPMAP_NEAREST 0x2700
#define GL_LINEAR_MIPMAP_NEAREST 0x2701
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_REPEAT 0x2901
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_TEXTURE_MAX_LEVEL 0x813D
#define GL_VERTEX_ARRAY 0x8074
#define GL_COLOR_ARRAY 0x8076
#define GL_TEXTURE_COORD_ARRAY 0x8078
#define GL_TEXTURE0 0x84C0
#define GL_COMBINE 0x8570
#define GL_RGB_SCALE 0x8573
#define GL_VERTEX_PROGRAM_ARB 0x8620
#define GL_FRAGMENT_PROGRAM_ARB 0x8804
#define GL_PROGRAM_FORMAT_ASCII_ARB 0x8875
#define GL_PROGRAM_ERROR_POSITION_ARB 0x864B
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_STREAM_DRAW 0x88E0
#define GL_STATIC_DRAW 0x88E4
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_DEPTH_BUFFER_BIT 0x0100
#define GL_EXTENSIONS 0x1F03
#define GL_VERSION 0x1F02
#define GL_NUM_EXTENSIONS 0x821D

#define GLF_LIST(X) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, Clear, (GLbitfield)) \
    X(void, Enable, (GLenum)) \
    X(void, Disable, (GLenum)) \
    X(void, DepthFunc, (GLenum)) \
    X(void, CullFace, (GLenum)) \
    X(void, FrontFace, (GLenum)) \
    X(void, DepthMask, (GLboolean)) \
    X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, BlendFunc, (GLenum, GLenum)) \
    X(void, GenTextures, (GLsizei, GLuint *)) \
    X(void, DeleteTextures, (GLsizei, const GLuint *)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, DrawElements, (GLenum, GLsizei, GLenum, const void *)) \
    X(const unsigned char *, GetString, (GLenum)) \
    X(void, GetIntegerv, (GLenum, GLint *))

/* Optional: looked up, used when present. */
#define GLF_OPT_LIST(X) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, ClientActiveTexture, (GLenum)) \
    X(void, MatrixMode, (GLenum)) \
    X(void, LoadMatrixf, (const GLfloat *)) \
    X(void, LoadIdentity, (void)) \
    X(void, Translatef, (GLfloat, GLfloat, GLfloat)) \
    X(void, Color4f, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, AlphaFunc, (GLenum, GLfloat)) \
    X(void, TexEnvi, (GLenum, GLenum, GLint)) \
    X(void, EnableClientState, (GLenum)) \
    X(void, DisableClientState, (GLenum)) \
    X(void, VertexAttribDivisor, (GLuint, GLuint)) \
    X(void, CopyTexSubImage2D, (GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei)) \
    X(void, DrawElementsInstanced, (GLenum, GLsizei, GLenum, const void *, GLsizei)) \
    X(void, VertexPointer, (GLint, GLenum, GLsizei, const void *)) \
    X(void, TexCoordPointer, (GLint, GLenum, GLsizei, const void *)) \
    X(void, ColorPointer, (GLint, GLenum, GLsizei, const void *)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) \
    X(void, DeleteBuffers, (GLsizei, const GLuint *)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, BufferSubData, (GLenum, GLsizeiptr, GLsizeiptr, const void *)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, DisableVertexAttribArray, (GLuint)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) \
    X(void, DeleteVertexArrays, (GLsizei, const GLuint *)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(const unsigned char *, GetStringi, (GLenum, GLuint)) \
    X(void, GenProgramsARB, (GLsizei, GLuint *)) \
    X(void, DeleteProgramsARB, (GLsizei, const GLuint *)) \
    X(void, BindProgramARB, (GLenum, GLuint)) \
    X(void, ProgramStringARB, (GLenum, GLenum, GLsizei, const void *)) \
    X(void, ProgramLocalParameter4fvARB, (GLenum, GLuint, const GLfloat *)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, BindAttribLocation, (GLuint, GLuint, const GLchar *)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, DeleteProgram, (GLuint)) \
    X(void, UseProgram, (GLuint)) \
    X(GLint, GetUniformLocation, (GLuint, const GLchar *)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(void, Uniform4fv, (GLint, GLsizei, const GLfloat *)) \
    X(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat *))

static struct {
#define X(ret, name, args) ret (GLAPIENTRY *name) args;
    GLF_LIST(X)
    GLF_OPT_LIST(X)
#undef X
} gl;

enum { GLM_FIXED = 0, GLM_ARB2, GLM_GLSL };
enum { GLO_AUTO = 0, GLO_FIXED, GLO_ARB2, GLO_GLSL, GLO_CORE };

#define GL_MAX_VBS 16

typedef struct {
    GLuint        id;
    unsigned char used, levels, filter;
} gl_tex_t;

typedef struct {
    GLuint       buf;
    hw_vertex_t *mem;    /* kept where there are no buffer objects */
} gl_vb_t;

typedef struct {
    GLuint prog;
    GLint  u_mvp, u_eye_time, u_params, u_tone, u_color, u_light;
} gl_glsl_t;

static struct retro_hw_render_callback gl_hw;
static unsigned  gl_generation, gl_counter;
static int       gl_option, gl_mode;
static qboolean  gl_core, gl_have_vbo, gl_have_combine, gl_have_multitex;
static gl_tex_t  gl_tex[HW_MAX_TEXTURES];
static gl_vb_t   gl_vbs[GL_MAX_VBS];
static GLuint    gl_stream_vb, gl_stream_ib, gl_vao;
static hw_vertex_t *gl_dome;     /* fixed function's sky, and its triangles */
static GLuint    gl_arb_vp[2], gl_arb_fp[HW_FS_COUNT];
static gl_glsl_t gl_glsl[HW_PIPE_COUNT];
static int       gl_w, gl_h;
static qboolean  gl_in_frame;

static hw_vertex_t *gl_verts;
static unsigned    *gl_indices;
static hw_consts_t *gl_consts;

/* ------------------------------------------------------------------ */
/* Programs                                                            */
/* ------------------------------------------------------------------ */

/* ARB assembly.  program.local[0..3] is the matrix by columns, then
 * eye_time, params, tone and colour, as in the uniform block. */
static const char arb_vp[] =
    "!!ARBvp1.0\n"
    "ATTRIB pos = vertex.attrib[0];\n"
    "PARAM c0 = program.local[0];\nPARAM c1 = program.local[1];\n"
    "PARAM c2 = program.local[2];\nPARAM c3 = program.local[3];\n"
    "PARAM tint = program.local[7];\n"
    "TEMP r;\n"
    "MUL r, c0, pos.x;\nMAD r, c1, pos.y, r;\nMAD r, c2, pos.z, r;\n"
    "ADD result.position, r, c3;\n"
    "MOV result.texcoord[0], vertex.attrib[1].xyxy;\n"
    "MOV result.texcoord[0].zw, vertex.attrib[2].xyxy;\n"
    "MUL result.texcoord[1], vertex.attrib[3], tint;\n"
    "MOV result.texcoord[2], pos;\n"
    "END\n";

static const char arb_vp_model[] =
    "!!ARBvp1.0\n"
    "ATTRIB st = vertex.attrib[0];\n"
    "ATTRIB pa = vertex.attrib[1];\nATTRIB na = vertex.attrib[2];\n"
    "ATTRIB pb = vertex.attrib[3];\nATTRIB nb = vertex.attrib[4];\n"
    "PARAM c0 = program.local[0];\nPARAM c1 = program.local[1];\n"
    "PARAM c2 = program.local[2];\nPARAM c3 = program.local[3];\n"
    "PARAM light = program.local[4];\nPARAM par = program.local[5];\n"
    "PARAM tint = program.local[7];\n"
    "PARAM k = { 2.0, 1.0, 0.5, 0.0 };\n"
    "PARAM q = { 16128.0, 0.0000306372549, 0.0, 0.0 };\n"
    "TEMP p, n, r, w;\n"
    "SUB p, pb, pa;\nMAD p, p, par.y, pa;\n"
    "SGE r.x, par.y, k.z;\nSUB n, nb, na;\nMAD n, n, r.x, na;\nMAD n, n, k.x, -k.y;\nMOV w, n;\n"
    "DP3 r.x, n, light;\nMIN r.x, r.x, k.w;\nMAD r.x, r.x, par.x, light.w;\n"
    "MAX r.x, r.x, k.w;\nSUB r.x, q.x, r.x;\nMUL r.x, r.x, q.y;\n"
    "MAX r.x, r.x, k.w;\nMIN r.x, r.x, k.y;\n"
    "MOV n, r.x;\nMOV n.w, k.y;\nMUL result.texcoord[1], n, tint;\n"
    "MUL r, c0, p.x;\nMAD r, c1, p.y, r;\nMAD r, c2, p.z, r;\n"
    "ADD result.position, r, c3;\n"
    "MOV result.texcoord[0], k.z;\nMOV result.texcoord[0].xy, st;\n"
    "MOV result.texcoord[2], w;\n"
    "END\n";

#define ARB_TONE \
    "ADD c.rgb, c, tone.z;\nSUB c.rgb, c, 0.5;\nMAD_SAT c.rgb, c, tone.y, 0.5;\n" \
    "POW c.r, c.r, tone.x;\nPOW c.g, c.g, tone.x;\nPOW c.b, c.b, tone.x;\n"

static const char arb_fp_lit[] =
    "!!ARBfp1.0\n"
    "PARAM tone = program.local[6];\n"
    "TEMP t, l, c;\n"
    "TEX t, fragment.texcoord[0], texture[0], 2D;\n"
    "TEX l, fragment.texcoord[0].zwzw, texture[1], 2D;\n"
    "MUL l, l, fragment.texcoord[1];\nMUL l, l, 4.0;\n"
    "SUB c.a, t.a, 0.25;\nKIL c.a;\n"
    "SUB c.a, t.a, 0.75;\nCMP l, c.a, 1.0, l;\n"
    "MUL c.rgb, t, l;\n"
    ARB_TONE
    "MOV c.a, 1.0;\nMOV result.color, c;\n"
    "END\n";

static const char arb_fp_world[] =
    "!!ARBfp1.0\n"
    "PARAM tone = program.local[6];\n"
    "TEMP t, l, c;\n"
    "TEX t, fragment.texcoord[0], texture[0], 2D;\n"
    "TEX l, fragment.texcoord[0].zwzw, texture[1], 2D;\n"
    "MUL l, l, 2.0078431;\n"
    "SUB c.a, t.a, 0.25;\nKIL c.a;\n"
    "SUB c.a, t.a, 0.75;\nCMP l, c.a, 1.0, l;\n"
    "MUL c.rgb, t, l;\n"
    ARB_TONE
    "MOV c.a, 1.0;\nMOV result.color, c;\n"
    "END\n";

static const char arb_fp_light[] =
    "!!ARBfp1.0\n"
    "PARAM radius = program.local[4];\nPARAM minlight = program.local[5];\n"
    "PARAM tone = program.local[6];\n"
    "PARAM pos[4] = { program.local[8..11] };\n"
    "PARAM rgb[4] = { program.local[12..15] };\n"
    "PARAM k = { 2.0078740, -1.0078740, 0.01, 1.0854 };\n"
    "TEMP t, l, c, n, a, h, q, r;\n"
    "TEX t, fragment.texcoord[0], texture[0], 2D;\n"
    "TEX l, fragment.texcoord[0].zwzw, texture[1], 2D;\n"
    "MAD n, fragment.texcoord[1], k.x, k.y;\n"
    "SUB a, pos[0], fragment.texcoord[2];\nDP3 h.x, a, n;\nDP3 q.x, a, a;\n"
    "SUB a, pos[1], fragment.texcoord[2];\nDP3 h.y, a, n;\nDP3 q.y, a, a;\n"
    "SUB a, pos[2], fragment.texcoord[2];\nDP3 h.z, a, n;\nDP3 q.z, a, a;\n"
    "SUB a, pos[3], fragment.texcoord[2];\nDP3 h.w, a, n;\nDP3 q.w, a, a;\n"
    "MAD q, -h, h, q;\nMAX q, q, k.z;\n"
    "RSQ r.x, q.x;\nRSQ r.y, q.y;\nRSQ r.z, q.z;\nRSQ r.w, q.w;\nMUL r, r, q;\n"
    "ABS h, h;\nSUB h, radius, h;\nMAD h, -r, k.w, h;\n"
    "SUB q, h, minlight;\nMAD_SAT q, q, 0.0625, 0.5;\n"
    "MAX h, h, 0.0;\nMUL h, h, q;\n"
    "MAD l, rgb[0], h.x, l;\nMAD l, rgb[1], h.y, l;\nMAD l, rgb[2], h.z, l;\n"
    "MAD_SAT l, rgb[3], h.w, l;\nMUL l, l, 2.0078431;\n"
    "SUB c.a, t.a, 0.25;\nKIL c.a;\n"
    "SUB c.a, t.a, 0.75;\nCMP l, c.a, 1.0, l;\n"
    "MUL c.rgb, t, l;\n"
    ARB_TONE
    "MOV c.a, 1.0;\nMOV result.color, c;\n"
    "END\n";

/* A model's normal is in texcoord[2] (hw_phong.frag) */
static const char arb_fp_phong[] =
    "!!ARBfp1.0\n"
    "PARAM light = program.local[4];\nPARAM par = program.local[5];\n"
    "PARAM tone = program.local[6];\nPARAM tint = program.local[7];\n"
    "PARAM k = { 5120.0, 16128.0, 0.0001225490196, 0.0 };\n"
    "TEMP t, l, c, n;\n"
    "TEX t, fragment.texcoord[0], texture[0], 2D;\n"
    "DP3 n.w, fragment.texcoord[2], fragment.texcoord[2];\n"
    "MAX n.w, n.w, 0.0001;\nRSQ n.w, n.w;\n"
    "MUL n.xyz, fragment.texcoord[2], n.w;\n"
    "DP3 l.x, n, light;\nMIN l.x, l.x, 0.0;\nMAD l.x, l.x, par.x, light.w;\n"
    "MAX l.x, l.x, 0.0;\n"
    "MUL c, n, par.zwww;\nADD c.x, c.x, c.y;\nMAD c.x, n.z, tone.w, c.x;\n"
    "MAX c.x, c.x, 0.0;\n"
    "MUL c.x, c.x, c.x;\nMUL c.x, c.x, c.x;\nMUL c.x, c.x, c.x;\nMUL c.x, c.x, c.x;\n"
    "MAD l.x, -c.x, k.x, l.x;\nMAX l.x, l.x, 0.0;\n"
    "SUB l.x, k.y, l.x;\nMUL l.x, l.x, k.z;\nMAX l.x, l.x, 0.0;\nMIN l.x, l.x, 4.0;\n"
    "MUL l, l.x, tint;\n"
    "SUB c.a, t.a, 0.25;\nKIL c.a;\n"
    "SUB c.a, t.a, 0.75;\nCMP l, c.a, 1.0, l;\n"
    "MUL c.rgb, t, l;\n"
    ARB_TONE
    "MOV c.a, 1.0;\nMOV result.color, c;\n"
    "END\n";

static const char arb_fp_turb[] =
    "!!ARBfp1.0\n"
    "PARAM eye = program.local[4];\nPARAM params = program.local[5];\n"
    "PARAM tone = program.local[6];\n"
    "TEMP t, c, a;\n"
    "MUL a, fragment.texcoord[0].yxyx, 3.14159265;\n"
    "MAD a, eye.w, 0.98174770, a;\n"
    "SIN t.x, a.x;\nSIN t.y, a.y;\n"
    "MAD t.xy, t, 0.125, fragment.texcoord[0];\n"
    "TEX c, t, texture[0], 2D;\n"
    ARB_TONE
    "MOV c.a, params.x;\nMOV result.color, c;\n"
    "END\n";

static const char arb_fp_sky[] =
    "!!ARBfp1.0\n"
    "PARAM eye = program.local[4];\nPARAM tone = program.local[6];\n"
    "PARAM scale = { 1.0, 1.0, 3.0, 0.0078125 };\n"
    "TEMP d, st, back, front, c;\n"
    "SUB d, fragment.texcoord[2], eye;\nMUL d.xyz, d, scale;\n"
    "DP3 d.w, d, d;\nRSQ d.w, d.w;\nMUL d.w, d.w, 378.0;\n"
    "MUL st.xy, d, d.w;\n"
    "MAD back.xy, eye.w, 8.0, st;\nMUL back.xy, back, scale.w;\n"
    "MAD front.xy, eye.w, 16.0, st;\nMUL front.xy, front, scale.w;\n"
    "TEX back, back, texture[0], 2D;\n"
    "TEX front, front, texture[1], 2D;\n"
    "LRP c.rgb, front.a, front, back;\n"
    ARB_TONE
    "MOV c.a, 1.0;\nMOV result.color, c;\n"
    "END\n";

static const char arb_fp_flat[] =
    "!!ARBfp1.0\n"
    "PARAM tone = program.local[6];\n"
    "TEMP t, c;\n"
    "TEX t, fragment.texcoord[0], texture[0], 2D;\n"
    "MUL t, t, fragment.texcoord[1];\n"
    "SUB c.a, t.a, 0.004;\nKIL c.a;\n"
    "MOV c, t;\n"
    ARB_TONE
    "MOV result.color, c;\n"
    "END\n";

/* GLSL, one text for version 1.10 and 3.30 behind a few defines. */
static const char glsl_vs_head_110[] =
    "#version 110\n#define IN attribute\n#define OUT varying\n";
static const char glsl_vs_head_330[] =
    "#version 330 core\n#define IN in\n#define OUT out\n";
static const char glsl_fs_head_110[] =
    "#version 110\n#define IN varying\n#define TEX texture2D\n#define FRAG gl_FragColor\n";
static const char glsl_fs_head_330[] =
    "#version 330 core\n#define IN in\n#define TEX texture\nout vec4 o_color;\n#define FRAG o_color\n";

static const char glsl_uniforms[] =
    "uniform mat4 u_mvp;\nuniform vec4 u_eye_time;\nuniform vec4 u_params;\n"
    "uniform vec4 u_tone;\nuniform vec4 u_color;\n";

static const char glsl_vs[] =
    "IN vec3 a_pos;\nIN vec2 a_st;\nIN vec2 a_lm;\nIN vec4 a_color;\n"
    "OUT vec4 v_uv;\nOUT vec4 v_color;\nOUT vec4 v_pos;\n"
    "void main() {\n"
    "   v_uv = vec4(a_st, a_lm);\n   v_color = a_color * u_color;\n"
    "   v_pos = vec4(a_pos, 1.0);\n   gl_Position = u_mvp * vec4(a_pos, 1.0);\n}\n";

static const char glsl_vs_model[] =
    "IN vec2 a_st;\nIN vec4 a_pos0;\nIN vec4 a_normal0;\nIN vec4 a_pos1;\nIN vec4 a_normal1;\n"
    "OUT vec4 v_uv;\nOUT vec4 v_color;\nOUT vec4 v_pos;\n"
    "void main() {\n"
    "   vec4 p = vec4(mix(a_pos0.xyz, a_pos1.xyz, u_params.y), 1.0);\n"
    "   vec3 n = mix(a_normal0.xyz, a_normal1.xyz, step(0.5, u_params.y)) * 2.0 - 1.0;\n"
    "   float row = max(u_eye_time.w + min(dot(n, u_eye_time.xyz), 0.0) * u_params.x, 0.0);\n"
    "   float l = clamp((16128.0 - row) / 32640.0, 0.0, 1.0);\n"
    "   v_uv = vec4(a_st, 0.5, 0.5);\n   v_color = vec4(l, l, l, 1.0) * u_color;\n"
    "   v_pos = vec4(n, 1.0);\n   gl_Position = u_mvp * p;\n}\n";

static const char glsl_vs_particle[] =
    "IN vec2 a_corner;\nIN vec3 a_pos;\nIN vec4 a_color;\n"
    "OUT vec4 v_uv;\nOUT vec4 v_color;\nOUT vec4 v_pos;\n"
    "void main() {\n"
    "   vec4 c = u_mvp * vec4(a_pos, 1.0);\n"
    "   float size = max(min(c.w * 4.0, 256.0), c.w) * step(8.0, c.w);\n"
    "   v_uv = vec4(0.5);\n   v_color = a_color * u_color;\n   v_pos = vec4(a_pos, 1.0);\n"
    "   gl_Position = vec4(c.xy + a_corner * u_params.xy * size, c.zw);\n}\n";

static const char glsl_fs_common[] =
    "uniform sampler2D tex0;\nuniform sampler2D tex1;\n"
    "IN vec4 v_uv;\nIN vec4 v_color;\nIN vec4 v_pos;\n"
    "vec3 hw_tone(vec3 c) {\n"
    "   c = (c + u_tone.z - 0.5) * u_tone.y + 0.5;\n"
    "   return pow(clamp(c, 0.0, 1.0), vec3(u_tone.x));\n}\n";

static const char glsl_fs_lit[] =
    "void main() {\n"
    "   vec4 t = TEX(tex0, v_uv.xy);\n"
    "   vec3 l = TEX(tex1, v_uv.zw).rgb * v_color.rgb * 4.0;\n"
    "   if (t.a < 0.25) discard;\n   if (t.a < 0.75) l = vec3(1.0);\n"
    "   FRAG = vec4(hw_tone(t.rgb * l), 1.0);\n}\n";

static const char glsl_fs_world[] =
    "void main() {\n"
    "   vec4 t = TEX(tex0, v_uv.xy);\n"
    "   vec3 l = TEX(tex1, v_uv.zw).rgb * 2.0078431;\n"
    "   if (t.a < 0.25) discard;\n   if (t.a < 0.75) l = vec3(1.0);\n"
    "   FRAG = vec4(hw_tone(t.rgb * l), 1.0);\n}\n";

static const char glsl_fs_light[] =
    "uniform vec4 u_light[8];\n"
    "void main() {\n"
    "   vec4 t = TEX(tex0, v_uv.xy);\n"
    "   vec3 l = TEX(tex1, v_uv.zw).rgb;\n"
    "   vec3 n = v_color.rgb * 2.0078740 - 1.0078740;\n"
    "   vec3 a = u_light[0].xyz - v_pos.xyz;\n   vec3 b = u_light[1].xyz - v_pos.xyz;\n"
    "   vec3 c = u_light[2].xyz - v_pos.xyz;\n   vec3 d = u_light[3].xyz - v_pos.xyz;\n"
    "   vec4 h = vec4(dot(a, n), dot(b, n), dot(c, n), dot(d, n));\n"
    "   vec4 q = vec4(dot(a, a), dot(b, b), dot(c, c), dot(d, d));\n"
    "   vec4 v = u_eye_time - abs(h) - sqrt(max(q - h * h, vec4(0.01))) * 1.0854;\n"
    "   v = max(v, vec4(0.0)) * clamp((v - u_params) * 0.0625 + 0.5, 0.0, 1.0);\n"
    "   l += u_light[4].rgb * v.x + u_light[5].rgb * v.y + u_light[6].rgb * v.z\n"
    "      + u_light[7].rgb * v.w;\n"
    "   l = min(l, vec3(1.0)) * 2.0078431;\n"
    "   if (t.a < 0.25) discard;\n   if (t.a < 0.75) l = vec3(1.0);\n"
    "   FRAG = vec4(hw_tone(t.rgb * l), 1.0);\n}\n";

static const char glsl_fs_phong[] =
    "void main() {\n"
    "   vec4 t = TEX(tex0, v_uv.xy);\n"
    "   vec3 n = normalize(v_pos.xyz);\n"
    "   float row = max(u_eye_time.w + min(dot(n, u_eye_time.xyz), 0.0) * u_params.x, 0.0);\n"
    "   float s = max(dot(n, vec3(u_params.zw, u_tone.w)), 0.0);\n"
    "   s = s * s;\n   s = s * s;\n   s = s * s;\n   s = s * s;\n"
    "   row = max(row - s * 5120.0, 0.0);\n"
    "   vec3 l = u_color.rgb * clamp((16128.0 - row) / 8160.0, 0.0, 4.0);\n"
    "   if (t.a < 0.25) discard;\n   if (t.a < 0.75) l = vec3(1.0);\n"
    "   FRAG = vec4(hw_tone(t.rgb * l), 1.0);\n}\n";

static const char glsl_fs_turb[] =
    "void main() {\n"
    "   vec2 st = v_uv.xy + 0.125 * sin(v_uv.yx * 3.14159265 + u_eye_time.w * 0.98174770);\n"
    "   FRAG = vec4(hw_tone(TEX(tex0, st).rgb), u_params.x);\n}\n";

static const char glsl_fs_sky[] =
    "void main() {\n"
    "   vec3 d = v_pos.xyz - u_eye_time.xyz;\n   d.z *= 3.0;\n"
    "   vec2 st = d.xy * (378.0 / length(d));\n"
    "   vec4 back = TEX(tex0, (st + u_eye_time.w * 8.0) / 128.0);\n"
    "   vec4 front = TEX(tex1, (st + u_eye_time.w * 16.0) / 128.0);\n"
    "   FRAG = vec4(hw_tone(mix(back.rgb, front.rgb, front.a)), 1.0);\n}\n";

static const char glsl_fs_flat[] =
    "void main() {\n"
    "   vec4 t = TEX(tex0, v_uv.xy) * v_color;\n"
    "   if (t.a < 0.004) discard;\n"
    "   FRAG = vec4(hw_tone(t.rgb), t.a);\n}\n";

static GLuint gl_compile(GLenum type, const char *head, const char *a, const char *b)
{
    const GLchar *src[4];
    GLuint s = gl.CreateShader(type);
    GLint ok = 0;
    src[0] = head;
    src[1] = glsl_uniforms;
    src[2] = a;
    src[3] = b;
    gl.ShaderSource(s, 4, src, NULL);
    gl.CompileShader(s);
    gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char msg[512];
        msg[0] = '\0';
        gl.GetShaderInfoLog(s, sizeof(msg), NULL, msg);
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-gl: shader: %s\n", msg);
        gl.DeleteShader(s);
        return 0;
    }
    return s;
}

static qboolean gl_glsl_create(void)
{
    static const char *const attribs[HW_IN_COUNT][5] = {
        { "a_pos", "a_st", "a_lm", "a_color", NULL },
        { "a_st", "a_pos0", "a_normal0", "a_pos1", "a_normal1" },
        { "a_corner", "a_pos", "a_color", NULL, NULL }
    };
    const char *fs_src[HW_FS_COUNT];
    const char *vh = gl_core ? glsl_vs_head_330 : glsl_vs_head_110;
    const char *fh = gl_core ? glsl_fs_head_330 : glsl_fs_head_110;
    GLuint vs[HW_IN_COUNT], fs[HW_FS_COUNT];
    int i, j;

    fs_src[HW_FS_LIT]    = glsl_fs_lit;
    fs_src[HW_FS_TURB]   = glsl_fs_turb;
    fs_src[HW_FS_SKY]    = glsl_fs_sky;
    fs_src[HW_FS_FLAT]   = glsl_fs_flat;
    fs_src[HW_FS_WORLD]  = glsl_fs_world;
    fs_src[HW_FS_LIGHT]  = glsl_fs_light;
    fs_src[HW_FS_PHONG]  = glsl_fs_phong;
    if (   !(vs[0] = gl_compile(GL_VERTEX_SHADER, vh, glsl_vs, ""))
        || !(vs[1] = gl_compile(GL_VERTEX_SHADER, vh, glsl_vs_model, ""))
        || !(vs[2] = gl_compile(GL_VERTEX_SHADER, vh, glsl_vs_particle, "")))
        return false;
    for (i = 0; i < HW_FS_COUNT; i++)
        if (!(fs[i] = gl_compile(GL_FRAGMENT_SHADER, fh, glsl_fs_common, fs_src[i])))
            return false;
    for (i = 0; i < HW_PIPE_COUNT; i++)
    {
        gl_glsl_t *g = &gl_glsl[i];
        GLint ok = 0;
        g->prog = gl.CreateProgram();
        gl.AttachShader(g->prog, vs[hw_pipe_desc[i].input]);
        gl.AttachShader(g->prog, fs[hw_pipe_desc[i].fs]);
        for (j = 0; j < 5; j++)
            if (attribs[hw_pipe_desc[i].input][j])
                gl.BindAttribLocation(g->prog, (GLuint)j, attribs[hw_pipe_desc[i].input][j]);
        gl.LinkProgram(g->prog);
        gl.GetProgramiv(g->prog, GL_LINK_STATUS, &ok);
        if (!ok)
            return false;
        g->u_mvp      = gl.GetUniformLocation(g->prog, "u_mvp");
        g->u_eye_time = gl.GetUniformLocation(g->prog, "u_eye_time");
        g->u_params   = gl.GetUniformLocation(g->prog, "u_params");
        g->u_tone     = gl.GetUniformLocation(g->prog, "u_tone");
        g->u_color    = gl.GetUniformLocation(g->prog, "u_color");
        g->u_light    = gl.GetUniformLocation(g->prog, "u_light");
        gl.UseProgram(g->prog);
        gl.Uniform1i(gl.GetUniformLocation(g->prog, "tex0"), 0);
        gl.Uniform1i(gl.GetUniformLocation(g->prog, "tex1"), 1);
    }
    gl.UseProgram(0);
    for (i = 0; i < HW_IN_COUNT; i++)
        gl.DeleteShader(vs[i]);
    for (i = 0; i < HW_FS_COUNT; i++)
        gl.DeleteShader(fs[i]);
    return true;
}

static qboolean gl_arb_load(GLenum target, GLuint *id, const char *text)
{
    GLint pos = -1;
    gl.GenProgramsARB(1, id);
    gl.BindProgramARB(target, *id);
    gl.ProgramStringARB(target, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
    gl.GetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &pos);
    if (pos != -1)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-gl: ARB program error at %d\n", (int)pos);
        return false;
    }
    return true;
}

static qboolean gl_arb_create(void)
{
    qboolean ok =
           gl_arb_load(GL_VERTEX_PROGRAM_ARB, &gl_arb_vp[0], arb_vp)
        && gl_arb_load(GL_VERTEX_PROGRAM_ARB, &gl_arb_vp[1], arb_vp_model)
        && gl_arb_load(GL_FRAGMENT_PROGRAM_ARB, &gl_arb_fp[HW_FS_LIT], arb_fp_lit)
        && gl_arb_load(GL_FRAGMENT_PROGRAM_ARB, &gl_arb_fp[HW_FS_TURB], arb_fp_turb)
        && gl_arb_load(GL_FRAGMENT_PROGRAM_ARB, &gl_arb_fp[HW_FS_SKY], arb_fp_sky)
        && gl_arb_load(GL_FRAGMENT_PROGRAM_ARB, &gl_arb_fp[HW_FS_FLAT], arb_fp_flat)
        && gl_arb_load(GL_FRAGMENT_PROGRAM_ARB, &gl_arb_fp[HW_FS_WORLD], arb_fp_world)
        && gl_arb_load(GL_FRAGMENT_PROGRAM_ARB, &gl_arb_fp[HW_FS_LIGHT], arb_fp_light)
        && gl_arb_load(GL_FRAGMENT_PROGRAM_ARB, &gl_arb_fp[HW_FS_PHONG], arb_fp_phong);
    gl.BindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
    gl.BindProgramARB(GL_FRAGMENT_PROGRAM_ARB, 0);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Device entry points                                                 */
/* ------------------------------------------------------------------ */

static int hwgl_tex_create(int w, int h, int levels, unsigned flags)
{
    int i, l;
    if (!gl_generation)
        return -1;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (!gl_tex[i].used)
            break;
    if (i == HW_MAX_TEXTURES)
        return -1;
    gl.GenTextures(1, &gl_tex[i].id);
    gl.BindTexture(GL_TEXTURE_2D, gl_tex[i].id);
    for (l = 0; l < levels; l++)
        gl.TexImage2D(GL_TEXTURE_2D, l, GL_RGBA, (w >> l) ? (w >> l) : 1,
                      (h >> l) ? (h >> l) : 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
    if (flags & HW_TEX_LINEAR_CLAMP)
    {
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    else
    {
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                         levels > 1 ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    gl.BindTexture(GL_TEXTURE_2D, 0);
    gl_tex[i].used   = 1;
    gl_tex[i].levels = (unsigned char)levels;
    gl_tex[i].filter = 0;
    return i;
}

static void hwgl_tex_upload(int tex, int level, int x, int y, int w, int h,
                            const unsigned char *rgba, int pitch)
{
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !gl_tex[tex].used)
        return;
    gl.BindTexture(GL_TEXTURE_2D, gl_tex[tex].id);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, pitch / 4);
    gl.TexSubImage2D(GL_TEXTURE_2D, level, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    gl.BindTexture(GL_TEXTURE_2D, 0);
}

static void hwgl_tex_destroy(int tex)
{
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !gl_tex[tex].used)
        return;
    gl.DeleteTextures(1, &gl_tex[tex].id);
    gl_tex[tex].used = 0;
}

static int hwgl_vb_create(const hw_vertex_t *v, unsigned count)
{
    int i;
    if (!gl_generation || !count)
        return -1;
    for (i = 0; i < GL_MAX_VBS; i++)
        if (!gl_vbs[i].buf && !gl_vbs[i].mem)
            break;
    if (i == GL_MAX_VBS)
        return -1;
    if (gl_have_vbo)
    {
        gl.GenBuffers(1, &gl_vbs[i].buf);
        gl.BindBuffer(GL_ARRAY_BUFFER, gl_vbs[i].buf);
        gl.BufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(count * sizeof(*v)), v, GL_STATIC_DRAW);
        gl.BindBuffer(GL_ARRAY_BUFFER, 0);
    }
    else
    {
        gl_vbs[i].mem = (hw_vertex_t *)malloc(count * sizeof(*v));
        if (!gl_vbs[i].mem)
            return -1;
        memcpy(gl_vbs[i].mem, v, count * sizeof(*v));
    }
    return i;
}

/* Without buffer objects the array the draws read is the one lent. */
static hw_vertex_t *hwgl_vb_lend(unsigned count, int *vb)
{
    int i;
    if (!gl_generation || !count || gl_have_vbo)
        return NULL;
    for (i = 0; i < GL_MAX_VBS; i++)
        if (!gl_vbs[i].buf && !gl_vbs[i].mem)
            break;
    if (i == GL_MAX_VBS)
        return NULL;
    gl_vbs[i].mem = (hw_vertex_t *)malloc(count * sizeof(hw_vertex_t));
    if (!gl_vbs[i].mem)
        return NULL;
    *vb = i;
    return gl_vbs[i].mem;
}

static int hwgl_vb_done(int vb, unsigned used)
{
    (void)used;
    return vb;
}

static void hwgl_vb_destroy(int vb)
{
    if (vb < 0 || vb >= GL_MAX_VBS)
        return;
    if (gl_vbs[vb].buf)
        gl.DeleteBuffers(1, &gl_vbs[vb].buf);
    free(gl_vbs[vb].mem);
    gl_vbs[vb].buf = 0;
    gl_vbs[vb].mem = NULL;
}

static qboolean hwgl_frame_begin(int *pw, int *ph, hw_frame_t *frame)
{
    gl_in_frame = false;
    if (!gl_generation)
        return false;
    gl_w = *pw;
    gl_h = *ph;
    frame->verts   = gl_verts;
    frame->indices = gl_indices;
    frame->consts  = gl_consts;
    frame->consts_stride = sizeof(hw_consts_t);
    gl_in_frame    = true;
    return true;
}

/* Points the vertex arrays at a buffer (base NULL) or at memory. */
static void gl_set_arrays(const hw_vertex_t *base)
{
    const char *p = (const char *)base;
    GLsizei stride = sizeof(hw_vertex_t);
    if (gl_mode == GLM_FIXED)
    {
        gl.VertexPointer(3, GL_FLOAT, stride, p + offsetof(hw_vertex_t, pos));
        gl.ColorPointer(4, GL_UNSIGNED_BYTE, stride, p + offsetof(hw_vertex_t, color));
        if (gl_have_multitex)
        {
            gl.ClientActiveTexture(GL_TEXTURE0 + 1);
            gl.TexCoordPointer(2, GL_FLOAT, stride, p + offsetof(hw_vertex_t, lm));
            gl.ClientActiveTexture(GL_TEXTURE0);
        }
        gl.TexCoordPointer(2, GL_FLOAT, stride, p + offsetof(hw_vertex_t, st));
    }
    else
    {
        gl.VertexAttribPointer(0, 3, GL_FLOAT, 0, stride, p + offsetof(hw_vertex_t, pos));
        gl.VertexAttribPointer(1, 2, GL_FLOAT, 0, stride, p + offsetof(hw_vertex_t, st));
        gl.VertexAttribPointer(2, 2, GL_FLOAT, 0, stride, p + offsetof(hw_vertex_t, lm));
        gl.VertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, 1, stride, p + offsetof(hw_vertex_t, color));
    }
}

/* The same for a posed draw: texture coordinates, then the two poses */
static void gl_set_pose_arrays(const hw_draw_t *d, const char *base)
{
    gl.VertexAttribPointer(0, 2, GL_FLOAT, 0, 2 * sizeof(float), base + d->st);
    gl.VertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, 1, sizeof(hw_pose_t),
                           base + d->pose[0] + offsetof(hw_pose_t, pos));
    gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, 1, sizeof(hw_pose_t),
                           base + d->pose[0] + offsetof(hw_pose_t, normal));
    gl.VertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, 1, sizeof(hw_pose_t),
                           base + d->pose[1] + offsetof(hw_pose_t, pos));
    gl.VertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, 1, sizeof(hw_pose_t),
                           base + d->pose[1] + offsetof(hw_pose_t, normal));
}

/* And for particles: corners, and one of these an instance */
static void gl_set_particle_arrays(const hw_draw_t *d, const char *base)
{
    gl.VertexAttribPointer(0, 2, GL_FLOAT, 0, 2 * sizeof(float), base + d->st);
    gl.VertexAttribPointer(1, 3, GL_FLOAT, 0, sizeof(hw_particle_t),
                           base + d->pose[0] + offsetof(hw_particle_t, pos));
    gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, 1, sizeof(hw_particle_t),
                           base + d->pose[0] + offsetof(hw_particle_t, color));
}

/* The constants as GL wants them: clip depth runs -1..1 here. */
static void gl_set_consts(const hw_consts_t *in, int pipe)
{
    hw_consts_t c = *in;
    int i;

    for (i = 0; i < 4; i++)
        c.mvp[i * 4 + 2] = 2.0f * c.mvp[i * 4 + 2] - c.mvp[i * 4 + 3];

    if (gl_mode == GLM_GLSL)
    {
        const gl_glsl_t *g = &gl_glsl[pipe];
        gl.UniformMatrix4fv(g->u_mvp, 1, 0, c.mvp);
        gl.Uniform4fv(g->u_eye_time, 1, c.eye_time);
        gl.Uniform4fv(g->u_params, 1, c.params);
        gl.Uniform4fv(g->u_tone, 1, c.tone);
        gl.Uniform4fv(g->u_color, 1, c.color);
        if (pipe == HW_PIPE_LIGHT)
            gl.Uniform4fv(g->u_light, 2 * HW_DRAW_LIGHTS, &c.light_pos[0][0]);
    }
    else if (gl_mode == GLM_ARB2)
    {
        const float *f = (const float *)&c;
        for (i = 0; i < 8; i++)
        {
            gl.ProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, (GLuint)i, f + i * 4);
            gl.ProgramLocalParameter4fvARB(GL_FRAGMENT_PROGRAM_ARB, (GLuint)i, f + i * 4);
        }
        if (pipe == HW_PIPE_LIGHT)
            for (; i < 8 + 2 * HW_DRAW_LIGHTS; i++)
                gl.ProgramLocalParameter4fvARB(GL_FRAGMENT_PROGRAM_ARB, (GLuint)i, f + i * 4);
    }
    else
    {
        gl.MatrixMode(GL_PROJECTION);
        gl.LoadMatrixf(c.mvp);
        gl.MatrixMode(GL_TEXTURE);
        gl.LoadIdentity();
        gl.MatrixMode(GL_MODELVIEW);
        gl.Color4f(c.color[0], c.color[1], c.color[2],
                   hw_pipe_desc[pipe].fs == HW_FS_TURB ? c.params[0] : c.color[3]);
    }
}

static void gl_set_pipe(int pipe)
{
    const hw_pipe_desc_t *p = &hw_pipe_desc[pipe];

    if (p->depth_test)
        gl.Enable(GL_DEPTH_TEST);
    else
        gl.Disable(GL_DEPTH_TEST);
    gl.DepthMask((GLboolean)(p->depth_write ? 1 : 0));
    if (p->blend)
    {
        gl.Enable(GL_BLEND);
        gl.BlendFunc(GL_SRC_ALPHA, p->blend == 2 ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
    }
    else
        gl.Disable(GL_BLEND);
    if (p->cull)
        gl.Enable(GL_CULL_FACE);
    else
        gl.Disable(GL_CULL_FACE);

    if (gl_mode == GLM_GLSL)
        gl.UseProgram(gl_glsl[pipe].prog);
    else if (gl_mode == GLM_ARB2)
    {
        gl.BindProgramARB(GL_VERTEX_PROGRAM_ARB, gl_arb_vp[p->input]);
        gl.BindProgramARB(GL_FRAGMENT_PROGRAM_ARB, gl_arb_fp[p->fs]);
    }
    else
    {
        /* Unit 1 is the lightmap, on lit world surfaces only. */
        const GLboolean seen = pipe != HW_PIPE_SKY;     /* (gl_draw_dome) */
        int lightmap = (pipe == HW_PIPE_WORLD);
        int vcolor   = (pipe == HW_PIPE_ALIAS || pipe == HW_PIPE_SPRITE
                     || pipe == HW_PIPE_SHADOW || pipe == HW_PIPE_2D
                     || pipe == HW_PIPE_OVER || pipe == HW_PIPE_ADD
                     || pipe == HW_PIPE_2D_ADD);
        gl.ColorMask(seen, seen, seen, seen);
        if (gl_have_multitex)
        {
            gl.ActiveTexture(GL_TEXTURE0 + 1);
            gl.ClientActiveTexture(GL_TEXTURE0 + 1);
            if (lightmap)
            {
                gl.Enable(GL_TEXTURE_2D);
                gl.EnableClientState(GL_TEXTURE_COORD_ARRAY);
                gl.TexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE,
                           gl_have_combine ? GL_COMBINE : GL_MODULATE);
                if (gl_have_combine)
                    gl.TexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 2);
            }
            else
            {
                gl.Disable(GL_TEXTURE_2D);
                gl.DisableClientState(GL_TEXTURE_COORD_ARRAY);
            }
            gl.ActiveTexture(GL_TEXTURE0);
            gl.ClientActiveTexture(GL_TEXTURE0);
        }
        if (vcolor)
            gl.EnableClientState(GL_COLOR_ARRAY);
        else
            gl.DisableClientState(GL_COLOR_ARRAY);
        /* An alias vertex carries a quarter of its light. */
        if (pipe == HW_PIPE_ALIAS && gl_have_combine)
        {
            gl.TexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
            gl.TexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 4);
        }
        else
        {
            if (gl_have_combine)
                gl.TexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 1);
            gl.TexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE,
                       (vcolor || p->blend) ? GL_MODULATE : GL_REPLACE);
        }
        gl.AlphaFunc(GL_GREATER, pipe == HW_PIPE_2D || pipe == HW_PIPE_SHADOW
                     || pipe == HW_PIPE_OVER || pipe == HW_PIPE_ADD
                     || pipe == HW_PIPE_2D_ADD ? 0.004f : 0.25f);
    }
}

/* Fixed function's sky.  What the shaders ask at each pixel, where on its two
 * layers one looks, is asked at the corners of a dome about the eye.  The
 * surfaces the sky is seen through come before all else and only leave their
 * depth; the dome is then drawn where they are. */
#define GL_DOME_ROWS    24      /* from the horizon up, and as many down */
#define GL_DOME_COLUMNS 96
#define GL_DOME_VERTS   ((2 * GL_DOME_ROWS + 1) * (GL_DOME_COLUMNS + 1))
#define GL_DOME_INDICES (2 * GL_DOME_ROWS * GL_DOME_COLUMNS * 6)

static qboolean gl_dome_create(void)
{
    hw_vertex_t *v;
    unsigned *index;
    int i, j;

    gl_dome = (hw_vertex_t *)calloc(1, GL_DOME_VERTS * sizeof(hw_vertex_t)
                                       + GL_DOME_INDICES * sizeof(unsigned));
    if (!gl_dome)
        return false;
    v     = gl_dome;
    index = (unsigned *)(gl_dome + GL_DOME_VERTS);
    for (j = -GL_DOME_ROWS; j <= GL_DOME_ROWS; j++)
    {
        /* (how far from the layer's middle, and how high that is seen) */
        const float along = cosf(abs(j) * (float)(M_PI / 2) / GL_DOME_ROWS);
        const float high  = sinf(j * (float)(M_PI / 2) / GL_DOME_ROWS) / 3.0f;
        const float scale = 64.0f / sqrtf(along * along + high * high);

        for (i = 0; i <= GL_DOME_COLUMNS; i++, v++)
        {
            const float x = cosf(i * (float)(M_PI * 2) / GL_DOME_COLUMNS) * along;
            const float y = sinf(i * (float)(M_PI * 2) / GL_DOME_COLUMNS) * along;

            v->pos[0] = x * scale;
            v->pos[1] = y * scale;
            v->pos[2] = high * scale;
            v->st[0]  = x * (378.0f / 128.0f);
            v->st[1]  = y * (378.0f / 128.0f);
            if (j < GL_DOME_ROWS && i < GL_DOME_COLUMNS)
            {
                const unsigned at = (unsigned)(v - gl_dome);

                *index++ = at;
                *index++ = at + 1;
                *index++ = at + GL_DOME_COLUMNS + 1;
                *index++ = at + 1;
                *index++ = at + GL_DOME_COLUMNS + 2;
                *index++ = at + GL_DOME_COLUMNS + 1;
            }
        }
    }
    return true;
}

static void gl_draw_dome(const hw_draw_t *d)
{
    const hw_consts_t *in = &gl_consts[d->consts];
    const float *eye = in->eye_time;
    float m[16];
    int i;

    memcpy(m, in->mvp, sizeof(m));
    for (i = 0; i < 4; i++)
        m[12 + i] += m[i] * eye[0] + m[4 + i] * eye[1] + m[8 + i] * eye[2];
    for (i = 0; i < 4; i++)
        m[i * 4 + 2] = m[i * 4 + 3];    /* (at the far end) */

    if (gl_have_vbo)
    {
        gl.BindBuffer(GL_ARRAY_BUFFER, 0);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }
    gl_set_arrays(gl_dome);
    gl.ColorMask(1, 1, 1, 1);
    gl.DepthMask(0);
    gl.DepthFunc(GL_GREATER);
    gl.Disable(GL_CULL_FACE);
    gl.Disable(GL_ALPHA_TEST);
    gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl.MatrixMode(GL_PROJECTION);
    gl.LoadMatrixf(m);
    for (i = 0; i < 2; i++)
    {
        const float moved = eye[3] * (i ? 0.125f : 0.0625f);

        gl.MatrixMode(GL_TEXTURE);
        gl.LoadIdentity();
        gl.Translatef(moved - floorf(moved), moved - floorf(moved), 0.0f);
        gl.BindTexture(GL_TEXTURE_2D, gl_tex[i ? d->tex1 : d->tex0].id);
        if (i)
            gl.Enable(GL_BLEND);
        gl.DrawElements(GL_TRIANGLES, GL_DOME_INDICES, GL_UNSIGNED_INT,
                        gl_dome + GL_DOME_VERTS);
    }
    gl.DepthFunc(GL_LEQUAL);
    gl.Enable(GL_ALPHA_TEST);
    if (gl_have_vbo)
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl_stream_ib);
}

static void hwgl_frame_end(const hw_draw_t *draws, unsigned num_draws,
                           unsigned num_verts, unsigned num_indices,
                           unsigned num_consts, const int *scissor)
{
    unsigned i;
    static const int arrays[HW_IN_COUNT] = { 4, 5, 3 };
    int input = HW_IN_VERTEX, cur_buf = -2;
    int cur_pipe = -1, cur_vb = -2, cur_t0 = -1, cur_t1 = -1, cur_sc = -1;
    unsigned cur_consts = ~0u;
    const unsigned first = gl_mode == GLM_FIXED ? 0 : num_draws;
    const hw_draw_t *sky = NULL;
    const unsigned *index_base = gl_indices;

    (void)num_consts;
    if (!gl_in_frame)
        return;
    gl_in_frame = false;

    if (gl.BindFramebuffer && gl_hw.get_current_framebuffer)
        gl.BindFramebuffer(GL_FRAMEBUFFER, (GLuint)gl_hw.get_current_framebuffer());
    gl.Viewport(0, 0, gl_w, gl_h);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(1, 1, 1, 1);
    gl.DepthMask(1);
    gl.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    gl.Enable(GL_SCISSOR_TEST);
    gl.FrontFace(GL_CW);
    gl.CullFace(GL_BACK);
    gl.DepthFunc(GL_LEQUAL);
    gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    if (gl_core)
        gl.BindVertexArray(gl_vao);
    if (gl_have_vbo)
    {
        gl.BindBuffer(GL_ARRAY_BUFFER, gl_stream_vb);
        gl.BufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(num_verts * sizeof(hw_vertex_t)),
                      gl_verts, GL_STREAM_DRAW);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl_stream_ib);
        gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(num_indices * sizeof(unsigned)),
                      gl_indices, GL_STREAM_DRAW);
        index_base = NULL;
    }
    if (gl_mode == GLM_FIXED)
    {
        gl.MatrixMode(GL_MODELVIEW);
        gl.LoadIdentity();
        gl.Enable(GL_TEXTURE_2D);
        gl.Enable(GL_ALPHA_TEST);
        gl.EnableClientState(GL_VERTEX_ARRAY);
        gl.EnableClientState(GL_TEXTURE_COORD_ARRAY);
    }
    else
    {
        for (i = 0; i < 4; i++)
            gl.EnableVertexAttribArray(i);
        if (gl_mode == GLM_ARB2)
        {
            gl.Enable(GL_VERTEX_PROGRAM_ARB);
            gl.Enable(GL_FRAGMENT_PROGRAM_ARB);
        }
    }

    for (i = first; i < 2 * num_draws; i++)
    {
        const hw_draw_t *d = &draws[i % num_draws];
        int sc = (d->flags & HW_DRAW_SCISSOR) ? 1 : 0;

        if (i == num_draws && sky)
        {
            gl_draw_dome(sky);
            cur_pipe = -1;
            cur_vb = cur_buf = -2;
            cur_t0 = -1;
            cur_consts = ~0u;
        }
        if (d->tex0 < 0 || d->tex1 < 0 || !gl_tex[d->tex0].used || !gl_tex[d->tex1].used)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || (!gl_vbs[d->vb].buf && !gl_vbs[d->vb].mem)))
            continue;
        if (gl_mode == GLM_FIXED && (d->pipe == HW_PIPE_SKY) != (i < num_draws))
            continue;           /* (the sky first) */
        if (d->pipe != cur_pipe)
        {
            gl_set_pipe(d->pipe);
            if (hw_pipe_desc[d->pipe].input != input)
            {
                const int had = arrays[input];
                int k;
                input = hw_pipe_desc[d->pipe].input;
                for (k = had; k < arrays[input]; k++)
                    gl.EnableVertexAttribArray((GLuint)k);
                for (k = arrays[input]; k < had; k++)
                    gl.DisableVertexAttribArray((GLuint)k);
            }
            cur_pipe   = d->pipe;
            cur_consts = ~0u;
        }
        if (sc != cur_sc)
        {
            if (sc)
                gl.Scissor(scissor[0], gl_h - (scissor[1] + scissor[3]), scissor[2], scissor[3]);
            else
                gl.Scissor(0, 0, gl_w, gl_h);
            cur_sc = sc;
        }
        if (i < num_draws)
            sky = d;
        if (input == HW_IN_POSES)
        {
            if (gl_have_vbo && d->vb != cur_buf)
                gl.BindBuffer(GL_ARRAY_BUFFER, gl_vbs[d->vb].buf);
            gl_set_pose_arrays(d, (const char *)gl_vbs[d->vb].mem);
            cur_buf = d->vb;
            cur_vb  = -2;
        }
        else if (input == HW_IN_PARTICLES)
        {
            if (gl_have_vbo && cur_buf != HW_VB_STREAM)
                gl.BindBuffer(GL_ARRAY_BUFFER, gl_stream_vb);
            gl_set_particle_arrays(d, gl_have_vbo ? NULL : (const char *)gl_verts);
            cur_buf = HW_VB_STREAM;
            cur_vb  = -2;
        }
        else if (d->vb != cur_vb)
        {
            if (gl_have_vbo)
            {
                gl.BindBuffer(GL_ARRAY_BUFFER,
                              d->vb == HW_VB_STREAM ? gl_stream_vb : gl_vbs[d->vb].buf);
                gl_set_arrays(NULL);
            }
            else
                gl_set_arrays(d->vb == HW_VB_STREAM ? gl_verts : gl_vbs[d->vb].mem);
            cur_vb = cur_buf = d->vb;
        }
        if (d->consts != cur_consts)
        {
            gl_set_consts(&gl_consts[d->consts], d->pipe);
            cur_consts = d->consts;
        }
        if (d->tex1 != cur_t1 && gl.ActiveTexture)
        {
            gl.ActiveTexture(GL_TEXTURE0 + 1);
            gl.BindTexture(GL_TEXTURE_2D, gl_tex[d->tex1].id);
            gl.ActiveTexture(GL_TEXTURE0);
            cur_t1 = d->tex1;
        }
        if (d->tex0 != cur_t0)
        {
            gl_tex_t *t = &gl_tex[d->tex0];
            gl.BindTexture(GL_TEXTURE_2D, t->id);
            /* A filter is the texture's own state here */
            if (t->levels > 1 && t->filter != hw_level_filter)
            {
                const int f = hw_level_filter & HW_FILTER_LINEAR;
                t->filter = (unsigned char)hw_level_filter;
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f ? GL_LINEAR : GL_NEAREST);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                 (hw_level_filter & HW_FILTER_NO_MIPS)
                                 ? (f ? GL_LINEAR : GL_NEAREST)
                                 : (f ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST));
            }
            cur_t0 = d->tex0;
        }
        if (d->flags & HW_DRAW_GRAB)
            gl.CopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, gl_w, gl_h);
        if (input == HW_IN_PARTICLES)
        {
            gl.VertexAttribDivisor(1, 1);
            gl.VertexAttribDivisor(2, 1);
            gl.DrawElementsInstanced(GL_TRIANGLES, (GLsizei)d->count, GL_UNSIGNED_INT,
                                     index_base + d->first, (GLsizei)d->instances);
            gl.VertexAttribDivisor(1, 0);
            gl.VertexAttribDivisor(2, 0);
        }
        else
            gl.DrawElements(GL_TRIANGLES, (GLsizei)d->count, GL_UNSIGNED_INT,
                            index_base + d->first);

        /* Fixed function has no way to leave the fullbright texels (half
         * alpha) out of the lighting, so they are drawn again, unlit,
         * over what was just drawn. */
        if (gl_mode == GLM_FIXED && (d->pipe == HW_PIPE_WORLD || d->pipe == HW_PIPE_ALIAS))
        {
            if (gl_have_multitex)
            {
                gl.ActiveTexture(GL_TEXTURE0 + 1);
                gl.Disable(GL_TEXTURE_2D);
                gl.ActiveTexture(GL_TEXTURE0);
            }
            gl.DisableClientState(GL_COLOR_ARRAY);
            gl.Color4f(1.0f, 1.0f, 1.0f, 1.0f);
            if (gl_have_combine)
                gl.TexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 1);
            gl.TexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
            gl.AlphaFunc(GL_LESS, 0.75f);
            gl.DepthMask(0);
            /* (a hole's texels are below that too, but left no depth) */
            gl.DepthFunc(GL_EQUAL);
            gl.DrawElements(GL_TRIANGLES, (GLsizei)d->count, GL_UNSIGNED_INT, index_base + d->first);
            gl.DepthFunc(GL_LEQUAL);
            cur_pipe = -1;
        }
    }

    /* Leave the context as a frontend expects to find it. */
    gl.Disable(GL_CULL_FACE);
    gl.FrontFace(GL_CCW);
    if (gl_mode == GLM_FIXED)
    {
        gl.DisableClientState(GL_VERTEX_ARRAY);
        gl.DisableClientState(GL_TEXTURE_COORD_ARRAY);
        gl.DisableClientState(GL_COLOR_ARRAY);
        gl.Disable(GL_ALPHA_TEST);
        gl.MatrixMode(GL_TEXTURE);
        gl.LoadIdentity();
        gl.MatrixMode(GL_PROJECTION);
        gl.LoadIdentity();
        gl.MatrixMode(GL_MODELVIEW);
        gl.Color4f(1.0f, 1.0f, 1.0f, 1.0f);
        if (gl_have_combine)
            gl.TexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 1);
        gl.TexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        if (gl_have_multitex)
        {
            gl.ActiveTexture(GL_TEXTURE0 + 1);
            gl.ClientActiveTexture(GL_TEXTURE0 + 1);
            gl.Disable(GL_TEXTURE_2D);
            gl.DisableClientState(GL_TEXTURE_COORD_ARRAY);
            gl.ActiveTexture(GL_TEXTURE0);
            gl.ClientActiveTexture(GL_TEXTURE0);
        }
    }
    else
    {
        for (i = 0; i < 5; i++)
            gl.DisableVertexAttribArray(i);
        if (gl_mode == GLM_ARB2)
        {
            gl.Disable(GL_VERTEX_PROGRAM_ARB);
            gl.Disable(GL_FRAGMENT_PROGRAM_ARB);
        }
        else
            gl.UseProgram(0);
    }
    if (gl.ActiveTexture)
    {
        gl.ActiveTexture(GL_TEXTURE0 + 1);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        gl.ActiveTexture(GL_TEXTURE0);
    }
    gl.BindTexture(GL_TEXTURE_2D, 0);
    if (gl_have_vbo)
    {
        gl.BindBuffer(GL_ARRAY_BUFFER, 0);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }
    if (gl_core)
        gl.BindVertexArray(0);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_BLEND);
    gl.DepthMask(1);
}

static unsigned hwgl_generation(void)
{
    return gl_generation;
}

/* ------------------------------------------------------------------ */
/* Context                                                             */
/* ------------------------------------------------------------------ */

static qboolean gl_has_extension(const char *name)
{
    size_t len = strlen(name);
    if (gl_core && gl.GetStringi)
    {
        GLint n = 0, i;
        gl.GetIntegerv(GL_NUM_EXTENSIONS, &n);
        for (i = 0; i < n; i++)
        {
            const char *e = (const char *)gl.GetStringi(GL_EXTENSIONS, (GLuint)i);
            if (e && !strcmp(e, name))
                return true;
        }
        return false;
    }
    else
    {
        const char *e = (const char *)gl.GetString(GL_EXTENSIONS);
        while (e && *e)
        {
            const char *sp = strchr(e, ' ');
            size_t n = sp ? (size_t)(sp - e) : strlen(e);
            if (n == len && !strncmp(e, name, len))
                return true;
            e = sp ? sp + 1 : NULL;
        }
        return false;
    }
}

static void gl_resources_destroy(void)
{
    int i;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (gl_tex[i].used)
            hwgl_tex_destroy(i);
    for (i = 0; i < GL_MAX_VBS; i++)
        hwgl_vb_destroy(i);
    if (gl_stream_vb && gl.DeleteBuffers)
        gl.DeleteBuffers(1, &gl_stream_vb);
    if (gl_stream_ib && gl.DeleteBuffers)
        gl.DeleteBuffers(1, &gl_stream_ib);
    if (gl_vao && gl.DeleteVertexArrays)
        gl.DeleteVertexArrays(1, &gl_vao);
    if (gl_mode == GLM_GLSL && gl.DeleteProgram)
        for (i = 0; i < HW_PIPE_COUNT; i++)
            if (gl_glsl[i].prog)
                gl.DeleteProgram(gl_glsl[i].prog);
    if (gl_mode == GLM_ARB2 && gl.DeleteProgramsARB)
    {
        gl.DeleteProgramsARB(2, gl_arb_vp);
        gl.DeleteProgramsARB(HW_FS_COUNT, gl_arb_fp);
    }
    gl_stream_vb = gl_stream_ib = gl_vao = 0;
    memset(gl_glsl, 0, sizeof(gl_glsl));
    gl_arb_vp[0] = gl_arb_vp[1] = 0;
    memset(gl_arb_fp, 0, sizeof(gl_arb_fp));
    free(gl_dome);
    gl_dome = NULL;
    free(gl_verts);
    free(gl_indices);
    free(gl_consts);
    gl_verts   = NULL;
    gl_indices = NULL;
    gl_consts  = NULL;
}

static void hwgl_context_destroy(void)
{
    hw_render_context_lost();
    if (gl_generation)
        gl_resources_destroy();
    gl_generation = 0;
}

static void hwgl_context_reset(void)
{
    const char *version;
    retro_proc_address_t proc;
    qboolean have_arb2, have_glsl, ok = true;
    int major = 1, minor = 1;

    if (gl_generation)
        hwgl_context_destroy();
    memset(&gl, 0, sizeof(gl));
#define X(ret, name, args) \
    proc = gl_hw.get_proc_address("gl" #name); \
    memcpy(&gl.name, &proc, sizeof(proc)); \
    if (!gl.name) ok = false;
    GLF_LIST(X)
#undef X
#define X(ret, name, args) \
    proc = gl_hw.get_proc_address("gl" #name); \
    memcpy(&gl.name, &proc, sizeof(proc));
    GLF_OPT_LIST(X)
#undef X
    if (!ok)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-gl: OpenGL entry points missing\n");
        return;
    }
    version = (const char *)gl.GetString(GL_VERSION);
    if (version)
    {
        major = atoi(version);
        if (strchr(version, '.'))
            minor = atoi(strchr(version, '.') + 1);
    }

    gl_have_multitex = (gl.ActiveTexture && gl.ClientActiveTexture) ? true : false;
    gl_have_combine  = (major > 1 || minor >= 3) ? true : false;
    gl_have_vbo      = (gl.GenBuffers && gl.BindBuffer && gl.BufferData) ? true : false;
    have_glsl = gl.CreateShader && gl.LinkProgram && gl.VertexAttribPointer && major >= 2;
    have_arb2 = !gl_core && gl.ProgramStringARB && gl.VertexAttribPointer
             && gl_has_extension("GL_ARB_vertex_program")
             && gl_has_extension("GL_ARB_fragment_program");

    /* The mode: what was asked for where the context can do it, else
     * the next one down.  Auto on a compatibility context is ARB2. */
    if (gl_core)
        gl_mode = GLM_GLSL;
    else if (gl_option == GLO_GLSL)
        gl_mode = have_glsl ? GLM_GLSL : (have_arb2 ? GLM_ARB2 : GLM_FIXED);
    else if (gl_option == GLO_FIXED)
        gl_mode = GLM_FIXED;
    else
        gl_mode = have_arb2 ? GLM_ARB2 : (have_glsl ? GLM_GLSL : GLM_FIXED);

    if (gl_mode == GLM_FIXED && (!gl.MatrixMode || !gl.VertexPointer || !gl.TexEnvi))
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-gl: no fixed function pipeline in this context\n");
        return;
    }

    gl_verts   = (hw_vertex_t *)malloc(sizeof(hw_vertex_t) * HW_MAX_VERTS);
    gl_indices = (unsigned *)malloc(sizeof(unsigned) * HW_MAX_INDICES);
    gl_consts  = (hw_consts_t *)malloc(sizeof(hw_consts_t) * HW_MAX_CONSTS);
    if (!gl_verts || !gl_indices || !gl_consts)
    {
        gl_resources_destroy();
        return;
    }
    if (gl_have_vbo)
    {
        gl.GenBuffers(1, &gl_stream_vb);
        gl.GenBuffers(1, &gl_stream_ib);
    }
    if (gl_core && gl.GenVertexArrays)
        gl.GenVertexArrays(1, &gl_vao);
    if (   (gl_mode == GLM_GLSL && !gl_glsl_create())
        || (gl_mode == GLM_ARB2 && !gl_arb_create())
        || (gl_mode == GLM_FIXED && !gl_dome_create()))
    {
        gl_resources_destroy();
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-gl: could not build the programs\n");
        return;
    }
    hw_gpu_poses = hw_gpu_lights = (gl_mode != GLM_FIXED);
    /* Instances: OpenGL 3.3, and the ARB programs are older than them. */
    hw_gpu_particles = gl_mode == GLM_GLSL && (major > 3 || (major == 3 && minor >= 3))
                    && gl.VertexAttribDivisor && gl.DrawElementsInstanced;
    /* The picture's size is no power of two. */
    hw_can_grab = gl.CopyTexSubImage2D
               && (major >= 2 || gl_has_extension("GL_ARB_texture_non_power_of_two")) ? -1 : 0;
    gl_generation = ++gl_counter;
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "hw-gl: context up, OpenGL %d.%d, %s\n", major, minor,
               gl_mode == GLM_GLSL ? (gl_core ? "GLSL 3.30" : "GLSL 1.10")
               : gl_mode == GLM_ARB2 ? "ARB2 programs" : "fixed function");
}

static qboolean gl_request(unsigned type, unsigned major, unsigned minor)
{
    memset(&gl_hw, 0, sizeof(gl_hw));
    gl_hw.context_type       = (enum retro_hw_context_type)type;
    gl_hw.version_major      = major;
    gl_hw.version_minor      = minor;
    gl_hw.context_reset      = hwgl_context_reset;
    gl_hw.context_destroy    = hwgl_context_destroy;
    gl_hw.depth              = true;
    gl_hw.bottom_left_origin = true;
    return environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &gl_hw) ? true : false;
}

static qboolean hwgl_init(void)
{
    struct retro_variable var;
    unsigned preferred = RETRO_HW_CONTEXT_NONE;

    if (!environ_cb)
        return false;
    gl_option = GLO_AUTO;
    var.key   = "tyrquake_gl_mode";
    var.value = NULL;
    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
    {
        if (!strcmp(var.value, "fixed"))
            gl_option = GLO_FIXED;
        else if (!strcmp(var.value, "arb2"))
            gl_option = GLO_ARB2;
        else if (!strcmp(var.value, "glsl"))
            gl_option = GLO_GLSL;
        else if (!strcmp(var.value, "core"))
            gl_option = GLO_CORE;
    }
    environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);

    /* A core profile context for 'core', and for Auto on a core
     * profile video driver; a compatibility one for the rest. */
    gl_core = false;
    if (   gl_option == GLO_CORE
        || (gl_option == GLO_AUTO && preferred == RETRO_HW_CONTEXT_OPENGL_CORE))
    {
        if (gl_request(RETRO_HW_CONTEXT_OPENGL_CORE, 3, 3))
        {
            gl_core = true;
            return true;
        }
    }
    return gl_request(RETRO_HW_CONTEXT_OPENGL, 0, 0);
}

static void hwgl_shutdown(void)
{
    if (gl_generation)
    {
        gl_resources_destroy();
        gl_generation = 0;
    }
}

const hw_device_t hw_device_opengl = {
    "opengl", RHI_BACKEND_GL, 1,
    hwgl_init, hwgl_shutdown, hwgl_generation,
    hwgl_tex_create, hwgl_tex_upload, hwgl_tex_destroy, NULL,
    hwgl_vb_create, hwgl_vb_destroy,
    hwgl_frame_begin, hwgl_frame_end,
    hwgl_vb_lend, hwgl_vb_done
};

#else /* !RHI_HAVE_OPENGL */

static qboolean hwgl_init(void) { return false; }

const hw_device_t hw_device_opengl = {
    "opengl", RHI_BACKEND_GL, 1,
    hwgl_init, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#endif
