/*
 * What the entity front end hands a hardware rasteriser: models, sprites
 * and particles as they stand in the world, in world space.  The device
 * projects, clips and culls them with the matrix the level is drawn with.
 */
#ifndef HW_ENTITY_H
#define HW_ENTITY_H

#include "model.h"
#include "qtypes.h"

typedef struct hw_alias_s {
    model_t            *model;
    aliashdr_t         *hdr;
    const trivertx_t   *pose[2];	/* drawn between these two, */
    float               blend;		/* 0 the first, 1 the second */
    const float        *forward, *right, *up, *origin;
    const float        *plightvec;	/* light, as R_AliasSetupLighting has */
    int                 ambient;	/* it: the direction in the model's */
    float               shade;		/* space and colormap rows in 8.8 */
    float               tint[3];	/* the light's colour, about 1 */
    qboolean            phong;		/* lit at every pixel, where the */
    const float        *phalfvec;	/* device can; NULL: no highlight */
    const byte         *skin, *colormap;
    int                 motion_id;	/* entity_t's */
    qboolean            viewmodel;
    const float        *scale, *scale_origin;	/* of the model as it stands */
    int                 mode;		/* how it is drawn (render.h) */
    qboolean            stone;		/* the skin is another's, of this size */
    int                 stonewidth;
    qboolean            shadow;		/* and one flattened onto floor_z, */
    float               floor_z;	/* along shadow_dir */
    const float        *shadow_dir;
} hw_alias_t;

/* Nothing is seen that is nearer to the eye */
#define HW_NEAR 1.0f

void hw_render_alias(const hw_alias_t *a);
/* four corners in order: x, y, z, s, t (in texels) */
struct studiomesh_s;
struct entity_s;
/* a mesh of a Half-Life model, in the world */
void hw_render_studio(const struct studiomesh_s *mesh, const struct entity_s *e);
void hw_render_sprite(const float (*corner)[5], mspriteframe_t *frame);

#endif /* HW_ENTITY_H */
