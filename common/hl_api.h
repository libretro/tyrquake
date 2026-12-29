/*
Copyright (C) 1996-1997 Id Software, Inc.
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_api.h -- how a Half-Life game library and its engine talk
 *
 * The layouts are those of interface version 140, as FTEQW's
 * svhl_gcapi.h has them (GPL) and as the libraries expect them: the order,
 * the size and the type of what is here is not ours to change.
 */

#ifndef HL_API_H
#define HL_API_H

#include <stdio.h>

#include "mathlib.h"
#include <stdint.h>

#include "qtypes.h"

#define HL_API_VERSION 140

/* The library's memory is a block of ours (hl_x86.h).  What both read lies
 * in it, as the library has it: pointers in it are of 32 bits, and count
 * from where the block begins. */
typedef uint32_t hl_ref_t;

typedef struct hl_edict_s hl_edict_t;
typedef int hl_string_t;	/* from hl_globals_t.string_base on */

typedef struct {
    int allsolid, startsolid, inopen, inwater;
    float fraction;
    vec3_t endpos;
    float plane_dist;
    vec3_t plane_normal;
    hl_ref_t ent;
    int hitgroup;
} hl_trace_t;

/* An entity.  The library decides what is where: one for interface 140
 * (Half-Life from 1.1 on) has more in it than one for 138 (Opposing Force,
 * Blue Shift).  It is the same in three runs, each as one of these; between
 * them is what only one of the two has. */
typedef struct {
    float freetime;
    hl_ref_t data;		/* the game's own, by alloc_private */
    hl_string_t classname, globalname;
    vec3_t origin, oldorigin, velocity, basevelocity, clbasevelocity;
    vec3_t movedir, angles, avelocity, punchangle, v_angle;
} hl_ent1_t;

typedef struct {
    int fixangle;
    float idealpitch, pitch_speed, ideal_yaw, yaw_speed;
    int modelindex;
    hl_string_t model;
    hl_string_t viewmodel, weaponmodel;
    vec3_t absmin, absmax, mins, maxs, size;
    float ltime, nextthink;
    int movetype, solid;
    int skin, body, effects;
    float gravity, friction;
    int light_level;
    int sequence, gaitsequence;
    float frame, animtime, framerate;
    byte controller[4];
    byte blending[2];
    float scale;
    int rendermode;
    float renderamt;
    vec3_t rendercolor;
    int renderfx;
    float health, frags;
    int weapons;
    float takedamage;
    int deadflag;
    vec3_t view_ofs;
    int button, impulse;
    hl_ref_t chain, dmg_inflictor, enemy, aiment, owner, groundentity;
    int spawnflags, flags;
    int colormap, team;
    float max_health, teleport_time, armortype, armorvalue;
    int waterlevel, watertype;
    hl_string_t target, targetname, netname, message;
    float dmg_take, dmg_save, dmg, dmgtime;
    hl_string_t noise, noise1, noise2, noise3;
    float speed, air_finished, pain_finished, radsuit_finished;
    hl_ref_t edict;
} hl_ent2_t;

typedef struct {		/* (138 has none of it: the engine keeps it) */
    int playerclass;
    float maxspeed, fov;
    int weaponanim, pushmsec, in_duck, step_time, swim_time, duck_time;
    int step_left;
    float fall_velocity;
    int gamestate, oldbuttons, groupinfo;
    int iuser[4];
    float fuser[4];
    vec3_t vuser[4];
    hl_ref_t euser[4];
} hl_ent3_t;

struct hl_edict_s {
    qboolean isfree;
    int serial;
    hl_ref_t area[2];		/* (the engine's, and it has them elsewhere) */
    int headnode;
    int num_leafs;
    short leafnums[24];
    /* ... */
};

typedef struct {
    int version;
    int stride;			/* from one entity to the next */
    int first, second, third;	/* where the runs are, third 0: not there */
    int leafs;
} hl_layout_t;

