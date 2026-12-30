#ifndef FORGET_H
#define FORGET_H

/* What a game leaves in the variables of the core, for the next one.
 *
 * A core that is linked into its frontend, or that the frontend keeps
 * loaded, plays one game after another without its variables ever being as
 * they were compiled again.  Host_Shutdown has each of these put the
 * file's own back; the heap is freed behind them, so a pointer into it
 * goes as well.  A new variable that is read before the next game has set
 * it is cleared here too: tools/ci_render.sh plays every game behind every
 * other and compares it with the game alone. */

#include <string.h>

#define FORGET(x) memset(&(x), 0, sizeof(x))

void BGM_Forget(void);
void CL_Forget(void);
void CL_InputForget(void);
void CL_ParseForget(void);
void CL_TEntForget(void);
void COM_Forget(void);
void Chase_Forget(void);
void Cmd_Forget(void);
void Con_Forget(void);
void Draw_Forget(void);
void HL_PaletteForget(void);
void HL_TexturesForget(void);
void HL_ClientForget(void);
void HL_DecalForget(void);
void HL_PiecesForget(void);
void HL_GameForget(void);
void HL_NetGameForget(void);
void HL_HudForget(void);
void HL_SaveForget(void);
void HL_WorldForget(void);
void Standin_Forget(void);
void H2_ClientForget(void);
void H2_BuiltinForget(void);
void H2_EffectForget(void);
void H2_HudForget(void);
void H2_MainForget(void);
void H2_PartForget(void);
void H2_ProgsForget(void);
void H2_ServerForget(void);
void Host_CommandsForget(void);
void Key_Forget(void);
void M_Forget(void);
void Mod_Forget(void);
void NET_Forget(void);
void PR_Forget(void);
void PR_EdictForget(void);
void R_Forget(void);
void R_AliasForget(void);
void R_DrawForget(void);
void R_EfragForget(void);
void R_MiscForget(void);
void R_PartForget(void);
void R_SkyForget(void);
void S_Forget(void);
void Room_Forget(void);
void SCR_Forget(void);
void SV_Forget(void);
void SV_UserForget(void);
void Sbar_Forget(void);
void State_Forget(void);
void V_Forget(void);
void Z_Forget(void);

#endif
