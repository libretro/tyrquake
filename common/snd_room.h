/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* snd_room.h -- how a place of Half-Life's sounds: what comes back from its
 * walls, added to the voices and not to the music.  Like the limiter it goes
 * with what is put out: a loaded state has the room and not what rings in it. */

#ifndef SND_ROOM_H
#define SND_ROOM_H

#define ROOMS 29
#define ROOM_WATER 14		/* what it is under water, wherever that is */

#ifdef HAVE_HALFLIFE
extern int room_type;		/* 0: none, and nothing is done */
/* Memory for it at snd_speed, once */
void Room_Init(void);
void Room_Set(int type);
/* Of the frames that the voices were just mixed into, which are no louder
 * than @bound (0: silence).  Returns the most that it added to one. */
float Room_Mix(int *l, int *r, int frames, float bound);
#endif

#endif /* SND_ROOM_H */