typedef struct {
    float time, frametime, force_retouch;
    hl_string_t mapname, startspot;
    float deathmatch, coop, teamplay, serverflags, found_secrets;
    vec3_t v_forward, v_up, v_right;
    float trace_allsolid, trace_startsolid, trace_fraction;
    vec3_t trace_endpos, trace_plane_normal;
    float trace_plane_dist;
    hl_ref_t trace_ent;
    float trace_inopen, trace_inwater;
    int trace_hitgroup, trace_flags;
    int msg_entity;
    int cd_track, maxclients, maxentities;
    hl_ref_t string_base;
    hl_ref_t savedata;
    vec3_t landmark_offset;
} hl_globals_t;

typedef struct hl_cvar_s {
    hl_ref_t name;
    hl_ref_t string;
    int flags;
    float value;
    hl_ref_t next;
} hl_cvar_t;

typedef struct {
    hl_ref_t classname, key, value;
    int handled;
} hl_keyvalue_t;

/* what a saved game or a change of level goes through */
#define HL_CONNECTIONS 16
typedef struct {
    char mapname[32], landmark[32];
    hl_ref_t ent;
    vec3_t origin;
} hl_connection_t;

typedef struct {
    int id;
    hl_ref_t ent;
    int location, size;
    int flags;
    hl_string_t classname;
} hl_entry_t;

#define HL_ENTRY_PLAYER   0x80000000u
#define HL_ENTRY_REMOVED  0x40000000
#define HL_ENTRY_MOVEABLE 0x20000000
#define HL_ENTRY_GLOBAL   0x10000000

typedef struct {
    hl_ref_t base, current;
    int size, buffer_size;
    int token_size, token_count;
    hl_ref_t tokens;
    int current_index, table_count, connection_count;
    hl_ref_t table;
    hl_connection_t levels[HL_CONNECTIONS];
    int use_landmark;
    char landmark[20];
    vec3_t landmark_offset;
    float time;
    char mapname[32];
} hl_savedata_t;

typedef struct {
    short lerp_msec;
    byte msec;
    vec3_t viewangles;
    float forwardmove, sidemove, upmove;
    byte lightlevel;
    unsigned short buttons;
    byte impulse, weaponselect;
    int impact_index;
    vec3_t impact_position;
} hl_usercmd_t;

/*
 * The player's movement, which the library does itself
 */
#define HL_PHYSENTS 600
#define HL_MOVEENTS 64

typedef struct {
    qboolean allsolid, startsolid, inopen, inwater;
    float fraction;
    vec3_t endpos;
    vec3_t plane_normal;
    float plane_dist;
    int ent;
    vec3_t deltavelocity;
    int hitgroup;
} hl_pmtrace_t;

typedef struct {
    char name[32];
    int player;
    vec3_t origin;
    hl_ref_t model, studiomodel;	/* the number of a model + 1 */
    vec3_t mins, maxs;
    int info;
    vec3_t angles;
    int solid, skin, rendermode;
    float frame;
    int sequence;
    byte controller[4];
    byte blending[2];
    int movetype, takedamage, blooddecal, team, classnumber;
    int iuser[4];
    float fuser[4];
    vec3_t vuser[4];
} hl_physent_t;

typedef struct {
    float gravity, stopspeed, maxspeed, spectatormaxspeed;
    float accelerate, airaccelerate, wateraccelerate;
    float friction, edgefriction, waterfriction, entgravity;
    float bounce, stepsize, maxvelocity, zmax, waveheight;
    qboolean footsteps;
    char skyname[32];
    float rollangle, rollspeed;
    float skycolor[3], skyvec[3];
    int more[16];		/* what other engines have added since */
} hl_movevars_t;

#define HL_PMFUNCS  23
#define HL_PMFUNCS2 7

