/*
===========================================================================
JKEnhanced saber rules: who may threaten one target (stage 6 of the duel re-concept).

Saber fighters: one lead (AI_JediBrain's press lead). A second blade may cut in when it has a
reason the player can see: it has flanked them, they are open, or (skill 1-2) they are busy
with the lead. Never more than two blades at once. The rest wait and circle.
Gunners: hold fire while blades are crossing on their target; fire in the gaps.
Per target, not saved: after a load it rebuilds on the next think.
===========================================================================
*/
#pragma once

// may this saber fighter cut in as the second blade on its enemy, beside lead? *why is for the log
qboolean	AI_EngageSecondMay( gentity_t *npc, gentity_t *lead, const char **why );
// which way a waiting saber fighter circles to flank its enemy away from lead:
// -1 strafe left, 1 strafe right, 0 already flanked (or no lead)
int			AI_EngageFlankDir( gentity_t *npc, const gentity_t *lead );
// a saber fighter is in a blade exchange with target right now (gunners hold fire)
qboolean	AI_EngageBladesCrossing( gentity_t *target );
// the gunner's fire check (saber rules): clears *shoot while blades cross on its enemy, and logs changes
void		AI_EngageGunnerFire( gentity_t *npc, qboolean *shoot );

// stage 7: a gunner with a lit saber in reach
enum
{
	GR_NONE = 0,	//not in reach (or this one doesn't play): the brain decides as usual
	GR_BACK,		//steady: backing away while firing
	GR_STAND,		//cornered, waiting for the next rifle butt: firing from here
	GR_WINDUP,		//winding up the rifle butt: still turning with you
	GR_BUTT,		//swinging it: its direction is set
	GR_RUN,			//turned and running (the brain's retreat carries it)
};
// decide which, before the brain thinks. Uses the NPC globals; npc must be NPC
int			AI_EngageGunnerReach( gentity_t *npc, qboolean enemyLOS, qboolean enemyCS, float enemyDistSq );
// is this gunner mid rifle butt
qboolean	AI_EngageButting( const gentity_t *npc );
// the movement for GR_BACK / GR_STAND / the rifle butt, at the spot where the goal movement would go
void		AI_EngageGunnerStep( gentity_t *npc, int reach );