typedef struct {
    int player_index;
    qboolean server, multiplayer;
    float time, frametime;
    vec3_t forward, right, up;
    vec3_t origin, angles, oldangles, velocity, movedir, basevelocity;
    vec3_t view_ofs;
    float duck_time;
    qboolean in_duck;
    int step_time, step_left;
    float fall_velocity;
    vec3_t punchangle;
    float swim_time, next_primary_attack;
    int effects, flags, usehull;
    float gravity, friction;
    int oldbuttons;
    float waterjumptime;
    qboolean dead;
    int deadflag, spectator, movetype;
    int onground, waterlevel, watertype, oldwaterlevel;
    char texture_name[256];
    char texture_type;
    float maxspeed, clientmaxspeed;
    int iuser[4];
    float fuser[4];
    vec3_t vuser[4];
    int numphysent;
    hl_physent_t physents[HL_PHYSENTS];
    int nummoveent;
    hl_physent_t moveents[HL_MOVEENTS];
    int numvisent;
    hl_physent_t visents[HL_PHYSENTS];
    hl_usercmd_t cmd;
    int numtouch;
    hl_pmtrace_t touchindex[HL_PHYSENTS];
    char physinfo[256];
    hl_ref_t movevars;
    vec3_t player_mins[4], player_maxs[4];

    hl_ref_t funcs[HL_PMFUNCS];	/* (see hl_pmfuncs_t) */
    qboolean runfuncs;
    hl_ref_t morefuncs[HL_PMFUNCS2];
} hl_playermove_t;

/*
 * What the library calls, as functions of ours: hl_guest.c stands between,
 * and the pointers they are given lead into its memory.
 */
#ifdef HL_API_FUNCS
typedef struct {
    const char *(*info_value)(const char *s, const char *key);
    void (*particle)(float *org, int color, float life, int zpos, int zvel);
    int (*test_position)(float *pos, hl_pmtrace_t *trace);
    void (*con_nprintf)(int idx, char *fmt, ...);
    void (*con_dprintf)(const char *fmt, ...);
    void (*con_printf)(const char *fmt, ...);
    double (*float_time)(void);
    void (*stuck_touch)(int hitent, hl_pmtrace_t *trace);
    int (*point_contents)(float *p, int *truecontents);
    int (*true_point_contents)(float *p);
    int (*hull_point_contents)(hull_t *hull, int num, float *p);
    hl_pmtrace_t (*player_trace)(float *start, float *end,
					       int flags, int ignore);
    hl_pmtrace_t *(*trace_line)(float *start, float *end, int flags,
				int usehull, int ignore);
    int (*random_long)(int low, int high);
    float (*random_float)(float low, float high);
    int (*model_type)(int mod);
    void (*model_bounds)(int mod, float *mins, float *maxs);
    void *(*hull_for_bsp)(hl_physent_t *pe, float *offset);
    float (*trace_model)(hl_physent_t *pe, float *start, float *end, int *trace);
    int (*file_size)(const char *name);
    byte *(*load_file)(const char *path, int usehunk, int *length);
    void (*free_file)(void *buffer);
    char *(*mem_fgets)(byte *file, int size, int *pos, char *buf, int bufsize);
    void (*play_sound)(int channel, const char *sample, float volume,
		       float attenuation, int flags, int pitch);
    const char *(*trace_texture)(int ground, float *start, float *end);
    void (*playback_event)(int flags, int client, unsigned short event,
			   float delay, float *origin, float *angles,
			   float f1, float f2, int i1, int i2, int b1, int b2);
    hl_pmtrace_t (*player_trace_ex)(float *start, float *end,
				  int flags, hl_ref_t ignore);
    int (*test_position_ex)(float *pos, hl_pmtrace_t *trace,
			    hl_ref_t ignore);
    hl_pmtrace_t *(*trace_line_ex)(float *start, float *end, int flags,
				   int usehull, hl_ref_t ignore);
    void *(*trace_surface)(int ground, float *start, float *end);
} hl_pmfuncs_t;
#endif

typedef struct {
    int (*precache_model)(const char *name);
    int (*precache_sound)(const char *name);
    void (*set_model)(hl_edict_t *e, const char *name);
    int (*model_index)(const char *name);
    int (*model_frames)(int index);
    void (*set_size)(hl_edict_t *e, const float *mins, const float *maxs);
    void (*change_level)(const char *map, const char *spot);
    void (*get_spawn_parms)(hl_edict_t *e);
    void (*save_spawn_parms)(hl_edict_t *e);
    float (*vec_to_yaw)(const float *v);
    void (*vec_to_angles)(const float *v, float *angles);
    void (*move_to_origin)(hl_edict_t *e, const float *goal, float dist, int mode);
    void (*change_yaw)(hl_edict_t *e);
    void (*change_pitch)(hl_edict_t *e);
    hl_edict_t *(*find_by_string)(hl_edict_t *after, const char *field,
				  const char *value);
    int (*entity_illum)(hl_edict_t *e);
    hl_edict_t *(*find_in_sphere)(hl_edict_t *after, const float *org, float rad);
    hl_edict_t *(*find_client_in_pvs)(hl_edict_t *e);
    hl_edict_t *(*entities_in_pvs)(hl_edict_t *player);
    void (*make_vectors)(const float *angles);
    void (*angle_vectors)(const float *angles, float *f, float *r, float *u);
    hl_edict_t *(*create_entity)(void);
    void (*remove_entity)(hl_edict_t *e);
    hl_edict_t *(*create_named_entity)(int classname);
    void (*make_static)(hl_edict_t *e);
    int (*is_on_floor)(hl_edict_t *e);
    int (*drop_to_floor)(hl_edict_t *e);
    int (*walk_move)(hl_edict_t *e, float yaw, float dist, int mode);
    void (*set_origin)(hl_edict_t *e, const float *org);
    void (*emit_sound)(hl_edict_t *e, int channel, const char *sample,
		       float volume, float attenuation, int flags, int pitch);
    void (*emit_ambient)(hl_edict_t *e, const float *pos, const char *sample,
			 float volume, float attenuation, int flags, int pitch);
    void (*trace_line)(const float *v1, const float *v2, int nomonsters,
		       hl_edict_t *skip, hl_trace_t *tr);
    void (*trace_toss)(hl_edict_t *e, hl_edict_t *skip, hl_trace_t *tr);
    int (*trace_monster_hull)(hl_edict_t *e, const float *v1, const float *v2,
			      int nomonsters, hl_edict_t *skip, hl_trace_t *tr);
    void (*trace_hull)(const float *v1, const float *v2, int nomonsters,
		       int hull, hl_edict_t *skip, hl_trace_t *tr);
    void (*trace_model)(const float *v1, const float *v2, int hull,
			hl_edict_t *e, hl_trace_t *tr);
    const char *(*trace_texture)(hl_edict_t *e, const float *v1, const float *v2);
    void (*trace_sphere)(const float *v1, const float *v2, int nomonsters,
			 float radius, hl_edict_t *skip, hl_trace_t *tr);
    void (*aim_vector)(hl_edict_t *e, float speed, float *out);
    void (*server_command)(const char *cmd);
    void (*server_execute)(void);
    void (*client_command)(hl_edict_t *e, const char *fmt, ...);
    void (*particle_effect)(const float *org, const float *dir, float color,
			    float count);
    void (*light_style)(int style, const char *val);
    int (*decal_index)(const char *name);
    int (*point_contents)(const float *p);
    void (*message_begin)(int dest, int type, const float *org, hl_edict_t *e);
    void (*message_end)(void);
    void (*write_byte)(int v);
    void (*write_char)(int v);
    void (*write_short)(int v);
    void (*write_long)(int v);
    void (*write_angle)(float v);
    void (*write_coord)(float v);
    void (*write_string)(const char *s);
    void (*write_entity)(int v);
    void (*cvar_register)(hl_cvar_t *cvar);
    float (*cvar_get_float)(const char *name);
    const char *(*cvar_get_string)(const char *name);
    void (*cvar_set_float)(const char *name, float v);
    void (*cvar_set_string)(const char *name, const char *v);
    void (*alert_message)(int type, const char *fmt, ...);
    void (*engine_fprintf)(hl_ref_t f, const char *fmt, ...);
    void *(*alloc_private)(hl_edict_t *e, int size);
    void *(*private_data)(hl_edict_t *e);
    void (*free_private)(hl_edict_t *e);
    const char *(*string_from_index)(int s);
    int (*alloc_string)(const char *s);
    void *(*vars_of_ent)(hl_edict_t *e);
    hl_edict_t *(*ent_of_offset)(int ofs);
    int (*offset_of_ent)(const hl_edict_t *e);
    int (*index_of_edict)(const hl_edict_t *e);
    hl_edict_t *(*ent_of_index)(int i);
    hl_edict_t *(*ent_by_vars)(void *v);
    void *(*model_ptr)(hl_edict_t *e);
    int (*reg_user_msg)(const char *name, int size);
    void (*animation_automove)(const hl_edict_t *e, float time);
    void (*bone_position)(const hl_edict_t *e, int bone, float *org, float *angles);
    hl_ref_t (*function_from_name)(const char *name);
    const char *(*name_for_function)(hl_ref_t f);
    void (*client_printf)(hl_edict_t *e, int type, const char *msg);
    void (*server_print)(const char *msg);
    const char *(*cmd_args)(void);
    const char *(*cmd_argv)(int i);
    int (*cmd_argc)(void);
    void (*attachment)(const hl_edict_t *e, int i, float *org, float *angles);
    void (*crc_init)(unsigned *crc);
    void (*crc_buffer)(unsigned *crc, void *p, int len);
    void (*crc_byte)(unsigned *crc, unsigned char ch);
    unsigned (*crc_final)(unsigned crc);
    int (*random_long)(int low, int high);
    float (*random_float)(float low, float high);
    void (*set_view)(const hl_edict_t *client, const hl_edict_t *view);
    float (*game_time)(void);
    void (*crosshair_angle)(const hl_edict_t *client, float pitch, float yaw);
    byte *(*load_file)(const char *name, int *length);
    void (*free_file)(void *buffer);
    void (*end_section)(const char *name);
    int (*compare_file_time)(char *a, char *b, int *cmp);
    void (*game_dir)(char *out);
    void (*cvar_register_engine)(hl_cvar_t *cvar);
    void (*fade_client_volume)(const hl_edict_t *e, int percent, int out,
			       int hold, int in);
    void (*client_maxspeed)(const hl_edict_t *e, float speed);
    hl_edict_t *(*create_fake_client)(const char *name);
    void (*run_player_move)(hl_edict_t *e, const float *angles, float forward,
			    float side, float up, unsigned short buttons,
			    byte impulse, byte msec);
    int (*number_of_entities)(void);
    char *(*info_buffer)(hl_edict_t *e);
    char *(*info_value)(char *info, const char *key);
    void (*set_key_value)(char *info, const char *key, const char *value);
    void (*set_client_key_value)(int client, char *info, const char *key,
				 const char *value);
    int (*is_map_valid)(const char *name);
    void (*static_decal)(const float *org, int decal, int ent, int model);
    int (*precache_generic)(const char *name);
    int (*player_userid)(hl_edict_t *e);
    void (*build_sound_msg)(hl_edict_t *e, int channel, const char *sample,
			    float volume, float attenuation, int flags, int pitch,
			    int dest, int type, const float *org, hl_edict_t *to);
    int (*is_dedicated)(void);
    hl_cvar_t *(*cvar_pointer)(const char *name);
    unsigned (*player_wonid)(hl_edict_t *e);
    void (*info_remove)(char *s, const char *key);
    const char *(*physics_key)(const hl_edict_t *client, const char *key);
    void (*set_physics_key)(const hl_edict_t *client, const char *key,
			    const char *value);
    const char *(*physics_info)(const hl_edict_t *client);
    unsigned short (*precache_event)(int type, const char *name);
    void (*playback_event)(int flags, const hl_edict_t *invoker,
			   unsigned short event, float delay, const float *org,
			   const float *angles, float f1, float f2, int i1,
			   int i2, int b1, int b2);
    byte *(*set_fat_pvs)(const float *org);
    byte *(*set_fat_pas)(const float *org);
    int (*check_visibility)(const hl_edict_t *e, byte *set);
    void (*delta_set)(void *fields, const char *name);
    void (*delta_unset)(void *fields, const char *name);
    void (*delta_encoder)(const char *name, hl_ref_t encode);
    int (*current_player)(void);
    int (*can_skip_player)(const hl_edict_t *e);
    int (*delta_find)(void *fields, const char *name);
    void (*delta_set_index)(void *fields, int i);
    void (*delta_unset_index)(void *fields, int i);
    void (*group_mask)(int mask, int op);
    int (*instanced_baseline)(int classname, void *baseline);
    void (*cvar_direct_set)(hl_cvar_t *cvar, const char *value);
    void (*force_unmodified)(int type, const float *mins, const float *maxs,
			     const char *name);
    void (*player_stats)(const hl_edict_t *e, int *ping, int *loss);
    void (*add_server_command)(const char *name, hl_ref_t f);
    qboolean (*voice_get)(int receiver, int sender);
    qboolean (*voice_set)(int receiver, int sender, qboolean listen);
    const char *(*player_authid)(hl_edict_t *e);
    void *(*sequence_get)(const char *file, const char *entry);
    void *(*sequence_sentence)(const char *group, int method, int *picked);
    int (*file_size)(const char *name);
    unsigned (*wave_length)(const char *name);
    int (*is_career)(void);
    int (*localized_length)(const char *label);
    void (*tutor_shown)(int id);
    int (*tutor_times)(int id);
    void (*tutor_process)(int *buffer, int length);
    void (*tutor_construct)(int *buffer, int length);
    void (*tutor_reset)(void);
    void (*query_cvar)(const hl_edict_t *e, const char *name);
    void (*query_cvar2)(const hl_edict_t *e, const char *name, int id);
    int (*check_parm)(char *parm, hl_ref_t *next);
    hl_edict_t *(*ent_of_index_all)(int i);
} hl_engine_t;

/*
 * What it answers to
 */
typedef struct {
    void (*init)(void);
    int (*spawn)(hl_edict_t *e);
    void (*think)(hl_edict_t *e);
    void (*use)(hl_edict_t *used, hl_edict_t *other);
    void (*touch)(hl_edict_t *touched, hl_edict_t *other);
    void (*blocked)(hl_edict_t *blocked, hl_edict_t *other);
    void (*key_value)(hl_edict_t *e, hl_keyvalue_t *kv);
    void (*save)(hl_edict_t *e, hl_savedata_t *sd);
    int (*restore)(hl_edict_t *e, hl_savedata_t *sd, int global);
    void (*set_abs_box)(hl_edict_t *e);
    void (*save_fields)(hl_savedata_t *sd, const char *name, void *base,
			void *fields, int count);
    void (*read_fields)(hl_savedata_t *sd, const char *name, void *base,
			void *fields, int count);
    void (*save_global)(hl_savedata_t *sd);
    void (*restore_global)(hl_savedata_t *sd);
    void (*reset_global)(void);
    qboolean (*client_connect)(hl_edict_t *e, const char *name,
			       const char *address, char reason[128]);
    void (*client_disconnect)(hl_edict_t *e);
    void (*client_kill)(hl_edict_t *e);
    void (*client_put_in_server)(hl_edict_t *e);
    void (*client_command)(hl_edict_t *e);
    void (*client_info_changed)(hl_edict_t *e, char *info);
    void (*activate)(hl_edict_t *edicts, int count, int maxclients);
    void (*deactivate)(void);
    void (*player_prethink)(hl_edict_t *e);
    void (*player_postthink)(hl_edict_t *e);
    void (*start_frame)(void);
    void (*parms_new_level)(void);
    void (*parms_change_level)(void);
    const char *(*description)(void);
    void (*customization)(hl_edict_t *e, void *custom);
    void (*spectator_connect)(hl_edict_t *e);
    void (*spectator_disconnect)(hl_edict_t *e);
    void (*spectator_think)(hl_edict_t *e);
    void (*sys_error)(const char *msg);
    void (*pm_move)(hl_playermove_t *pm, qboolean server);
    void (*pm_init)(hl_playermove_t *pm);
    char (*pm_texture_type)(const char *name);
    void (*setup_visibility)(hl_edict_t *view, hl_edict_t *client, byte **pvs,
			     byte **pas);
    void (*update_client_data)(const hl_edict_t *e, int weapons, void *cd);
    int (*add_to_pack)(void *state, int num, hl_edict_t *e, hl_edict_t *host,
		       int hostflags, int player, byte *set);
    void (*create_baseline)(int player, int index, void *baseline,
			    hl_edict_t *e, int playermodel, vec3_t mins,
			    vec3_t maxs);
    void (*register_encoders)(void);
    int (*weapon_data)(hl_edict_t *e, void *info);
    void (*cmd_start)(const hl_edict_t *e, const hl_usercmd_t *cmd, unsigned seed);
    void (*cmd_end)(const hl_edict_t *e);
    int (*connectionless)(const void *from, const char *args, char *out, int *size);
    int (*hull_bounds)(int hull, float *mins, float *maxs);
    void (*instanced_baselines)(void);
    int (*inconsistent_file)(const hl_edict_t *e, const char *name, char *msg);
    int (*allow_lag)(void);
} hl_gamefuncs_t;

typedef struct {
    void (*free_private)(hl_edict_t *e);
    void (*shutdown)(void);
    int (*should_collide)(hl_edict_t *touched, hl_edict_t *other);
    void (*cvar_value)(const hl_edict_t *e, const char *value);
    void (*cvar_value2)(const hl_edict_t *e, int id, const char *name,
			const char *value);
} hl_newfuncs_t;

/*
 * The numbers they agree on
 */
/* What a sound is asked to do */
#define HL_SND_STOP          0x20
#define HL_SND_VOLUME        0x40	/* the one there is, louder */
#define HL_SND_PITCH         0x80	/* or faster */
#define HL_SND_CHANGE        (HL_SND_VOLUME | HL_SND_PITCH)

#define HL_FL_FLY            0x1
#define HL_FL_SWIM           0x2
#define HL_FL_CONVEYOR       0x4
#define HL_FL_CLIENT         0x8
#define HL_FL_INWATER        0x10
#define HL_FL_MONSTER        0x20
#define HL_FL_GODMODE        0x40
#define HL_FL_NOTARGET       0x80
#define HL_FL_ONGROUND       0x200
#define HL_FL_PARTIALGROUND  0x400
#define HL_FL_WATERJUMP      0x800
#define HL_FL_FROZEN         0x1000
#define HL_FL_DUCKING        0x4000
#define HL_FL_FLOAT          0x8000
#define HL_FL_IMMUNE_WATER   0x20000
#define HL_FL_ALWAYSTHINK    0x200000
#define HL_FL_BASEVELOCITY   0x400000
#define HL_FL_MONSTERCLIP    0x800000
#define HL_FL_ONTRAIN        0x1000000
#define HL_FL_WORLDBRUSH     0x2000000
#define HL_FL_CUSTOMENTITY   0x20000000
#define HL_FL_KILLME         0x40000000
#define HL_FL_DORMANT        0x80000000u

/* (up to FLYMISSILE, 9, and BOUNCE, 10, they are Quake's) */
#define HL_MOVE_BOUNCEMISSILE 11
#define HL_MOVE_FOLLOW        12
#define HL_MOVE_PUSHSTEP      13

#define HL_CONTENTS_LADDER   (-16)

#define HL_EF_NOINTERP       32	/* it has been put there */
#define HL_EF_LIGHT          64	/* a bright rocket */
#define HL_EF_NODRAW         128

#define HL_IN_ATTACK         0x1
#define HL_IN_JUMP           0x2
#define HL_IN_DUCK           0x4
#define HL_IN_FORWARD        0x8
#define HL_IN_BACK           0x10
#define HL_IN_USE            0x20
#define HL_IN_LEFT           0x80
#define HL_IN_RIGHT          0x100
#define HL_IN_MOVELEFT       0x200
#define HL_IN_MOVERIGHT      0x400
#define HL_IN_ATTACK2        0x800
#define HL_IN_RUN            0x1000
#define HL_IN_RELOAD         0x2000

enum { HL_RENDER_NORMAL = 0, HL_RENDER_COLOR, HL_RENDER_TEXTURE, HL_RENDER_GLOW,
       HL_RENDER_ALPHA, HL_RENDER_ADD };

#endif /* HL_API_H */
