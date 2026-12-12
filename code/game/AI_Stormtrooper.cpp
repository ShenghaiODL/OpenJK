/*
===========================================================================
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
Copyright (C) 2013 - 2015, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

#include "b_local.h"
#include "g_nav.h"
#include "anims.h"
#include "g_navigator.h"
#include "../cgame/cg_local.h"
#include "g_functions.h"

extern void CG_DrawAlert( vec3_t origin, float rating );
extern void G_AddVoiceEvent( gentity_t *self, int event, int speakDebounceTime );
#include "AI_Brain.h"
#include "AI_Engage.h"
extern void ST_ClassFireModule( qboolean enemyLOS, qboolean enemyInFOV, qboolean *enemyCS, qboolean *shoot, float enemyDistSq );
extern qboolean ST_ClassFaceEnemy( qboolean enemyLOS, qboolean shoot, float enemyDistSq );
extern void ST_ClassAfterShot( void );
extern qboolean ST_IsMeleeWeapon( int weapon );
extern int PM_AnimLength( int index, animNumber_t anim );
extern void NPC_TempLookTarget( gentity_t *self, int lookEntNum, int minLookTime, int maxLookTime );
extern qboolean G_ExpandPointToBBox( vec3_t point, const vec3_t mins, const vec3_t maxs, int ignore, int clipmask );
extern void ChangeWeapon( gentity_t *ent, int newWeapon );
extern void NPC_CheckGetNewWeapon( void );
extern qboolean Q3_TaskIDPending( gentity_t *ent, taskID_t taskType );
extern int GetTime ( int lastTime );
extern void NPC_AimAdjust( int change );
extern qboolean FlyingCreature( gentity_t *ent );
extern void NPC_EvasionSaber( void );
extern qboolean RT_Flying( gentity_t *self );


#define	MAX_VIEW_DIST		1024
#define MAX_VIEW_SPEED		250
#define	MAX_LIGHT_INTENSITY 255
#define	MIN_LIGHT_THRESHOLD	0.1
#define	ST_MIN_LIGHT_THRESHOLD 30
#define	ST_MAX_LIGHT_THRESHOLD 180
#define	DISTANCE_THRESHOLD	0.075f
#define	MIN_TURN_AROUND_DIST_SQ	(10000)	//(100 squared) don't stop running backwards if your goal is less than 100 away
#define SABER_AVOID_DIST	128.0f//256.0f
#define SABER_AVOID_DIST_SQ (SABER_AVOID_DIST*SABER_AVOID_DIST)


qboolean NPC_CheckPlayerTeamStealth( void );

static qboolean enemyLOS;
static qboolean enemyCS;
static qboolean enemyInFOV;
static qboolean hitAlly;
static qboolean faceEnemy;
static qboolean doMove;
static qboolean shoot;
static float	enemyDist;
static int		dbgShotHit = -1;//g_debugNPCFire: NPC_ShotEntity result this think, -1 if not checked
extern cvar_t	*g_debugNPCFire;
static vec3_t	impactPos;

int groupSpeechDebounceTime[TEAM_NUM_TEAMS];//used to stop several group AI from speaking all at once

void NPC_Saboteur_Precache( void )
{
	G_SoundIndex( "sound/chars/shadowtrooper/cloak.wav" );
	G_SoundIndex( "sound/chars/shadowtrooper/decloak.wav" );
}

/*
G_CloakTransitionMs (JKEnhanced): how long PW_UNCLOAKING lasts. Saboteurs under g_saboteurCloakV2 snap in/out in
0.75 s; everything else keeps the stock 2 s. cg_players.cpp reads it too (same DLL) to time the fade.
*/
extern cvar_t *g_saboteurCloakV2;
int G_CloakTransitionMs( const gentity_t *ent )
{
	if ( ent && ent->client && ent->client->NPC_class == CLASS_SABOTEUR && g_saboteurCloakV2 && g_saboteurCloakV2->integer )
	{
		return 750;
	}
	return 2000;
}

void Saboteur_Decloak( gentity_t *self, int uncloakTime )
{
	if ( self && self->client )
	{
		if ( self->client->ps.powerups[PW_CLOAKED] && TIMER_Done(self, "decloakwait"))
		{//Uncloak
			self->client->ps.powerups[PW_CLOAKED] = 0;
			self->client->ps.powerups[PW_UNCLOAKING] = level.time + G_CloakTransitionMs( self );
			//FIXME: temp sound
			G_SoundOnEnt( self, CHAN_ITEM, "sound/chars/shadowtrooper/decloak.wav" );
			TIMER_Set( self, "nocloak", uncloakTime );

			// Can't Recloak
			//self->NPC->aiFlags	&= ~NPCAI_SHIELDS;
		}
	}
}

void Saboteur_Cloak( gentity_t *self )
{
	if ( self && self->client && self->NPC )
	{//FIXME: need to have this timer set once first?
		if ( TIMER_Done( self, "nocloak" ) )
		{//not sitting around waiting to cloak again
			if ( !(self->NPC->aiFlags&NPCAI_SHIELDS) )
			{//not allowed to cloak, actually
				Saboteur_Decloak( self );
			}
			else if ( !self->client->ps.powerups[PW_CLOAKED] )
			{//cloak
				self->client->ps.powerups[PW_CLOAKED] = Q3_INFINITE;
				self->client->ps.powerups[PW_UNCLOAKING] = level.time + G_CloakTransitionMs( self );
				//FIXME: debounce attacks?
				//FIXME: temp sound
				G_SoundOnEnt( self, CHAN_ITEM, "sound/chars/shadowtrooper/cloak.wav" );
			}
		}
	}
}

/*
Saboteur hit-and-fade (JKEnhanced, g_saboteurCloakV2; 2 = debug lines)

FADE: cloaked, holding fire, slipping to a flanking combat point (3-5 s).
STRIKE: the first shot comes from cloak (a brief shimmer, cgame "cloakReveal"), then the cloak drops
for the rest of the burst (2.5-4 s, or until hurt for 15% of max health), then back to FADE.
RETREAT: under 35% health or nerve below 30, cloak and break contact (flee) for 7 s, once per 25 s.
Phases live in TIMERs ("sabFade", "sabStrike", "sabRetreat"), so they save; s_sabStrikeHealth doesn't
(a stale value only ends one strike early).
*/
extern cvar_t	*g_saboteurCloakV2;
static int		s_sabStrikeHealth[MAX_GENTITIES];

static void Saboteur_Debug( const char *msg )
{
	if ( g_saboteurCloakV2->integer > 1 )
	{
		gi.Printf( "SABOTEUR %s#%d: %s\n", NPC->NPC_type ? NPC->NPC_type : "?", NPC->s.number, msg );
	}
}

static void Saboteur_StartFade( void )
{
	TIMER_Remove( NPC, "sabStrike" );
	TIMER_Remove( NPC, "sabDropCloak" );
	TIMER_Set( NPC, "sabFade", Q_irand( 3000, 5000 ) );
	TIMER_Remove( NPC, "nocloak" );
	Saboteur_Cloak( NPC );
	TIMER_Set( NPC, "cloakReposition", 0 );
	Saboteur_Debug( "FADE - cloaked, relocating" );
}

static void Saboteur_StartStrike( void )
{
	TIMER_Remove( NPC, "sabFade" );
	TIMER_Remove( NPC, "sabDropCloak" );
	TIMER_Set( NPC, "sabStrike", Q_irand( 2500, 4000 ) );
	s_sabStrikeHealth[NPC->s.number] = NPC->health;
	Saboteur_Debug( "STRIKE - opening from cloak" );
}

static void Saboteur_Reposition( void )
{
	if ( !NPC->enemy || !TIMER_Done( NPC, "cloakReposition" ) )
	{
		return;
	}
	TIMER_Set( NPC, "cloakReposition", Q_irand( 2000, 4000 ) );
	int cpFlags = CP_FLANK | CP_APPROACH_ENEMY | CP_HAS_ROUTE | CP_AVOID_ENEMY;
	vec3_t dummy;
	const int cp = NPC_FindCombatPointRetry( NPC->currentOrigin, NPC->currentOrigin, dummy, &cpFlags, 128, NPCInfo->lastFailedCombatPoint );
	if ( cp != -1 )
	{
		NPC_SetCombatPoint( cp );
		NPC_SetMoveGoal( NPC, level.combatPoints[cp].origin, 8, qtrue, cp );
	}
	else
	{
		NPC_SetMoveGoal( NPC, NPCInfo->enemyLastSeenLocation, 64, qfalse, -1 );
	}
}

void Saboteur_StartEngage( gentity_t *self )
{//NPC_combat.cpp G_SetEnemy: open with a fade instead of the stock 12 s cloak
	gentity_t *saved = NPC;
	NPC = self;
	NPCInfo = self->NPC;
	Saboteur_StartFade();
	NPC = saved;
	NPCInfo = saved ? saved->NPC : NULL;
}

static void Saboteur_HitAndFade( qboolean *shoot )
{
	playerState_t	*ps = &NPC->client->ps;
	const qboolean	cloaked = (qboolean)( ps->powerups[PW_CLOAKED] != 0 );
	if ( !(NPCInfo->aiFlags&NPCAI_SHIELDS) )
	{//not allowed to cloak: a plain trooper
		return;
	}

	if ( NPC->enemy && TIMER_Done( NPC, "sabRetreatCD" )
		&& ( NPC->health < NPC->max_health * 0.35f || AI_NerveEffective( NPC ) < 30 ) )
	{
		TIMER_Set( NPC, "sabRetreatCD", 25000 );
		TIMER_Set( NPC, "sabRetreat", 7000 );
		TIMER_Remove( NPC, "sabStrike" );
		TIMER_Remove( NPC, "sabFade" );
		TIMER_Remove( NPC, "nocloak" );
		Saboteur_Cloak( NPC );
		if ( !NPC_StartFlee( NPC->enemy, NPC->enemy->currentOrigin, AEL_DANGER, 5000, 7000 ) )
		{//nowhere to flee to: at least get off the line of fire
			int cpFlags = CP_RETREAT | CP_AVOID_ENEMY | CP_HAS_ROUTE;
			vec3_t dummy;
			const int cp = NPC_FindCombatPointRetry( NPC->currentOrigin, NPC->currentOrigin, dummy, &cpFlags, 256, NPCInfo->lastFailedCombatPoint );
			if ( cp != -1 )
			{
				NPC_SetCombatPoint( cp );
				NPC_SetMoveGoal( NPC, level.combatPoints[cp].origin, 8, qtrue, cp );
			}
		}
		Saboteur_Debug( va( "RETREAT - health %d/%d, nerve %d", NPC->health, NPC->max_health, AI_NerveEffective( NPC ) ) );
	}
	if ( !TIMER_Done( NPC, "sabRetreat" ) )
	{
		*shoot = qfalse;
		if ( !cloaked )
		{
			Saboteur_Cloak( NPC );
		}
		return;
	}

	if ( !TIMER_Done( NPC, "sabStrike" ) )
	{
		if ( NPC->health < s_sabStrikeHealth[NPC->s.number] - NPC->max_health * 0.15f )
		{
			Saboteur_Debug( "hurt mid-strike" );
			Saboteur_StartFade();
			*shoot = qfalse;
			return;
		}
		if ( cloaked )
		{
			if ( *shoot && TIMER_Done( NPC, "attackDelay" ) && !TIMER_Exists( NPC, "sabDropCloak" ) )
			{//the opening shot: a shimmer gives them away, and the cloak drops just after
				TIMER_Set( NPC, "cloakReveal", 500 );
				TIMER_Set( NPC, "sabDropCloak", 300 );
			}
			else if ( TIMER_Exists( NPC, "sabDropCloak" ) && TIMER_Done( NPC, "sabDropCloak" ) )
			{
				TIMER_Remove( NPC, "sabDropCloak" );
				TIMER_Remove( NPC, "decloakwait" );
				Saboteur_Decloak( NPC, 1500 );
				Saboteur_Debug( "decloaked for the burst" );
			}
		}
		return;
	}

	if ( !TIMER_Done( NPC, "sabFade" ) )
	{
		*shoot = qfalse;
		if ( !cloaked )
		{
			TIMER_Remove( NPC, "nocloak" );
			Saboteur_Cloak( NPC );
		}
		Saboteur_Reposition();
		return;
	}

	//the phase ran out: a fade ends in a strike, a strike in a fade
	if ( cloaked && !TIMER_Exists( NPC, "sabStrike" ) )
	{
		Saboteur_StartStrike();
	}
	else if ( cloaked )
	{//a strike that never got its shot off (no line or clear shot the whole time): fade and move,
	 //don't start another strike from the same spot (they used to stand there cloaked forever)
		Saboteur_Debug( "strike timed out with no shot - repositioning" );
		Saboteur_StartFade();
		*shoot = qfalse;
	}
	else
	{
		Saboteur_StartFade();
		*shoot = qfalse;
	}
}

//Local state enums (every AI file has its own; AI_Awareness.cpp mirrors ST_LSTATE_INVESTIGATE)
enum
{
	LSTATE_NONE = 0,
	LSTATE_UNDERFIRE,
	LSTATE_INVESTIGATE,
};

void ST_ClearTimers( gentity_t *ent )
{
	TIMER_Set( ent, "chatter", 0 );
	TIMER_Set( ent, "duck", 0 );
	TIMER_Set( ent, "stand", 0 );
	TIMER_Set( ent, "shuffleTime", 0 );
	TIMER_Set( ent, "sleepTime", 0 );
	TIMER_Set( ent, "enemyLastVisible", 0 );
	TIMER_Set( ent, "roamTime", 0 );
	TIMER_Set( ent, "hideTime", 0 );
	TIMER_Set( ent, "attackDelay", 0 );	//FIXME: Slant for difficulty levels
	TIMER_Set( ent, "stick", 0 );
	TIMER_Set( ent, "flee", 0 );
	TIMER_Set( ent, "interrogating", 0 );
	TIMER_Set( ent, "strafeRight", 0 );
	TIMER_Set( ent, "strafeLeft", 0 );
}

enum
{
	SPEECH_CHASE,
	SPEECH_CONFUSED,
	SPEECH_COVER,
	SPEECH_DETECTED,
	SPEECH_GIVEUP,
	SPEECH_LOOK,
	SPEECH_LOST,
	SPEECH_OUTFLANK,
	SPEECH_ESCAPING,
	SPEECH_SIGHT,
	SPEECH_SOUND,
	SPEECH_SUSPICIOUS,
	SPEECH_YELL,
	SPEECH_PUSHED
};

static void ST_Speech( gentity_t *self, int speechType, float failChance )
{
	if ( Q_flrand(0.0f, 1.0f) < failChance )
	{
		return;
	}

	if ( failChance >= 0 )
	{//a negative failChance makes it always talk
		if ( self->NPC->group )
		{//group AI speech debounce timer
			if ( self->NPC->group->speechDebounceTime > level.time )
			{
				return;
			}
			/*
			else if ( !self->NPC->group->enemy )
			{
				if ( groupSpeechDebounceTime[self->client->playerTeam] > level.time )
				{
					return;
				}
			}
			*/
		}
		else if ( !TIMER_Done( self, "chatter" ) )
		{//personal timer
			return;
		}
		else if ( groupSpeechDebounceTime[self->client->playerTeam] > level.time )
		{//for those not in group AI
			//FIXME: let certain speech types interrupt others?  Let closer NPCs interrupt farther away ones?
			return;
		}
	}

	if ( self->NPC->group )
	{//So they don't all speak at once...
		//FIXME: if they're not yet mad, they have no group, so distracting a group of them makes them all speak!
		self->NPC->group->speechDebounceTime = level.time + Q_irand( 2000, 4000 );
	}
	else
	{
		TIMER_Set( self, "chatter", Q_irand( 2000, 4000 ) );
	}
	groupSpeechDebounceTime[self->client->playerTeam] = level.time + Q_irand( 2000, 4000 );

	if ( self->NPC->blockedSpeechDebounceTime > level.time )
	{
		return;
	}

	switch( speechType )
	{
	case SPEECH_CHASE:
		G_AddVoiceEvent( self, Q_irand(EV_CHASE1, EV_CHASE3), 2000 );
		break;
	case SPEECH_CONFUSED:
		G_AddVoiceEvent( self, Q_irand(EV_CONFUSE1, EV_CONFUSE3), 2000 );
		break;
	case SPEECH_COVER:
		G_AddVoiceEvent( self, Q_irand(EV_COVER1, EV_COVER5), 2000 );
		break;
	case SPEECH_DETECTED:
		G_AddVoiceEvent( self, Q_irand(EV_DETECTED1, EV_DETECTED5), 2000 );
		break;
	case SPEECH_GIVEUP:
		G_AddVoiceEvent( self, Q_irand(EV_GIVEUP1, EV_GIVEUP4), 2000 );
		break;
	case SPEECH_LOOK:
		G_AddVoiceEvent( self, Q_irand(EV_LOOK1, EV_LOOK2), 2000 );
		break;
	case SPEECH_LOST:
		G_AddVoiceEvent( self, EV_LOST1, 2000 );
		break;
	case SPEECH_OUTFLANK:
		G_AddVoiceEvent( self, Q_irand(EV_OUTFLANK1, EV_OUTFLANK2), 2000 );
		break;
	case SPEECH_ESCAPING:
		G_AddVoiceEvent( self, Q_irand(EV_ESCAPING1, EV_ESCAPING3), 2000 );
		break;
	case SPEECH_SIGHT:
		G_AddVoiceEvent( self, Q_irand(EV_SIGHT1, EV_SIGHT3), 2000 );
		break;
	case SPEECH_SOUND:
		G_AddVoiceEvent( self, Q_irand(EV_SOUND1, EV_SOUND3), 2000 );
		break;
	case SPEECH_SUSPICIOUS:
		G_AddVoiceEvent( self, Q_irand(EV_SUSPICIOUS1, EV_SUSPICIOUS5), 2000 );
		break;
	case SPEECH_YELL:
		G_AddVoiceEvent( self, Q_irand( EV_ANGER1, EV_ANGER3 ), 2000 );
		break;
	case SPEECH_PUSHED:
		G_AddVoiceEvent( self, Q_irand( EV_PUSHED1, EV_PUSHED3 ), 2000 );
		break;
	default:
		break;
	}

	self->NPC->blockedSpeechDebounceTime = level.time + 2000;
}

// qtrue if the NPC's crouched profile at its current spot is hidden (by solid geometry)
// from its enemy's eyes. The brain uses it to decide whether a spot is worth holding, and
// it's re-checked while holding so troopers don't keep squatting once the enemy finds an angle.
qboolean ST_SpotHiddenFromEnemy( void )
{
	trace_t	tr;
	vec3_t	enemyEye, crouchEye;

	if ( !NPC || !NPC->enemy )
	{
		return qfalse;
	}
	CalcEntitySpot( NPC->enemy, SPOT_HEAD, enemyEye );
	VectorCopy( NPC->currentOrigin, crouchEye );
	crouchEye[2] += 24;	// roughly crouched eye height

	gi.trace( &tr, enemyEye, vec3_origin, vec3_origin, crouchEye, NPC->enemy->s.number, MASK_OPAQUE, (EG2_Collision)0, 0 );
	return (qboolean)( tr.fraction < 1.0f );
}

/*
-------------------------
NPC_ST_Pain
-------------------------
*/

void NPC_ST_Pain( gentity_t *self, gentity_t *inflictor, gentity_t *other, const vec3_t point, int damage, int mod,int hitLoc )
{
	if ( damage <= 0 && mod == MOD_SABER && self->health > 0 && AI_EngageButting( self ) )
	{//a blade that only brushed them doesn't stop the rifle butt; a cut does
		return;
	}
	TIMER_Set( self, "underFire", 5000 );

	TIMER_Set( self, "duck", -1 );
	TIMER_Set( self, "coverHold", -1 );	// getting hit means this cover failed — break the hold
	TIMER_Set( self, "hideTime", -1 );
	TIMER_Set( self, "stand", 2000 );
	TIMER_Remove( self, "coverCache" );	// and the brain should re-check its cover and re-decide now
	AI_Brain_Interrupt( self );

	NPC_Pain( self, inflictor, other, point, damage, mod, hitLoc );

	if ( !damage && self->health > 0 )
	{//FIXME: better way to know I was pushed
		G_AddVoiceEvent( self, Q_irand(EV_PUSHED1, EV_PUSHED3), 2000 );
	}
}

/*
-------------------------
ST_HoldPosition
-------------------------
*/

static void ST_HoldPosition( void )
{
	if ( NPCInfo->squadState == SQUAD_RETREAT )
	{
		TIMER_Set( NPC, "flee", -level.time );
		TIMER_Set( NPC, "retreatFail", 3000 );//couldn't get there: not the same run again at once
	}
	NPC_FreeCombatPoint( NPCInfo->combatPoint, qtrue );
	//NPCInfo->combatPoint = -1;//???
	if ( !Q3_TaskIDPending( NPC, TID_MOVE_NAV ) )
	{//don't have a script waiting for me to get to my point, okay to stop trying and stand
		AI_GroupUpdateSquadstates( NPCInfo->group, NPC, SQUAD_STAND_AND_SHOOT );
		NPCInfo->goalEntity = NULL;
	}

}

void NPC_ST_SayMovementSpeech( void )
{
	if ( !NPCInfo->movementSpeech )
	{
		return;
	}
	if ( NPCInfo->group && NPCInfo->group->commander && !Q_irand( 0, 3 ) )
	{//commander gives the order on a 25% chance
		ST_Speech( NPCInfo->group->commander, NPCInfo->movementSpeech, NPCInfo->movementSpeechChance );
	}
	else
	{
		ST_Speech( NPC, NPCInfo->movementSpeech, NPCInfo->movementSpeechChance );
	}

	NPCInfo->movementSpeech = 0;
	NPCInfo->movementSpeechChance = 0.0f;
}

void NPC_ST_StoreMovementSpeech( int speech, float chance )
{
	NPCInfo->movementSpeech = speech;
	NPCInfo->movementSpeechChance = chance;
}

// the brain's two lines (the speech enum is local to this file)
void ST_SayOutflank( void )
{
	if ( NPCInfo->group && NPCInfo->group->numGroup > 1 )
	{
		NPC_ST_StoreMovementSpeech( SPEECH_OUTFLANK, -1 );
	}
}

void ST_SayCover( void )
{
	NPC_ST_StoreMovementSpeech( SPEECH_COVER, -1 );
}

/*
-------------------------
ST_Move
-------------------------
*/
static qboolean ST_Move( void )
{
	NPCInfo->combatMove = qtrue;//always doMove straight toward our goal

	qboolean	moved = NPC_MoveToGoal( qtrue );
	if ( !moved && AI_Brain_RetreatReroute( NPC ) )
	{//no way to that spot: run the clearest way instead
		moved = NPC_MoveToGoal( qtrue );
	}
	if (moved==qfalse)
	{
		ST_HoldPosition();
	}

	NPC_ST_SayMovementSpeech();

	return moved;
}


/*
-------------------------
NPC_ST_SleepShuffle
-------------------------
*/

static void NPC_ST_SleepShuffle( void )
{
	//Play an awake script if we have one
	if ( G_ActivateBehavior( NPC, BSET_AWAKE) )
	{
		return;
	}

	//Automate some movement and noise
	if ( TIMER_Done( NPC, "shuffleTime" ) )
	{

		//TODO: Play sleeping shuffle animation

		//int	soundIndex = Q_irand( 0, 1 );

		/*
		switch ( soundIndex )
		{
		case 0:
			G_Sound( NPC, G_SoundIndex("sound/chars/imperialsleeper1/scav4/hunh.mp3") );
			break;

		case 1:
			G_Sound( NPC, G_SoundIndex("sound/chars/imperialsleeper3/scav4/tryingtosleep.wav") );
			break;
		}
		*/

		TIMER_Set( NPC, "shuffleTime", 4000 );
		TIMER_Set( NPC, "sleepTime", 2000 );
		return;
	}

	//They made another noise while we were stirring, see if we can see them
	if ( TIMER_Done( NPC, "sleepTime" ) )
	{
		NPC_CheckPlayerTeamStealth();
		TIMER_Set( NPC, "sleepTime", 2000 );
	}
}

/*
-------------------------
NPC_ST_Sleep
-------------------------
*/

void NPC_BSST_Sleep( void )
{
	int alertEvent = NPC_CheckAlertEvents( qfalse, qtrue );//only check sounds since we're alseep!

	//There is an event we heard
	if ( alertEvent >= 0 )
	{
		//See if it was enough to wake us up
		if ( level.alertEvents[alertEvent].level == AEL_DISCOVERED && (NPCInfo->scriptFlags&SCF_LOOK_FOR_ENEMIES) )
		{
			if ( &g_entities[0] && g_entities[0].health > 0 )
			{
				G_SetEnemy( NPC, &g_entities[0] );
				return;
			}
		}

		//Otherwise just stir a bit
		NPC_ST_SleepShuffle();
		return;
	}
}


qboolean NPC_CheckEnemiesInSpotlight( void )
{
	gentity_t	*entityList[MAX_GENTITIES];
	gentity_t	*enemy, *suspect = NULL;
	int			i, numListedEntities;
	vec3_t		mins, maxs;

	for ( i = 0 ; i < 3 ; i++ )
	{
		mins[i] = NPC->client->renderInfo.eyePoint[i] - NPC->speed;
		maxs[i] = NPC->client->renderInfo.eyePoint[i] + NPC->speed;
	}

	numListedEntities = gi.EntitiesInBox( mins, maxs, entityList, MAX_GENTITIES );

	for ( i = 0; i < numListedEntities; i++ )
	{
		if ( !entityList[i] || !entityList[i]->inuse )//(was PInUse(i): that tests g_entities[i], not the i-th entity in this list)
			continue;

		enemy = entityList[i];

		if ( enemy && enemy->client && NPC_ValidEnemy( enemy ) && enemy->client->playerTeam == NPC->client->enemyTeam )
		{//valid ent & client, valid enemy, on the target team
			//check to see if they're in my FOV
			if ( InFOV( enemy->currentOrigin, NPC->client->renderInfo.eyePoint, NPC->client->renderInfo.eyeAngles, NPCInfo->stats.hfov, NPCInfo->stats.vfov ) )
			{//in my cone
				//check to see that they're close enough
				if ( DistanceSquared( NPC->client->renderInfo.eyePoint, enemy->currentOrigin )-256/*fudge factor: 16 squared*/ <= NPC->speed*NPC->speed )
				{//within range
					//check to see if we have a clear trace to them
					if ( G_ClearLOS( NPC, enemy ) )
					{//clear LOS
						//make sure their light level is at least my beam's brightness
						//FIXME: HOW?
						//enemy->lightLevel / MAX_LIGHT_INTENSITY

						//good enough, take him!
						//FIXME: pick closest one?
						//FIXME: have the graduated noticing like other NPCs? (based on distance, FOV dot, etc...)
						G_SetEnemy( NPC, enemy );
						TIMER_Set( NPC, "attackDelay", Q_irand( 500, 2500 ) );
						return qtrue;
					}
				}
			}
			if ( InFOV( enemy->currentOrigin, NPC->client->renderInfo.eyePoint, NPC->client->renderInfo.eyeAngles, 90, NPCInfo->stats.vfov*3 ) )
			{//one to look at if we don't get an enemy
				if ( G_ClearLOS( NPC, enemy ) )
				{//clear LOS
					if ( suspect == NULL || DistanceSquared( NPC->client->renderInfo.eyePoint, enemy->currentOrigin ) < DistanceSquared( NPC->client->renderInfo.eyePoint, suspect->currentOrigin ) )
					{//remember him
						suspect = enemy;
					}
				}
			}
		}
	}
	if ( suspect && Q_flrand( 0, NPCInfo->stats.visrange*NPCInfo->stats.visrange ) > DistanceSquared( NPC->client->renderInfo.eyePoint, suspect->currentOrigin ) )
	{//hey!  who's that?
		if ( TIMER_Done( NPC, "enemyLastVisible" ) )
		{//If we haven't already, start the counter
			int	lookTime = Q_irand( 4500, 8500 );
			//NPCInfo->timeEnemyLastVisible = level.time + 2000;
			TIMER_Set( NPC, "enemyLastVisible", lookTime );
			//TODO: Play a sound along the lines of, "Huh?  What was that?"
			ST_Speech( NPC, SPEECH_SIGHT, 0 );
			//set desired yaw and pitch towards this guy?
			//FIXME: this is permanent, they will never look away... *sigh*
			NPC_FacePosition( suspect->currentOrigin, qtrue );
			//FIXME: they still need some sort of eye/head tag/bone that can turn?
			//NPC_TempLookTarget( NPC, suspect->s.number, lookTime, lookTime );
		}
		else if ( TIMER_Get( NPC, "enemyLastVisible" ) <= level.time + 500
			&& (NPCInfo->scriptFlags&SCF_LOOK_FOR_ENEMIES) )	//FIXME: Is this reliable?
		{
			if ( !Q_irand( 0, 2 ) )
			{
				int	interrogateTime = Q_irand( 2000, 4000 );
				ST_Speech( NPC, SPEECH_SUSPICIOUS, 0 );
				TIMER_Set( NPC, "interrogating", interrogateTime );
				//G_SetEnemy( NPC, target );
				//NPCInfo->enemyLastSeenTime = level.time;
				//TIMER_Set( NPC, "attackDelay", interrogateTime );
				//TIMER_Set( NPC, "stand", interrogateTime );
				//set desired yaw and pitch towards this guy?
				//FIXME: this is permanent, they will never look away... *sigh*
				NPC_FacePosition( suspect->currentOrigin, qtrue );
				//FIXME: they still need some sort of eye/head tag/bone that can turn?
				//NPC_TempLookTarget( NPC, suspect->s.number, interrogateTime, interrogateTime );
			}
		}
	}
	return qfalse;
}
/*
-------------------------
NPC_ST_InvestigateEvent
-------------------------
*/

#define	MAX_CHECK_THRESHOLD	1

static qboolean NPC_ST_InvestigateEvent( int eventID, bool extraSuspicious )
{
	//If they've given themselves away, just take them as an enemy
	if ( (NPCInfo->confusionTime<level.time)&&(NPCInfo->insanityTime<level.time) )
	{
		if ( level.alertEvents[eventID].level == AEL_DISCOVERED && (NPCInfo->scriptFlags&SCF_LOOK_FOR_ENEMIES) )
		{
			//NPCInfo->lastAlertID = level.alertEvents[eventID].ID;
			if ( !level.alertEvents[eventID].owner ||
				!level.alertEvents[eventID].owner->client ||
				level.alertEvents[eventID].owner->health <= 0 ||
				level.alertEvents[eventID].owner->client->playerTeam != NPC->client->enemyTeam )
			{//not a living enemy
				//if it's a dead (or knocked-out) teammate, broadcast so nearby allies come to check
				if ( level.alertEvents[eventID].owner
					&& level.alertEvents[eventID].owner->client
					&& G_IsDownedBody( level.alertEvents[eventID].owner )
					&& level.alertEvents[eventID].owner->client->playerTeam == NPC->client->playerTeam )
				{//a dead or knocked-out buddy: always worth walking over to (a KO'd one gets shaken awake,
				 //NPC_BSST_Investigate); a second one, or one found while already on edge, means someone's
				 //here -- call it in as well
					//(a body re-posts its sight alert every alert cycle with a new ID: seeing the same one
					//again is not a second body, and the awareness it raised the first time doesn't count)
					static int s_bodySeenEnt[MAX_GENTITIES];
					const int bodyNum = level.alertEvents[eventID].owner->s.number + 1;
					const qboolean sameBody = (qboolean)( TIMER_Exists( NPC, "bodySeen" ) && s_bodySeenEnt[NPC->s.number] == bodyNum );
					const qboolean secondBody = (qboolean)( !sameBody
						&& ( TIMER_Exists( NPC, "bodySeen" ) || NPCInfo->awareState >= AW_SUSPICIOUS ) );
					s_bodySeenEnt[NPC->s.number] = bodyNum;
					TIMER_Set( NPC, "bodySeen", 60000 );
					AI_AwarenessNoise( NPC, AEL_DISCOVERED, level.alertEvents[eventID].position, NULL );
					if ( secondBody && TIMER_Done( NPC, "bodyFoundBroadcast" ) )
					{
						AddSoundEvent( NPC, NPC->currentOrigin, 512, AEL_DISCOVERED, qfalse );
						TIMER_Set( NPC, "bodyFoundBroadcast", 10000 );
					}
				}
				else
				{
					return qfalse;
				}
			}
			else
			{
				//FIXME: what if can't actually see enemy, don't know where he is... should we make them just become very alert and start looking for him?  Or just let combat AI handle this... (act as if you lost him)
				//ST_Speech( NPC, SPEECH_CHARGE, 0 );
				G_SetEnemy( NPC, level.alertEvents[eventID].owner );
				NPCInfo->enemyLastSeenTime = level.time;
				TIMER_Set( NPC, "attackDelay", Q_irand( 500, 2500 ) );
				if ( level.alertEvents[eventID].type == AET_SOUND )
				{//heard him, didn't see him, stick for a bit
					TIMER_Set( NPC, "roamTime", Q_irand( 500, 2500 ) );
				}
				return qtrue;
			}
		}
	}

	//don't look at the same alert twice
	/*
	if ( level.alertEvents[eventID].ID == NPCInfo->lastAlertID )
	{
		return qfalse;
	}
	NPCInfo->lastAlertID = level.alertEvents[eventID].ID;
	*/

	//Must be ready to take another sound event
	/*
	if ( NPCInfo->investigateSoundDebounceTime > level.time )
	{
		return qfalse;
	}
	*/

	if ( level.alertEvents[eventID].type == AET_SIGHT )
	{//sight alert, check the light level
		if ( level.alertEvents[eventID].light < Q_irand( ST_MIN_LIGHT_THRESHOLD, ST_MAX_LIGHT_THRESHOLD ) )
		{//below my threshhold of potentially seeing
			return qfalse;
		}
	}

	//Save the position for movement (if necessary)
	VectorCopy( level.alertEvents[eventID].position, NPCInfo->investigateGoal );

	//First awareness of it: feeds awareLevel (AI_Awareness.cpp); the old investigateCount is gone
	AI_AwarenessNoise( NPC, extraSuspicious ? Q_min( AEL_DISCOVERED, level.alertEvents[eventID].level + 1 ) : level.alertEvents[eventID].level,
		level.alertEvents[eventID].position, level.alertEvents[eventID].owner );
	const int suspicion = 1 + NPCInfo->awareState;//1..3 while not yet in combat

	//See if we should walk over and investigate
	if ( level.alertEvents[eventID].level > AEL_MINOR && NPCInfo->awareState >= AW_SEARCHING && (NPCInfo->scriptFlags&SCF_CHASE_ENEMIES) )
	{
		//make it so they can walk right to this point and look at it rather than having to use combatPoints
		if ( G_ExpandPointToBBox( NPCInfo->investigateGoal, NPC->mins, NPC->maxs, NPC->s.number, ((NPC->clipmask&~CONTENTS_BODY)|CONTENTS_BOTCLIP) ) )
		{//we were able to doMove the investigateGoal to a point in which our bbox would fit
			//drop the goal to the ground so we can get at it
			vec3_t	end;
			trace_t	trace;
			VectorCopy( NPCInfo->investigateGoal, end );
			end[2] -= 512;//FIXME: not always right?  What if it's even higher, somehow?
			gi.trace( &trace, NPCInfo->investigateGoal, NPC->mins, NPC->maxs, end, ENTITYNUM_NONE, ((NPC->clipmask&~CONTENTS_BODY)|CONTENTS_BOTCLIP), (EG2_Collision)0, 0 );
			if ( trace.fraction >= 1.0f )
			{//too high to even bother
				//FIXME: look at them???
			}
			else
			{
				VectorCopy( trace.endpos, NPCInfo->investigateGoal );
				NPC_SetMoveGoal( NPC, NPCInfo->investigateGoal, 16, qtrue );
				NPCInfo->localState = LSTATE_INVESTIGATE;
			}
		}
		else
		{
			int id = NPC_FindCombatPoint( NPCInfo->investigateGoal, NPCInfo->investigateGoal, NPCInfo->investigateGoal, CP_INVESTIGATE|CP_HAS_ROUTE, 0 );

			if ( id != -1 )
			{
				NPC_SetMoveGoal( NPC, level.combatPoints[id].origin, 16, qtrue, id );
				NPCInfo->localState = LSTATE_INVESTIGATE;
			}
		}
		//Say something
		//FIXME: only if have others in group... these should be responses?
		if ( NPCInfo->investigateDebounceTime+NPCInfo->pauseTime > level.time )
		{//was already investigating
			if ( NPCInfo->group &&
				NPCInfo->group->commander &&
				NPCInfo->group->commander->client &&
				NPCInfo->group->commander->client->NPC_class == CLASS_IMPERIAL &&
				!Q_irand( 0, 3 ) )
			{
				ST_Speech( NPCInfo->group->commander, SPEECH_LOOK, 0 );//FIXME: "I'll go check it out" type sounds
			}
			else
			{
				ST_Speech( NPC, SPEECH_LOOK, 0 );//FIXME: "I'll go check it out" type sounds
			}
		}
		else
		{
			if ( level.alertEvents[eventID].type == AET_SIGHT )
			{
				ST_Speech( NPC, SPEECH_SIGHT, 0 );
			}
			else if ( level.alertEvents[eventID].type == AET_SOUND )
			{
				ST_Speech( NPC, SPEECH_SOUND, 0 );
			}
		}
		//Setup the debounce info
		NPCInfo->investigateDebounceTime		= suspicion * 5000;
		NPCInfo->investigateSoundDebounceTime	= level.time + 2000;
		NPCInfo->pauseTime						= level.time;
	}
	else
	{//just look?
		//Say something
		if ( level.alertEvents[eventID].type == AET_SIGHT )
		{
			ST_Speech( NPC, SPEECH_SIGHT, 0 );
		}
		else if ( level.alertEvents[eventID].type == AET_SOUND )
		{
			ST_Speech( NPC, SPEECH_SOUND, 0 );
		}
		//Setup the debounce info
		NPCInfo->investigateDebounceTime		= suspicion * 1000;
		NPCInfo->investigateSoundDebounceTime	= level.time + 1000;
		NPCInfo->pauseTime						= level.time;
		VectorCopy( level.alertEvents[eventID].position, NPCInfo->investigateGoal );
		if ( NPC->client->NPC_class == CLASS_ROCKETTROOPER
			&& !RT_Flying( NPC ) )
		{
			//if ( !Q_irand( 0, 2 ) )
			{//look around
				NPC_SetAnim( NPC, SETANIM_BOTH, BOTH_GUARD_LOOKAROUND1, SETANIM_FLAG_OVERRIDE|SETANIM_FLAG_HOLD );
			}
		}
	}

	if ( level.alertEvents[eventID].level >= AEL_DANGER )
	{
		NPCInfo->investigateDebounceTime = Q_irand( 500, 2500 );
	}

	//Start investigating
	NPCInfo->tempBehavior = BS_INVESTIGATE;
	return qtrue;
}

/*
-------------------------
ST_OffsetLook
-------------------------
*/

static void ST_OffsetLook( float offset, vec3_t out )
{
	vec3_t	angles, forward, temp;

	GetAnglesForDirection( NPC->currentOrigin, NPCInfo->investigateGoal, angles );
	angles[YAW] += offset;
	AngleVectors( angles, forward, NULL, NULL );
	VectorMA( NPC->currentOrigin, 64, forward, out );

	CalcEntitySpot( NPC, SPOT_HEAD, temp );
	out[2] = temp[2];
}

/*
-------------------------
ST_LookAround
-------------------------
*/

static void ST_LookAround( void )
{
	vec3_t	lookPos;
	float	perc = (float) ( level.time - NPCInfo->pauseTime ) / (float) NPCInfo->investigateDebounceTime;

	//Keep looking at the spot
	if ( perc < 0.25 )
	{
		VectorCopy( NPCInfo->investigateGoal, lookPos );
	}
	else if ( perc < 0.5f )		//Look up but straight ahead
	{
		ST_OffsetLook( 0.0f, lookPos );
	}
	else if ( perc < 0.75f )	//Look right
	{
		ST_OffsetLook( 45.0f, lookPos );
	}
	else	//Look left
	{
		ST_OffsetLook( -45.0f, lookPos );
	}

	NPC_FacePosition( lookPos );
}

/*
ST_EndReviveKneel (JKEnhanced)

The revive kneel holds BOTH_CROUCH3 with infinite anim timers. Anything that ends it early (the
downed buddy is gone, the trooper spots the player, takes a hit, leaves investigate) has to let go
of the pose too, or they fight on frozen in the kneel.
*/
void ST_EndReviveKneel( void )
{
	if ( !TIMER_Exists( NPC, "reviveKneel" ) && !TIMER_Exists( NPC, "reviveStand" ) )
	{
		return;
	}
	TIMER_Remove( NPC, "reviveKneel" );
	TIMER_Remove( NPC, "reviveStand" );
	if ( NPC->client->ps.torsoAnim == BOTH_CROUCH3 || NPC->client->ps.legsAnim == BOTH_CROUCH3 )
	{
		NPC->client->ps.torsoAnimTimer = NPC->client->ps.legsAnimTimer = 0;
	}
}

/*
-------------------------
NPC_BSST_Investigate
-------------------------
*/

void NPC_BSST_Investigate( void )
{
	//get group- mainly for group speech debouncing, but may use for group scouting/investigating AI, too
	AI_SquadJoin( NPC );

	if( NPCInfo->scriptFlags & SCF_FIRE_WEAPON )
	{
		WeaponThink( qtrue );
	}

	if ( (NPCInfo->confusionTime<level.time)&&(NPCInfo->insanityTime<level.time) )
	{
		if ( NPCInfo->scriptFlags&SCF_LOOK_FOR_ENEMIES )
		{
			//Look for an enemy
			if ( NPC_CheckPlayerTeamStealth() )
			{
				//NPCInfo->behaviorState	= BS_HUNT_AND_KILL;//should be auto now
				ST_Speech( NPC, SPEECH_DETECTED, 0 );
				NPCInfo->tempBehavior	= BS_DEFAULT;
				NPC_UpdateAngles( qtrue, qtrue );
				return;
			}
		}
	}

	if ( !(NPCInfo->scriptFlags&SCF_IGNORE_ALERTS) )
	{
		int alertEvent = NPC_CheckAlertEvents( qtrue, qtrue, NPCInfo->lastAlertID );

		//There is an event to look at
		if ( alertEvent >= 0 )
		{
			if ( (NPCInfo->confusionTime<level.time)&&(NPCInfo->insanityTime<level.time) )
			{
				if ( NPC_CheckForDanger( alertEvent ) )
				{//running like hell
					ST_Speech( NPC, SPEECH_COVER, 0 );//FIXME: flee sound?
					return;
				}
			}

			//if ( level.alertEvents[alertEvent].ID != NPCInfo->lastAlertID )
			{
				NPC_ST_InvestigateEvent( alertEvent, qtrue );
			}
		}
	}

	//If we're done looking, then just return to what we were doing
	if ( ( NPCInfo->investigateDebounceTime + NPCInfo->pauseTime ) < level.time )
	{
		ST_EndReviveKneel();
		NPCInfo->localState = LSTATE_NONE;
		NPCInfo->tempBehavior = BS_DEFAULT;
		NPCInfo->goalEntity = UpdateGoal();

		NPC_UpdateAngles( qtrue, qtrue );
		//Say something
		ST_Speech( NPC, SPEECH_GIVEUP, 0 );
		return;
	}

	//FIXME: else, look for new alerts

	//See if we're searching for the noise's origin
	if ( NPCInfo->localState == LSTATE_INVESTIGATE && (NPCInfo->goalEntity!=NULL) )
	{
		//See if we're there
		if ( !STEER::Reached(NPC, NPCInfo->goalEntity, 32, FlyingCreature(NPC) != qfalse) )
		{
			ucmd.buttons |= BUTTON_WALKING;

			//Try and doMove there
			if ( NPC_MoveToGoal( qtrue )  )
			{
				//Bump our times
				NPCInfo->investigateDebounceTime	= ( 1 + NPCInfo->awareState ) * 5000;
				NPCInfo->pauseTime					= level.time;

				NPC_UpdateAngles( qtrue, qtrue );
				return;
			}
		}

		//got there: a buddy lying here out cold -- kneel down (BOTH_CROUCH3), tend to them for a
		//few seconds, stand back up (BOTH_UNCROUCH3), and they come round
		gentity_t *downed = G_FindDownedAllyNear( NPC, 128.0f );
		if ( downed )
		{
			NPCInfo->pauseTime = level.time;//tending to them isn't "found nothing": don't give up mid-kneel
			const float reach = NPC->maxs[0] + downed->maxs[0] + 8.0f;//right beside them
			if ( !TIMER_Exists( NPC, "reviveKneel" )
				&& DistanceHorizontalSquared( NPC->currentOrigin, downed->currentOrigin ) > reach * reach )
			{//not there yet: walk up to them
				NPCInfo->goalEntity = downed;
				NPCInfo->goalRadius = reach - 4.0f;
				ucmd.buttons |= BUTTON_WALKING;
				if ( NPC_MoveToGoal( qtrue ) )
				{
					NPC_UpdateAngles( qtrue, qtrue );
					return;
				}
				//can't get any closer: kneel from here
			}
			NPCInfo->goalEntity = NULL;
			NPC_FacePosition( downed->currentOrigin, qtrue );
			ucmd.forwardmove = ucmd.rightmove = ucmd.upmove = 0;
			if ( !TIMER_Exists( NPC, "reviveKneel" ) )
			{//kneel; the anim stops on its last frame and stays there (infinite timers)
				NPC_SetAnim( NPC, SETANIM_BOTH, BOTH_CROUCH3, SETANIM_FLAG_OVERRIDE|SETANIM_FLAG_HOLD|SETANIM_FLAG_RESTART );
				TIMER_Set( NPC, "reviveKneel", PM_AnimLength( NPC->client->clientInfo.animFileIndex, BOTH_CROUCH3 ) + 4000 );
				NPC->client->ps.torsoAnimTimer = NPC->client->ps.legsAnimTimer = Q3_INFINITE;
			}
			else if ( !TIMER_Done( NPC, "reviveKneel" ) )
			{//still tending to them: hold the kneel (never restart it)
				if ( NPC->client->ps.torsoAnim != BOTH_CROUCH3 )
				{
					NPC_SetAnim( NPC, SETANIM_BOTH, BOTH_CROUCH3, SETANIM_FLAG_OVERRIDE|SETANIM_FLAG_HOLD );
				}
				NPC->client->ps.torsoAnimTimer = NPC->client->ps.legsAnimTimer = Q3_INFINITE;
			}
			else if ( !TIMER_Exists( NPC, "reviveStand" ) )
			{//stand back up
				NPC_SetAnim( NPC, SETANIM_BOTH, BOTH_UNCROUCH3, SETANIM_FLAG_OVERRIDE|SETANIM_FLAG_HOLD|SETANIM_FLAG_RESTART );
				TIMER_Set( NPC, "reviveStand", NPC->client->ps.torsoAnimTimer );
			}
			else if ( TIMER_Done( NPC, "reviveStand" ) )
			{//and they come round
				TIMER_Remove( NPC, "reviveKneel" );
				TIMER_Remove( NPC, "reviveStand" );
				G_ReviveNeutralized( downed, NPC );
				NPCInfo->localState = LSTATE_NONE;
			}
			NPC_UpdateAngles( qtrue, qtrue );
			return;
		}
		ST_EndReviveKneel();//(they came round, or someone else dealt with them: get up)

		//Otherwise we're done or have given up
		//Say something
		//ST_Speech( NPC, SPEECH_LOOK, 0.33f );
		NPCInfo->localState = LSTATE_NONE;
	}

	//Look around
	ST_LookAround();
}

/*
-------------------------
NPC_BSST_Patrol
-------------------------
*/

/*
ST_SeekDownedAlly (JKEnhanced)

A trooper with nothing to fight who sees a squadmate lying out cold walks over and shakes them awake
(NPC_BSST_Investigate kneels and revives once they're beside the body). One helper per body at a
time. Before this a revive only happened when an alert they investigated happened to land near the body.
*/
static int s_reviveClaim[MAX_GENTITIES];		// [downed]: reviver number + 1
static int s_reviveClaimTime[MAX_GENTITIES];
static qboolean ST_SeekDownedAlly( void )
{
	if ( !(NPCInfo->scriptFlags&SCF_CHASE_ENEMIES) || (NPCInfo->scriptFlags&SCF_IGNORE_ALERTS)
		|| NPCInfo->confusionTime > level.time || NPCInfo->insanityTime > level.time
		|| G_IsNeutralized( NPC ) || Q3_TaskIDPending( NPC, TID_MOVE_NAV )
		|| ( NPCInfo->tempBehavior != BS_DEFAULT && NPCInfo->tempBehavior != BS_INVESTIGATE ) )
	{
		return qfalse;
	}
	if ( !TIMER_Done( NPC, "downedScan" ) )
	{
		return qfalse;
	}
	TIMER_Set( NPC, "downedScan", Q_irand( 800, 1200 ) );

	const float	radius = 768.0f;
	gentity_t	*list[MAX_GENTITIES];
	vec3_t		mins, maxs;
	for ( int k = 0; k < 3; k++ )
	{
		mins[k] = NPC->currentOrigin[k] - radius;
		maxs[k] = NPC->currentOrigin[k] + radius;
	}
	const int	n = gi.EntitiesInBox( mins, maxs, list, MAX_GENTITIES );
	gentity_t	*best = NULL;
	float		bestDist = radius * radius;
	for ( int k = 0; k < n; k++ )
	{
		gentity_t *e = list[k];
		if ( e == NPC || !e->inuse || !e->client || !e->NPC || e->health <= 0
			|| e->NPC->neutralState != NS_OUT_COLD || e->client->playerTeam != NPC->client->playerTeam
			|| e->client->ps.heldByClient < ENTITYNUM_WORLD || (e->s.eFlags&EF_NODRAW) )
		{
			continue;
		}
		const int claim = s_reviveClaim[e->s.number] - 1;
		if ( claim >= 0 && claim != NPC->s.number && level.time - s_reviveClaimTime[e->s.number] < 20000 )
		{
			const gentity_t *other = &g_entities[claim];
			if ( other->inuse && other->health > 0 && other->NPC && !other->enemy && !G_IsNeutralized( (gentity_t *)other ) )
			{//someone's already on their way
				continue;
			}
		}
		const float dist = DistanceSquared( e->currentOrigin, NPC->currentOrigin );
		if ( dist >= bestDist )
		{
			continue;
		}
		//close by they notice from any side; further out it has to be in front of them
		if ( dist > 192.0f * 192.0f && !InFOV( e->currentOrigin, NPC, 100, 60 ) )
		{
			continue;
		}
		if ( !G_ClearLOS( NPC, e ) )
		{
			continue;
		}
		best = e;
		bestDist = dist;
	}
	if ( !best )
	{
		return qfalse;
	}
	s_reviveClaim[best->s.number] = NPC->s.number + 1;
	s_reviveClaimTime[best->s.number] = level.time;
	if ( NPCInfo->tempBehavior == BS_INVESTIGATE && NPCInfo->localState == LSTATE_INVESTIGATE && NPCInfo->goalEntity
		&& DistanceSquared( NPCInfo->investigateGoal, best->currentOrigin ) < 64.0f * 64.0f )
	{//already headed there
		return qfalse;
	}
	VectorCopy( best->currentOrigin, NPCInfo->investigateGoal );
	NPC_SetMoveGoal( NPC, NPCInfo->investigateGoal, 32, qtrue );
	NPCInfo->localState = LSTATE_INVESTIGATE;
	NPCInfo->tempBehavior = BS_INVESTIGATE;
	NPCInfo->investigateDebounceTime = 10000;
	NPCInfo->pauseTime = level.time;
	AI_AwarenessNoise( NPC, AEL_SUSPICIOUS, best->currentOrigin, NULL );//on edge now
	ST_Speech( NPC, SPEECH_SUSPICIOUS, 0.5f );
	if ( d_aiLog && d_aiLog->integer && ( d_aiLog->integer < 0 || d_aiLog->integer == NPC->s.number ) )
	{
		gi.Printf( "%s (%d) going to wake %s (%d)\n", NPC->NPC_type, NPC->s.number, best->NPC_type, best->s.number );
	}
	return qtrue;
}

void NPC_BSST_Patrol( void )
{//FIXME: pick up on bodies of dead buddies?

	//Not a scriptflag, but...
	if ( NPC->client->NPC_class == CLASS_ROCKETTROOPER && (NPC->client->ps.eFlags&EF_SPOTLIGHT) )
	{//using spotlight search mode
		vec3_t	eyeFwd, end, mins={-2,-2,-2}, maxs={2,2,2};
		trace_t	trace;
		AngleVectors( NPC->client->renderInfo.eyeAngles, eyeFwd, NULL, NULL );
		VectorMA( NPC->client->renderInfo.eyePoint, NPCInfo->stats.visrange, eyeFwd, end );
		//get server-side trace impact point
		gi.trace( &trace, NPC->client->renderInfo.eyePoint, mins, maxs, end, NPC->s.number, MASK_OPAQUE|CONTENTS_BODY|CONTENTS_CORPSE, (EG2_Collision)0, 0 );
		NPC->speed = (trace.fraction*NPCInfo->stats.visrange);
		if ( NPCInfo->scriptFlags&SCF_LOOK_FOR_ENEMIES )
		{
			//FIXME: do a FOV cone check, then a trace
			if ( trace.entityNum < ENTITYNUM_WORLD )
			{//hit something
				//try cheap check first
				gentity_t *enemy = &g_entities[trace.entityNum];
				if ( enemy && enemy->client && NPC_ValidEnemy( enemy ) && enemy->client->playerTeam == NPC->client->enemyTeam )
				{
					G_SetEnemy( NPC, enemy );
					TIMER_Set( NPC, "attackDelay", Q_irand( 500, 2500 ) );
					//NPCInfo->behaviorState = BS_HUNT_AND_KILL;//should be auto now
					//NPC_AngerSound();
					NPC_UpdateAngles( qtrue, qtrue );
					return;
				}
			}
			//FIXME: maybe do a quick check of ents within the spotlight's radius?
			//hmmm, look around
			if ( NPC_CheckEnemiesInSpotlight() )
			{
				//NPCInfo->behaviorState = BS_HUNT_AND_KILL;//should be auto now
				//NPC_AngerSound();
				NPC_UpdateAngles( qtrue, qtrue );
				return;
			}
		}
	}
	else
	{
		//get group- mainly for group speech debouncing, but may use for group scouting/investigating AI, too
		AI_SquadJoin( NPC );

		if ( (NPCInfo->confusionTime<level.time)&&(NPCInfo->insanityTime<level.time) )
		{
			//Look for any enemies
			if ( NPCInfo->scriptFlags&SCF_LOOK_FOR_ENEMIES )
			{
				if ( NPC_CheckPlayerTeamStealth() )
				{
					//NPCInfo->behaviorState = BS_HUNT_AND_KILL;//should be auto now
					//NPC_AngerSound();
					NPC_UpdateAngles( qtrue, qtrue );
					return;
				}
			}
		}
	}

	if ( ST_SeekDownedAlly() )
	{//a buddy out cold in sight: go and wake them (NPC_BSST_Investigate)
		NPC_UpdateAngles( qtrue, qtrue );
		return;
	}

	if ( !(NPCInfo->scriptFlags&SCF_IGNORE_ALERTS) )
	{
		int alertEvent = NPC_CheckAlertEvents( qtrue, qtrue );

		//There is an event to look at
		if ( alertEvent >= 0 )
		{
			if ( NPC_CheckForDanger( alertEvent ) )
			{//going to run?
				ST_Speech( NPC, SPEECH_COVER, 0 );
				return;
			}
			else if (NPC->client->NPC_class==CLASS_BOBAFETT)
			{
				//NPCInfo->lastAlertID = level.alertEvents[eventID].ID;
				if ( !level.alertEvents[alertEvent].owner ||
					!level.alertEvents[alertEvent].owner->client ||
					level.alertEvents[alertEvent].owner->health <= 0 ||
					level.alertEvents[alertEvent].owner->client->playerTeam != NPC->client->enemyTeam )
				{//not an enemy
					return;
				}
				//FIXME: what if can't actually see enemy, don't know where he is... should we make them just become very alert and start looking for him?  Or just let combat AI handle this... (act as if you lost him)
				//ST_Speech( NPC, SPEECH_CHARGE, 0 );
				G_SetEnemy( NPC, level.alertEvents[alertEvent].owner );
				NPCInfo->enemyLastSeenTime = level.time;
				TIMER_Set( NPC, "attackDelay", Q_irand( 500, 2500 ) );
				return;
			}
			else if ( NPC_ST_InvestigateEvent( alertEvent, qfalse ) )
			{//actually going to investigate it
				NPC_UpdateAngles( qtrue, qtrue );
				return;
			}
		}
	}

	//If we have somewhere to go, then do that
	if ( UpdateGoal() )
	{
		ucmd.buttons |= BUTTON_WALKING;
		//ST_Move( NPCInfo->goalEntity );
		NPC_MoveToGoal( qtrue );
	}
	else// if ( !(NPCInfo->scriptFlags&SCF_IGNORE_ALERTS) )
	{
		if ( NPC->client->NPC_class != CLASS_IMPERIAL && NPC->client->NPC_class != CLASS_IMPWORKER )
		{//imperials do not look around
			if ( TIMER_Done( NPC, "enemyLastVisible" ) )
			{//nothing suspicious, look around
				if ( !Q_irand( 0, 30 ) )
				{
					NPCInfo->desiredYaw = NPC->s.angles[1] + Q_irand( -90, 90 );
				}
				if ( !Q_irand( 0, 30 ) )
				{
					NPCInfo->desiredPitch = Q_irand( -20, 20 );
				}
			}
		}
	}

	NPC_UpdateAngles( qtrue, qtrue );
	//TEMP hack for Imperial stand anim
	if ( NPC->client->NPC_class == CLASS_IMPERIAL
		|| NPC->client->NPC_class == CLASS_IMPWORKER )
	{//hack
		if ( NPC->client->ps.weapon != WP_CONCUSSION )
		{//not Rax
			if ( ucmd.forwardmove || ucmd.rightmove || ucmd.upmove )
			{//moving

				if( (!NPC->client->ps.torsoAnimTimer) || (NPC->client->ps.torsoAnim == BOTH_STAND4) )
				{
					if ( (ucmd.buttons&BUTTON_WALKING) && !(NPCInfo->scriptFlags&SCF_RUNNING) )
					{//not running, only set upper anim
						//  No longer overrides scripted anims
						NPC_SetAnim( NPC, SETANIM_TORSO, BOTH_STAND4, SETANIM_FLAG_OVERRIDE|SETANIM_FLAG_HOLD );
						NPC->client->ps.torsoAnimTimer = 200;
					}
				}
			}
			else
			{//standing still, set both torso and legs anim
				//  No longer overrides scripted anims
				if( ( !NPC->client->ps.torsoAnimTimer || (NPC->client->ps.torsoAnim == BOTH_STAND4) ) &&
					( !NPC->client->ps.legsAnimTimer  || (NPC->client->ps.legsAnim == BOTH_STAND4) ) )
				{
					NPC_SetAnim( NPC, SETANIM_BOTH, BOTH_STAND4, SETANIM_FLAG_OVERRIDE|SETANIM_FLAG_HOLD );
					NPC->client->ps.torsoAnimTimer = NPC->client->ps.legsAnimTimer = 200;
				}
			}
			//FIXME: this is a disgusting hack that is supposed to make the Imperials start with their weapon holstered- need a better way
			if ( NPC->client->ps.weapon != WP_NONE )
			{
				ChangeWeapon( NPC, WP_NONE );
				NPC->client->ps.weapon = WP_NONE;
				NPC->client->ps.weaponstate = WEAPON_READY;
				G_RemoveWeaponModels( NPC );
			}
		}
	}
}

/*
-------------------------
ST_CheckMoveState
-------------------------
*/

static void ST_CheckMoveState( void )
{
	if ( Q3_TaskIDPending( NPC, TID_MOVE_NAV ) )
	{//moving toward a goal that a script is waiting on, so don't stop for anything!
		doMove = qtrue;
	}
	else if ( NPC->client->NPC_class == CLASS_ROCKETTROOPER
		&& NPC->client->ps.groundEntityNum == ENTITYNUM_NONE )
	{//no squad stuff
		return;
	}
//	else if ( NPC->NPC->scriptFlags&SCF_NO_GROUPS )
	{
		doMove = qtrue;
	}
	//See if we're a scout

	//See if we're moving towards a goal, not the enemy
	if ( ( NPCInfo->goalEntity != NPC->enemy ) && ( NPCInfo->goalEntity != NULL ) )
	{
		//Did we make it?
		if ( STEER::Reached(NPC, NPCInfo->goalEntity, 16, !!FlyingCreature(NPC)) ||
			(enemyLOS && (NPCInfo->aiFlags&NPCAI_STOP_AT_LOS) && !Q3_TaskIDPending(NPC, TID_MOVE_NAV))
			)
		{//either hit our navgoal or our navgoal was not a crucial (scripted) one (maybe a combat point) and we're scouting and found our enemy
			int	newSquadState = SQUAD_STAND_AND_SHOOT;
			//we got where we wanted to go, set timers based on why we were running
			if ( NPCInfo->squadState == SQUAD_RETREAT || NPCInfo->aiAction == AA_RETREAT )
			{
				AI_Brain_RetreatArrived( NPC );
			}
			switch ( NPCInfo->squadState )
			{
			case SQUAD_RETREAT://was running away
				//done fleeing, obviously
				TIMER_Set( NPC, "duck", (NPC->max_health - NPC->health) * 100 < 3000 ? (NPC->max_health - NPC->health) * 100 : 3000 );
				TIMER_Set( NPC, "hideTime", Q_irand( 1200, 2800 ) );
				TIMER_Set( NPC, "flee", -level.time );
				newSquadState = SQUAD_COVER;
				break;
			case SQUAD_TRANSITION://was heading for a combat point
				TIMER_Set( NPC, "hideTime", Q_irand( 800, 2000 ) );
				break;
			case SQUAD_SCOUT://was running after player
				break;
			default:
				break;
			}
			AI_GroupUpdateSquadstates( NPCInfo->group, NPC, newSquadState );
			NPC_ReachedGoal();
			//don't attack right away
			TIMER_Set( NPC, "attackDelay", Q_irand( 250, 500 ) );	//FIXME: Slant for difficulty levels
			//don't do something else just yet

			// THIS IS THE ONE TRUE PLACE WHERE ROAM TIME IS SET
			TIMER_Set( NPC, "roamTime", Q_irand( 3000, 5000 ) );

			// we're somewhere new: the brain decides whether it's worth holding
			TIMER_Remove( NPC, "coverCache" );
			AI_Brain_Interrupt( NPC );
			return;
		}

		//keep going, hold of roamTimer until we get there
		TIMER_Set( NPC, "roamTime", Q_irand( 4000, 6000 ) );
	}
}

void ST_ResolveBlockedShot( int hit )
{
	int	stuckTime;
	//figure out how long we intend to stand here, max
	if ( TIMER_Get( NPC, "roamTime" ) > TIMER_Get( NPC, "stick" ) )
	{
		stuckTime = TIMER_Get( NPC, "roamTime" )-level.time;
	}
	else
	{
		stuckTime = TIMER_Get( NPC, "stick" )-level.time;
	}

	if ( TIMER_Done( NPC, "duck" ) )
	{//we're not ducking
		if ( AI_GroupContainsEntNum( NPCInfo->group, hit ) )
		{
			gentity_t *member = &g_entities[hit];
			if ( TIMER_Done( member, "duck" ) )
			{//they aren't ducking
				if ( TIMER_Done( member, "stand" ) )
				{//they're not being forced to stand
					//tell them to duck at least as long as I'm not moving
					TIMER_Set( member, "duck", stuckTime );	// tell my friend to duck so I can shoot over his head
					return;
				}
			}
		}
	}
	else
	{//maybe we should stand
		if ( TIMER_Done( NPC, "stand" ) )
		{//stand for as long as we'll be here
			TIMER_Set( NPC, "stand", stuckTime );
			return;
		}
	}
	//Hmm, can't resolve this by telling them to duck or telling me to stand
	//We need to doMove — or at least try stepping sideways to find a clear angle.
	if ( NPC->enemy && TIMER_Done( NPC, "angleSearchDebounce" ) )
	{
		TIMER_Set( NPC, "angleSearchDebounce", Q_irand( 800, 1500 ) );
		vec3_t right;
		AngleVectors( NPC->client->ps.viewangles, NULL, right, NULL );
		for ( int side = -1; side <= 1; side += 2 )
		{
			vec3_t muzzle, targ;
			CalcEntitySpot( NPC, SPOT_WEAPON, muzzle );
			VectorMA( muzzle, side * 64.0f, right, muzzle );
			CalcEntitySpot( NPC->enemy, SPOT_CHEST, targ );
			trace_t tr;
			gi.trace( &tr, muzzle, vec3_origin, vec3_origin, targ,
			          NPC->s.number, MASK_SHOT, (EG2_Collision)0, 0 );
			if ( tr.entityNum == NPC->enemy->s.number )
			{
				int strafeTime = Q_irand( 300, 700 );
				TIMER_Set( NPC, side < 0 ? "strafeLeft" : "strafeRight", strafeTime );
				// Extend the search debounce to cover the strafe plus a 1–2s hold,
				// so NPCs don't immediately re-strafe as soon as they stop moving.
				TIMER_Set( NPC, "angleSearchDebounce", strafeTime + Q_irand( 1000, 2000 ) );
				return;
			}
		}
	}
	TIMER_Set( NPC, "roamTime", -1 );
	TIMER_Set( NPC, "stick", -1 );
	TIMER_Set( NPC, "duck", -1 );
	if ( TIMER_Done( NPC, "blockedShotDebounce" ) )
	{//re-rolling attackDelay every think starved a blocked NPC of even its suppression fire
	//forever. This runs before the fire gate in the same think, so leave a 1s window after
	//each delay where it can actually shoot.
		int delay = Q_irand( 1000, 3000 );
		TIMER_Set( NPC, "attackDelay", delay );
		TIMER_Set( NPC, "blockedShotDebounce", delay + 1000 );
	}
}

/*
-------------------------
ST_CheckFireState
-------------------------
*/

static void ST_CheckFireState( void )
{
	if ( enemyCS )
	{//if have a clear shot, always try
		return;
	}

	if ( NPCInfo->squadState == SQUAD_RETREAT || NPCInfo->squadState == SQUAD_TRANSITION || NPCInfo->squadState == SQUAD_SCOUT )
	{//runners never try to fire at the last pos
		return;
	}

	if ( !VectorCompare( NPC->client->ps.velocity, vec3_origin ) )
	{//if moving at all, don't do this
		return;
	}

	//See if we should continue to fire on their last position
	//!TIMER_Done( NPC, "stick" ) ||
	const qboolean suppressing = (qboolean)!TIMER_Done( NPC, "suppressFire" );//the brain told us to lay down covering fire
	if ( !hitAlly //we're not going to hit an ally
		&& enemyInFOV //enemy is in our FOV //FIXME: or we don't have a clear LOS?
		&& NPCInfo->enemyLastSeenTime > 0 //we've seen the enemy
		&& ( suppressing
			|| ( NPCInfo->group //have a group
				&& (NPCInfo->group->numState[SQUAD_RETREAT]>0||NPCInfo->group->numState[SQUAD_TRANSITION]>0||NPCInfo->group->numState[SQUAD_SCOUT]>0) ) ) )//laying down covering fire
	{
		if ( level.time - NPCInfo->enemyLastSeenTime < 10000 &&//we have seem the enemy in the last 10 seconds
			(!NPCInfo->group || level.time - NPCInfo->group->lastSeenEnemyTime < 10000 ))//we are not in a group or the group has seen the enemy in the last 10 seconds
		{
			if ( !Q_irand( 0, suppressing ? 2 : 10 ) )
			{
				//Fire on the last known position
				vec3_t	muzzle, dir, angles;
				qboolean tooClose = qfalse;
				qboolean tooFar = qfalse;

				CalcEntitySpot( NPC, SPOT_HEAD, muzzle );
				if ( VectorCompare( impactPos, vec3_origin ) )
				{//never checked ShotEntity this frame, so must do a trace...
					trace_t tr;
					//vec3_t	mins = {-2,-2,-2}, maxs = {2,2,2};
					vec3_t	forward, end;
					AngleVectors( NPC->client->ps.viewangles, forward, NULL, NULL );
					VectorMA( muzzle, 8192, forward, end );
					gi.trace( &tr, muzzle, vec3_origin, vec3_origin, end, NPC->s.number, MASK_SHOT, (EG2_Collision)0, 0 );
					VectorCopy( tr.endpos, impactPos );
				}

				//see if impact would be too close to me
				float distThreshold = 16384/*128*128*/;//default
				switch ( NPC->s.weapon )
				{
				case WP_ROCKET_LAUNCHER:
				case WP_FLECHETTE:
				case WP_THERMAL:
				case WP_TRIP_MINE:
				case WP_DET_PACK:
					distThreshold = 65536/*256*256*/;
					break;
				case WP_REPEATER:
					if ( NPCInfo->scriptFlags&SCF_ALT_FIRE )
					{
						distThreshold = 65536/*256*256*/;
					}
					break;
				case WP_CONCUSSION:
					if ( !(NPCInfo->scriptFlags&SCF_ALT_FIRE) )
					{
						distThreshold = 65536/*256*256*/;
					}
					break;
				default:
					break;
				}

				float dist = DistanceSquared( impactPos, muzzle );

				if ( dist < distThreshold )
				{//impact would be too close to me
					tooClose = qtrue;
				}
				else if ( level.time - NPCInfo->enemyLastSeenTime > 5000 ||
					(NPCInfo->group && level.time - NPCInfo->group->lastSeenEnemyTime > 5000 ))
				{//we've haven't seen them in the last 5 seconds
					//see if it's too far from where he is
					distThreshold = 65536/*256*256*/;//default
					switch ( NPC->s.weapon )
					{
					case WP_ROCKET_LAUNCHER:
					case WP_FLECHETTE:
					case WP_THERMAL:
					case WP_TRIP_MINE:
					case WP_DET_PACK:
						distThreshold = 262144/*512*512*/;
						break;
					case WP_REPEATER:
						if ( NPCInfo->scriptFlags&SCF_ALT_FIRE )
						{
							distThreshold = 262144/*512*512*/;
						}
						break;
					case WP_CONCUSSION:
						if ( !(NPCInfo->scriptFlags&SCF_ALT_FIRE) )
						{
							distThreshold = 262144/*512*512*/;
						}
						break;
					default:
						break;
					}
					dist = DistanceSquared( impactPos, NPCInfo->enemyLastSeenLocation );
					if ( dist > distThreshold )
					{//impact would be too far from enemy
						tooFar = qtrue;
					}
				}

				if ( !tooClose && !tooFar )
				{//okay too shoot at last pos
					VectorSubtract( NPCInfo->enemyLastSeenLocation, muzzle, dir );
					VectorNormalize( dir );
					vectoangles( dir, angles );

					NPCInfo->desiredYaw		= angles[YAW];
					NPCInfo->desiredPitch	= angles[PITCH];

					shoot = qtrue;
					faceEnemy = qfalse;
					//AI_GroupUpdateSquadstates( NPCInfo->group, NPC, SQUAD_STAND_AND_SHOOT );
					return;
				}
			}
		}
	}
}

void ST_TrackEnemy( gentity_t *self, vec3_t enemyPos )
{
	//clear timers
	TIMER_Set( self, "attackDelay", Q_irand( 1000, 2000 ) );
	TIMER_Set( self, "stick", Q_irand( 500, 1500 ) );
	TIMER_Set( self, "stand", -1 );
	//leave my combat point
	NPC_FreeCombatPoint( self->NPC->combatPoint );
	//go after his last seen pos
	NPC_SetMoveGoal( self, enemyPos, 100.0f, qfalse );
	if (Q_irand(0,3)==0)
	{
		NPCInfo->aiFlags |= NPCAI_STOP_AT_LOS;
	}
}

// Scan 8 directions at waist height for a geometry position the enemy cannot see.
// Checks squad spacing (100 units) and enemy LOS. Writes best position to outPos.
// Returns qtrue if a usable position was found. Requires NPC/NPC->enemy globals.
qboolean ST_FindGeoCover( vec3_t outPos )
{
	if ( !NPC || !NPC->enemy )
		return qfalse;

	vec3_t waist;
	VectorCopy( NPC->currentOrigin, waist );
	waist[2] += 24.0f;

	// Use eye height for LOS — more accurate than feet origin.
	vec3_t playerEye;
	VectorCopy( NPC->enemy->currentOrigin, playerEye );
	if ( NPC->enemy->client )
		playerEye[2] += NPC->enemy->client->ps.viewheight;

	// Pre-compute direction toward enemy so we can reject cover that requires moving toward them.
	vec3_t toEnemy;
	VectorSubtract( NPC->enemy->currentOrigin, NPC->currentOrigin, toEnemy );
	VectorNormalize( toEnemy );

	float   bestScore = -1.0f;
	VectorClear( outPos );

	for ( int d = 0; d < 8; d++ )
	{
		vec3_t scanAngles = { 0, d * 45.0f, 0 };
		vec3_t dir;
		AngleVectors( scanAngles, dir, NULL, NULL );

		vec3_t end;
		VectorMA( waist, 300.0f, dir, end );

		trace_t tr;
		gi.trace( &tr, waist, vec3_origin, vec3_origin, end,
		          NPC->s.number, NPC->clipmask, (EG2_Collision)0, 0 );

		if ( tr.fraction >= 1.0f || tr.startsolid )
			continue;

		vec3_t candidate;
		VectorMA( tr.endpos, -32.0f, dir, candidate );
		candidate[2] = NPC->currentOrigin[2];

		// Reject if this position is roughly in the direction of the enemy — would cause the NPC
		// to path through or toward the player to reach it.
		vec3_t toCandidate;
		VectorSubtract( candidate, NPC->currentOrigin, toCandidate );
		VectorNormalize( toCandidate );
		if ( DotProduct( toCandidate, toEnemy ) > 0.5f )
			continue;

		// Floor all the way there: across a shaft or a pit the waist trace hits the far wall, and the
		// spot in front of it is mid-air (they walked straight off the ledge to reach it)
		if ( !NPC_GroundAlongPath( NPC, NPC->currentOrigin, candidate ) )
			continue;

		// Spacing: skip if a squad member is already within 100 units.
		bool tooClose = false;
		if ( NPCInfo->group )
		{
			for ( int m = 0; m < NPCInfo->group->numGroup && !tooClose; m++ )
			{
				gentity_t *buddy = &g_entities[ NPCInfo->group->member[m].number ];
				if ( buddy == NPC ) continue;
				if ( DistanceSquared( buddy->currentOrigin, candidate ) < 100.0f*100.0f )
					tooClose = true;
			}
		}
		if ( tooClose ) continue;

		// Cover: check solid world geometry only (not entity bodies) from the player's eye, to where
		// our crouched head would be (as ST_SpotHiddenFromEnemy does) - testing the feet counted a
		// knee-high crate as cover.
		vec3_t candidateEye;
		VectorCopy( candidate, candidateEye );
		candidateEye[2] += 24.0f;
		trace_t losTrace;
		gi.trace( &losTrace, playerEye, vec3_origin, vec3_origin, candidateEye,
		          NPC->enemy->s.number, CONTENTS_SOLID, (EG2_Collision)0, 0 );
		if ( losTrace.fraction >= 1.0f )
			continue;

		// Score: prefer positions far from the enemy and reasonably close to us.
		float distFromEnemy = Distance( candidate, NPC->enemy->currentOrigin );
		float distToUs      = Distance( NPC->currentOrigin, candidate );
		if ( distToUs < 64.0f )
		{//that's where we already are
			continue;
		}
		float score         = distFromEnemy - distToUs * 0.5f;
		if ( score > bestScore )
		{
			bestScore = score;
			VectorCopy( candidate, outPos );
		}
	}

	return (bestScore > 0.0f) ? qtrue : qfalse;
}

/*
-------------------------
ST_PrimaryGunFor

  The gun to go back to after lobbing a thermal sidearm. WP_NONE if the thermal is all
  they've got (Gran, grenadiers who ran dry).
-------------------------
*/
int ST_PrimaryGunFor( gentity_t *ent )
{
	static const int guns[] = { WP_REPEATER, WP_Z6_ROTARY, WP_BLASTER, WP_E5_CARBINE, WP_DC15A_RIFLE, WP_DC15S_CARBINE,
		WP_BOWCASTER, WP_DISRUPTOR, WP_FLECHETTE, WP_CONCUSSION, WP_ROCKET_LAUNCHER, WP_DEMP2, WP_BLASTER_PISTOL, WP_BRYAR_PISTOL };
	for ( size_t i = 0; i < sizeof( guns ) / sizeof( guns[0] ); i++ )
	{
		if ( ent->client->ps.weapons[guns[i]] )
		{
			return guns[i];
		}
	}
	return WP_NONE;
}

/*
-------------------------
AI_DissolveGroup

  Nobody in the squad has seen the enemy for a while: everyone forgets them and heads
  off to search where they were last known to be. The squad itself stays together
  (AI_SquadUpdate calls this and keeps the group).
-------------------------
*/
void AI_DissolveGroup( AIGroupInfo_t *group )
{
	gentity_t	*member;
	int			i;

	if ( !group->enemy )
	{
		return;
	}

	SaveNPCGlobals();

	group->enemy->waypoint = NAV::GetNearestNode( group->enemy );
	for ( i = 0; i < group->numGroup; i++ )
	{
		member = &g_entities[group->member[i].number];
		SetNPCGlobals( member );
		AI_Brain_Reset( NPC );
		if ( i == 0 )
		{
			ST_Speech( NPC, SPEECH_LOST, 0.0f );
		}
		if ( Q3_TaskIDPending( NPC, TID_MOVE_NAV ) )
		{//running somewhere that a script requires us to go, don't break from that
			continue;
		}
		if ( !(NPCInfo->scriptFlags&SCF_CHASE_ENEMIES) )
		{//not allowed to doMove on my own
			continue;
		}
		G_ClearEnemy( NPC );
		NPC->waypoint = NAV::GetNearestNode( NPC );
		if ( NPC->waypoint == WAYPOINT_NONE )
		{
			NPCInfo->behaviorState = BS_DEFAULT;//BS_PATROL;
		}
		else if ( group->enemy->waypoint == WAYPOINT_NONE || (NAV::EstimateCostToGoal( NPC->waypoint, group->enemy->waypoint ) >= Q3_INFINITE) )
		{
			NPC_BSSearchStart( NPC->waypoint, BS_SEARCH );
		}
		else
		{
			NPC_BSSearchStart( group->enemy->waypoint, BS_SEARCH );
		}
	}
	group->enemy = NULL;

	RestoreNPCGlobals();
}

/*
-------------------------
ST_Commander

  Make decisions about who should go where, etc.

FIXME: leader (group-decision-making) AI?
FIXME: need alternate routes!
FIXME: more group voice interaction
FIXME: work in pairs?

-------------------------
*/
void ST_Commander( void )
{
	AIGroupInfo_t	*group = NPCInfo->group;

	group->processed = qtrue;

	if ( group->enemy == NULL || group->enemy->client == NULL )
	{//hmm, no enemy...?!
		return;
	}

	//FIXME: have this group commander check the enemy group (if any) and see if they have
	//		superior numbers.  If they do, fall back rather than advance.  If you have
	//		superior numbers, advance on them.
	//FIXME: find the group commander and have him occasionally give orders when there is speech
	//FIXME: start fleeing when only a couple of you vs. a lightsaber, possibly give up if the only one left

	SaveNPCGlobals();

	//NOTE: the three-minute "lost them, go search" dissolve lives in AI_DissolveGroup now,
	//called from the group refresh -- it never ran from here because members drop their group
	//pointer after 7 seconds without seeing the enemy, so no commander was ever processed.

	if ( /*!runner &&*/ group->lastSeenEnemyTime > level.time - 32000 && group->lastSeenEnemyTime < level.time - 30000 )
	{//no-one has seen the enemy for 30 seconds// and no-one is running after him
		if ( group->commander && !Q_irand( 0, 1 ) )
		{
			ST_Speech( group->commander, SPEECH_ESCAPING, 0.0f );
		}
		else
		{
			ST_Speech( NPC, SPEECH_ESCAPING, 0.0f );
		}
		//don't say this again
		NPCInfo->blockedSpeechDebounceTime = level.time + 3000;
	}

	// The leader's nerve tier changed: they say so (steadier -> push them, shakier -> take cover).
	// Last-announced tier per squad slot isn't saved; after a load the first change just re-announces.
	if ( group->commander && group->commander->NPC )
	{
		static int s_announcedTier[MAX_FRAME_GROUPS] = { 0 };
		static int s_announcedFormed[MAX_FRAME_GROUPS] = { 0 };
		const int slot = (int)( group - level.groups );
		const int newTier = AI_NerveTier( group->commander );//NT_STEADY 0 .. NT_BROKEN 3
		if ( slot >= 0 && slot < MAX_FRAME_GROUPS && s_announcedFormed[slot] != group->formedTime )
		{//a new squad in this slot: start from where its leader is now, don't announce a change it never had
			s_announcedFormed[slot] = group->formedTime;
			s_announcedTier[slot] = newTier;
		}
		if ( slot >= 0 && slot < MAX_FRAME_GROUPS && newTier != s_announcedTier[slot] )
		{
			if ( d_aiDebug->integer )
			{
				gi.Printf( "NERVE: group %i commander tier %s -> %s (nerve %i, members %i)\n",
					slot, AI_NerveTierName( s_announcedTier[slot] ), AI_NerveTierName( newTier ),
					AI_NerveEffective( group->commander ), group->numGroup );
			}
			if ( newTier < s_announcedTier[slot] )
			{//steadier
				ST_Speech( group->commander, newTier == NT_STEADY ? SPEECH_OUTFLANK : SPEECH_CHASE, 0.3f );
			}
			else
			{//shakier
				ST_Speech( group->commander, newTier == NT_BROKEN ? SPEECH_ESCAPING : SPEECH_COVER, 0.3f );
			}
			s_announcedTier[slot] = newTier;
		}
	}

	//the per-member combat-point assignment that used to live here is each member's own
	//decision now (AI_Brain_Think, called from NPC_BSST_Attack); the squad only tracks who's
	//moving and who wants covering fire (AI_SquadUpdate)

	RestoreNPCGlobals();
	return;
}

extern void G_Knockdown( gentity_t *self, gentity_t *attacker, const vec3_t pushDir, float strength, qboolean breakSaberLock );
void Noghri_StickTrace( gentity_t* self )
{
	if ( !self->ghoul2.size()
		|| self->weaponModel[0] <= 0 )
	{
		return;
	}

	int			boltIndex = gi.G2API_AddBolt(&self->ghoul2[self->weaponModel[0]], "*weapon", qfalse);
	if ( boltIndex != -1 )
	{
		int curTime = (cg.time?cg.time:level.time);
		qboolean hit = qfalse;
		int	lastHit = ENTITYNUM_NONE;
		for ( int time = curTime-25; time <= curTime+25&&!hit; time += 25 )
		{
			mdxaBone_t	boltMatrix;
			vec3_t		tip, dir, base, angles={0,self->currentAngles[YAW],0};
			vec3_t		mins={-2,-2,-2},maxs={2,2,2};
			trace_t		trace;

			gi.G2API_GetBoltMatrix(self->ghoul2, self->weaponModel[0],
						boltIndex,
						&boltMatrix, angles, self->currentOrigin, time,
						NULL, self->s.modelScale );
			gi.G2API_GiveMeVectorFromMatrix( boltMatrix, ORIGIN, base );
			gi.G2API_GiveMeVectorFromMatrix( boltMatrix, POSITIVE_Y, dir );
			VectorMA( base, 48, dir, tip );
	#ifndef FINAL_BUILD
			if ( d_saberCombat->integer > 1 )
			{
				G_DebugLine(base, tip, FRAMETIME, 0x000000ff, qtrue);
			}
	#endif
			gi.trace( &trace, base, mins, maxs, tip, self->s.number, MASK_SHOT, G2_RETURNONHIT, 10 );
			if ( trace.fraction < 1.0f && trace.entityNum != lastHit )
			{//hit something
				gentity_t *traceEnt = &g_entities[trace.entityNum];
				extern qboolean G_MeleeSwingHit( gentity_t *attacker, gentity_t *target );
				if ( traceEnt->takedamage
					&& (!traceEnt->client || traceEnt == self->enemy || traceEnt->client->NPC_class != self->client->NPC_class)
					&& G_MeleeSwingHit( self, traceEnt ) )
				{//smack (once per target per swing, G_MeleeSwingHit)
					int dmg = Q_irand( 12, 20 );//FIXME: base on skill!
					G_Sound( traceEnt, G_SoundIndex( va( "sound/weapons/tusken_staff/stickhit%d.wav", Q_irand( 1, 4 ) ) ) );
					G_Damage( traceEnt, self, self, vec3_origin, trace.endpos, dmg, DAMAGE_NO_KNOCKBACK, MOD_MELEE );
					if ( traceEnt->health > 0 && dmg > 17 )
					{//do pain on enemy
						G_Knockdown( traceEnt, self, dir, 300, qtrue );
					}
					lastHit = trace.entityNum;
					hit = qtrue;
				}
			}
		}
	}
}
/*
-------------------------
NPC_BSST_Attack
-------------------------
*/

void NPC_BSST_Attack( void )
{
	//Don't do anything if we're hurt
	if ( NPC->painDebounceTime > level.time )
	{
		NPC_UpdateAngles( qtrue, qtrue );
		return;
	}

	//NPC_CheckEnemy( qtrue, qfalse );
	//If we don't have an enemy, just idle
	if ( NPC_CheckEnemyExt() == qfalse )//!NPC->enemy )//
	{
		if( NPC->client->playerTeam == TEAM_PLAYER )
		{
			NPC_BSPatrol();
		}
		else
		{
			NPC_BSST_Patrol();//FIXME: or patrol?
		}
		return;
	}

	//FIXME: put some sort of delay into the guys depending on how they saw you...?

	//Get our group info
	if ( TIMER_Done( NPC, "interrogating" ) )
	{
		AI_SquadJoin( NPC );
		//On first contact this engagement, alert nearby allies to the enemy
		if ( NPC->enemy && TIMER_Done( NPC, "firstContactAlert" ) )
		{
			G_AlertTeam( NPC, NPC->enemy, 1024, 512 );
			TIMER_Set( NPC, "firstContactAlert", Q_irand( 20000, 30000 ) );
		}
	}

	if ( NPCInfo->group )
	{//I belong to a squad of guys - we should *always* have a group
		if ( !NPCInfo->group->processed )
		{//I'm the first ent in my group, I'll make the command decisions
#if	AI_TIMERS
			int	startTime = GetTime(0);
#endif//	AI_TIMERS
			ST_Commander();
#if	AI_TIMERS
			int commTime = GetTime ( startTime );
			if ( commTime > 20 )
			{
				gi.Printf( S_COLOR_RED"ERROR: Commander time: %d\n", commTime );
			}
			else if ( commTime > 10 )
			{
				gi.Printf( S_COLOR_YELLOW"WARNING: Commander time: %d\n", commTime );
			}
			else if ( commTime > 2 )
			{
				gi.Printf( S_COLOR_GREEN"Commander time: %d\n", commTime );
			}
#endif//	AI_TIMERS
		}
	}
	else if ( TIMER_Done( NPC, "flee" ) && NPC_CheckForDanger( NPC_CheckAlertEvents( qtrue, qtrue, -1, qfalse, AEL_DANGER ) ) )
	{//not already fleeing, and going to run
		ST_Speech( NPC, SPEECH_COVER, 0 );
		NPC_UpdateAngles( qtrue, qtrue );
		return;
	}

	if ( !NPC->enemy )
	{//WTF?  somehow we lost our enemy?
		NPC_BSST_Patrol();//FIXME: or patrol?
		return;
	}

	// now and then, see if someone else on the enemy team is the better target (vanilla only
	// ever re-picked on death, so a squad that opened on the player ignored the allies shooting it)
	if ( TIMER_Done( NPC, "retargetCheck" ) )
	{
		TIMER_Set( NPC, "retargetCheck", Q_irand( 2000, 4000 ) );
		NPC_CheckRetarget();
	}

	if (NPCInfo->goalEntity && NPCInfo->goalEntity!=NPC->enemy)
	{
        NPCInfo->goalEntity = UpdateGoal();
	}


	enemyLOS = enemyCS = enemyInFOV = qfalse;
	doMove = qtrue;
	faceEnemy = qfalse;
	shoot = qfalse;
	hitAlly = qfalse;
	VectorClear( impactPos );
	enemyDist = DistanceSquared( NPC->currentOrigin, NPC->enemy->currentOrigin );

	vec3_t	enemyDir, shootDir;
	VectorSubtract( NPC->enemy->currentOrigin, NPC->currentOrigin, enemyDir );
	VectorNormalize( enemyDir );
	AngleVectors( NPC->client->ps.viewangles, shootDir, NULL, NULL );
	float dot = DotProduct( enemyDir, shootDir );
	if ( dot > 0.5f ||( enemyDist * (1.0f-dot)) < 10000 )
	{//enemy is in front of me or they're very close and not behind me
		enemyInFOV = qtrue;
	}

	if ( enemyDist < MIN_ROCKET_DIST_SQUARED )//128
	{//enemy within 128
		if ( (NPC->client->ps.weapon == WP_FLECHETTE || NPC->client->ps.weapon == WP_REPEATER) &&
			(NPCInfo->scriptFlags & SCF_ALT_FIRE) )
		{//shooting an explosive, but enemy too close, switch to primary fire
			NPCInfo->scriptFlags &= ~SCF_ALT_FIRE;
			//JKEnhanced: remember it, so they go back to the explosive once there's room again
			//(vanilla FIXME: "we can never go back to alt-fire this way")
			TIMER_Set( NPC, "altFireSuspended", Q3_INFINITE );
		}
	}
	else if ( enemyDist > 65536 )//256 squared
	{
		if ( (NPC->client->ps.weapon == WP_FLECHETTE || NPC->client->ps.weapon == WP_REPEATER)
			&& TIMER_Exists( NPC, "altFireSuspended" ) )
		{//they've backed off: back to the explosive alt-fire we dropped up close
			TIMER_Remove( NPC, "altFireSuspended" );
			NPCInfo->scriptFlags |= SCF_ALT_FIRE;
			NPC_ChangeWeapon( NPC->client->ps.weapon );
		}
		if ( NPC->client->ps.weapon == WP_DISRUPTOR || NPC->client->ps.weapon == WP_CYCLER_RIFLE )
		{//sniping...
			if ( !(NPCInfo->scriptFlags&SCF_ALT_FIRE) )
			{//use primary fire
				NPCInfo->scriptFlags |= SCF_ALT_FIRE;
				//reset fire-timing variables
				NPC_ChangeWeapon( NPC->client->ps.weapon );
				NPC_UpdateAngles( qtrue, qtrue );
				return;
			}
		}
	}

	//can we see our target?
	if ( NPC_ClearLOS( NPC->enemy ) )
	{
		AI_GroupUpdateEnemyLastSeen( NPCInfo->group, NPC->enemy->currentOrigin );
		NPCInfo->enemyLastSeenTime = level.time;
		enemyLOS = qtrue;

		if ( NPC->client->ps.weapon == WP_NONE )
		{
			enemyCS = qfalse;//not true, but should stop us from firing
			NPC_AimAdjust( -1 );//adjust aim worse longer we have no weapon
		}
		else
		{//can we shoot our target?
			if ( enemyDist < MIN_ROCKET_DIST_SQUARED
				&& ( NPC->client->ps.weapon == WP_ROCKET_LAUNCHER
					|| (NPC->client->ps.weapon == WP_CONCUSSION && !(NPCInfo->scriptFlags&SCF_ALT_FIRE))
					|| (NPC->client->ps.weapon == WP_FLECHETTE && (NPCInfo->scriptFlags&SCF_ALT_FIRE)) ) )
			{//point blank with an explosive: never (it used to be allowed once we'd stood still 5 s)
				enemyCS = qfalse;//not true, but should stop us from firing
				hitAlly = qtrue;//us!  (also keeps the suppress-fire path from pulling the trigger)
			}
			else if ( enemyInFOV )
			{//if enemy is FOV, go ahead and check for shooting
				int hit = NPC_ShotEntity( NPC->enemy, impactPos );
				dbgShotHit = hit;
				gentity_t *hitEnt = &g_entities[hit];

				if ( hit == NPC->enemy->s.number
					|| ( hitEnt && hitEnt->client && hitEnt->client->playerTeam == NPC->client->enemyTeam )
					|| ( hitEnt && hitEnt->takedamage && ((hitEnt->svFlags&SVF_GLASS_BRUSH)||hitEnt->health < 40||NPC->s.weapon == WP_EMPLACED_GUN) ) )
				{//can hit enemy or enemy ally or will hit glass or other minor breakable (or in emplaced gun), so shoot anyway
					enemyCS = qtrue;
					NPC_AimAdjust( 2 );//adjust aim better longer we have clear shot at enemy
					VectorCopy( NPC->enemy->currentOrigin, NPCInfo->enemyLastSeenLocation );
				}
				else
				{//Hmm, have to get around this bastard
					NPC_AimAdjust( 1 );//adjust aim better longer we can see enemy
					ST_ResolveBlockedShot( hit );
					if ( hitEnt && hitEnt->client && hitEnt->client->playerTeam == NPC->client->playerTeam )
					{//would hit an ally, don't fire!!!
						hitAlly = qtrue;
					}
					else
					{//Check and see where our shot *would* hit... if it's not close to the enemy (within 256?), then don't fire
					}
				}
			}
			else
			{
				enemyCS = qfalse;//not true, but should stop us from firing
			}
		}
	}
	else if ( gi.inPVS( NPC->enemy->currentOrigin, NPC->currentOrigin ) )
	{
		NPCInfo->enemyLastSeenTime = level.time;
		faceEnemy = qtrue;
		NPC_AimAdjust( -1 );//adjust aim worse longer we cannot see enemy
	}

	if ( NPC->client->ps.weapon == WP_NONE )
	{
		faceEnemy = qfalse;
		shoot = qfalse;
	}
	else
	{
		if ( enemyLOS )
		{//FIXME: no need to face enemy if we're moving to some other goal and he's too far away to shoot?
			faceEnemy = qtrue;
		}
		if ( enemyCS )
		{
			shoot = qtrue;
		}
		else if ( enemyLOS && !hitAlly
			&& level.time - NPCInfo->enemyLastSeenTime < 3000
			&& enemyDist < (450*450) )
		{//have LOS but no clean shot angle (off-axis while chasing) — suppression fire
			if ( !Q_irand( 0, 1 ) )
			{
				shoot = qtrue;
			}
		}
	}

	// Class flavour: snipers lead/miss and hide, grenadiers go to fists up close, melee
	// fighters strike by reach instead of line of fire (AI_FireModules.cpp)
	AI_Brain_ProfileFor( NPC );
	ST_ClassFireModule( enemyLOS, enemyInFOV, &enemyCS, &shoot, enemyDist );

	// Someone with a lit saber in reach: back away firing, run, or use the rifle butt (AI_Engage.cpp).
	// Anything but GR_NONE / GR_RUN owns this think's movement, so the brain sits it out.
	const int reach = AI_EngageGunnerReach( NPC, enemyLOS, enemyCS, enemyDist );
	const qboolean reachOwns = (qboolean)( reach != GR_NONE && reach != GR_RUN );

	// What to do about all that: the brain scores its options and sets goals / timers;
	// everything below executes whatever it picked.
	if ( !reachOwns )
	{
		AI_Brain_Think( NPC, enemyLOS, enemyCS, enemyInFOV, hitAlly, enemyDist );
	}

	// Cornered: no cover available — hold position and fight aggressively.
	if ( !TIMER_Done( NPC, "cornered" ) )
	{
		faceEnemy = qtrue;
		doMove = qfalse;
	}

	//Check for movement to take care of
	ST_CheckMoveState();

	//See if we should override shooting decision with any special considerations
	ST_CheckFireState();

	// Thermal sidearm: a gunner who also carries thermals swaps to one now and then, lobs it,
	// and swaps back. "thermalThrown" is set by the thermal fire code when a grenade actually
	// leaves the hand -- it used to be flagged at the swap, so any interruption (blocked lob,
	// fire debounce, pain) meant switching back with nothing thrown and never trying again.
	// NPCs whose primary IS the thermal (grenadiers, Gran) never set the swap timer and just
	// throw through the normal fire path.
	if ( NPC->client->ps.weapon == WP_THERMAL && TIMER_Exists( NPC, "switchBackWeapon" ) )
	{//swapped to the thermal to throw one
		qboolean thrown = TIMER_Exists( NPC, "thermalThrown" );
		if ( thrown || TIMER_Done( NPC, "switchBackWeapon" ) )
		{//threw it (or gave up waiting): back to the gun
			int gun = ST_PrimaryGunFor( NPC );
			TIMER_Remove( NPC, "switchBackWeapon" );
			TIMER_Remove( NPC, "thermalThrown" );
			if ( gun != WP_NONE )
			{
				NPC_ChangeWeapon( gun );
				if ( thrown )
				{//a gunner carries one grenade: that was it (they won't drop one on death either)
					NPC->client->ps.weapons[WP_THERMAL] = 0;
					NPC->client->ps.ammo[weaponData[WP_THERMAL].ammoIndex] = 0;
				}
			}
			//a real throw earns a long cooldown; a failed attempt gets a short one so they try again soon
			TIMER_Set( NPC, "thermalCooldown", thrown ? Q_irand( 15000, 25000 ) : Q_irand( 3000, 5000 ) );
		}
		else
		{//still holding it: keep trying to throw
			shoot = qtrue;
			faceEnemy = qtrue;
		}
	}

	if ( reachOwns )
	{//face them; a rifle butt keeps the direction it was started in
		faceEnemy = (qboolean)( reach != GR_BUTT );
		if ( reach == GR_BUTT || reach == GR_WINDUP )
		{
			shoot = qfalse;
		}
	}

	if ( faceEnemy )
	{//face the enemy (snipers aim their own way)
		if ( !ST_ClassFaceEnemy( enemyLOS, shoot, enemyDist ) )
		{
			NPC_FaceEnemy( qtrue );
		}
	}

	if ( !(NPCInfo->scriptFlags&SCF_CHASE_ENEMIES) )
	{//not supposed to chase my enemies
		if ( NPCInfo->goalEntity == NPC->enemy )
		{//goal is my entity, so don't doMove
			doMove = qfalse;
		}
	}
	else if ( (NPCInfo->scriptFlags&SCF_NO_GROUPS) && !ST_IsMeleeWeapon( NPC->client->ps.weapon ) )
	{//(a melee fighter keeps chasing even with the enemy in sight)
 		NPCInfo->goalEntity = (enemyLOS)?(0):(NPC->enemy);
	}

	if ( NPC->client->fireDelay && NPC->s.weapon == WP_ROCKET_LAUNCHER )
	{
		doMove = qfalse;
	}

	if ( !ucmd.rightmove && !reachOwns )
	{//only if not already strafing for some strange reason...?
		//NOTE: these are never set here, but can be set in AI_Jedi.cpp for those NPCs who are sort of Stormtrooper/Jedi hybrids
		//NOTE: this stomps navigation movement entirely!
		//FIXME: if enemy behind me and turning to face enemy, don't strafe in that direction, too
		if ( !TIMER_Done( NPC, "strafeLeft" ) )
		{
			/*
			if ( NPCInfo->desiredYaw > NPC->client->ps.viewangles[YAW] + 60 )
			{//we want to turn left, don't apply the strafing
			}
			else
			*/
			{//go ahead and strafe left
				ucmd.rightmove = -127;
				//re-check the duck as we might want to be rolling
				VectorClear( NPC->client->ps.moveDir );
				doMove = qfalse;
			}
		}
		else if ( !TIMER_Done( NPC, "strafeRight" ) )
		{
			/*if ( NPCInfo->desiredYaw < NPC->client->ps.viewangles[YAW] - 60 )
			{//we want to turn right, don't apply the strafing
			}
			else
			*/
			{//go ahead and strafe left
				ucmd.rightmove = 127;
				VectorClear( NPC->client->ps.moveDir );
				doMove = qfalse;
			}
		}
	}

	// Held-cover cycle: alternate ducking behind cover with popping out to shoot.
	// Entered in ST_CheckMoveState when a reached goal genuinely hides us; broken by
	// pain (NPC_ST_Pain), a morale surge, losing the cover angle, or timer expiry.
	if ( NPC->client->NPC_class != CLASS_ASSASSIN_DROID )
	{
		if ( TIMER_Done2( NPC, "coverHold", qtrue ) )
		{//hold ended (expired or broken) — let the brain pick the next thing
			if ( NPCInfo->squadState == SQUAD_COVER )
			{//don't touch timers if we weren't actually holding (e.g. pain clears coverHold unconditionally)
				AI_GroupUpdateSquadstates( NPCInfo->group, NPC, SQUAD_STAND_AND_SHOOT );
				TIMER_Set( NPC, "duck", -1 );
				AI_Brain_Interrupt( NPC );
			}
		}
		else if ( !TIMER_Done( NPC, "coverHold" ) )
		{
			if ( AI_NerveEffective( NPC ) >= 70 )
			{//nerve surged — break cover and push (cleanup happens above next frame)
				TIMER_Set( NPC, "coverHold", -1 );
			}
			else
			{
				if ( TIMER_Done( NPC, "duck" ) && TIMER_Done( NPC, "coverPop" ) )
				{//pop-out phase over — drop back behind cover and schedule the next peek
					const int duckTime = Q_irand( 1200, 2500 );
					TIMER_Set( NPC, "duck", duckTime );
					TIMER_Set( NPC, "coverPop", duckTime + Q_irand( 800, 1800 ) );
				}
				if ( !TIMER_Done( NPC, "duck" ) && TIMER_Done( NPC, "coverCheck" ) )
				{//while ducked, make sure this is still actually cover
					TIMER_Set( NPC, "coverCheck", 1000 );
					if ( !ST_SpotHiddenFromEnemy() )
					{//enemy found an angle on us — abandon the hold
						TIMER_Set( NPC, "coverHold", -1 );
					}
				}
				doMove = qfalse;	// hold this spot
			}
		}
	}

	if ( NPC->client->ps.legsAnim == BOTH_GUARD_LOOKAROUND1 )
	{//don't doMove when doing silly look around thing
		doMove = qfalse;
	}
	if ( reachOwns )
	{//no goal to walk to: AI_EngageGunnerStep does the backing away
		doMove = qfalse;
		AI_EngageGunnerStep( NPC, reach );
	}
	if ( doMove )
	{//doMove toward goal
		if ( NPCInfo->goalEntity )//&& ( NPCInfo->goalEntity != NPC->enemy || enemyDist > 10000 ) )//100 squared
		{
			doMove = ST_Move();
			if ( (NPC->client->NPC_class != CLASS_ROCKETTROOPER||NPC->s.weapon!=WP_ROCKET_LAUNCHER||enemyDist<MIN_ROCKET_DIST_SQUARED)//rockettroopers who use rocket launchers turn around and run if you get too close (closer than 128)
				&& ucmd.forwardmove <= -32 )
			{//moving backwards at least 45 degrees
				if ( NPCInfo->goalEntity
					&& DistanceSquared( NPCInfo->goalEntity->currentOrigin, NPC->currentOrigin ) > MIN_TURN_AROUND_DIST_SQ )
				{//don't stop running backwards if your goal is less than 100 away
					if ( TIMER_Done( NPC, "runBackwardsDebounce" ) )
					{//not already waiting for next run backwards
						if ( !TIMER_Exists( NPC, "runningBackwards" ) )
						{//start running backwards
							TIMER_Set( NPC, "runningBackwards", Q_irand( 500, 1000 ) );//Q_irand( 2000, 3500 ) );
						}
						else if ( TIMER_Done2( NPC, "runningBackwards", qtrue ) )
						{//done running backwards
							TIMER_Set( NPC, "runBackwardsDebounce", Q_irand( 3000, 5000 ) );
						}
					}
				}
			}
			else
			{//not running backwards
				//TIMER_Remove( NPC, "runningBackwards" );
			}
		}
		else
		{
			doMove = qfalse;
		}
	}

	if ( !doMove )
	{
		if (NPC->client->NPC_class != CLASS_ASSASSIN_DROID)
		{
			if ( !TIMER_Done( NPC, "duck" ) )
			{
				ucmd.upmove = -127;
			}
		}
		//FIXME: what about leaning?
	}
	else
	{
		if (NPC->client->NPC_class != CLASS_ASSASSIN_DROID)
		{
			int duckRemaining = TIMER_Get( NPC, "duck" ) - level.time;
			if ( duckRemaining > 1000 )
			{//cancel a long duck when repositioning
				TIMER_Set( NPC, "duck", -1 );
			}
			else if ( !TIMER_Done( NPC, "duck" ) )
			{//allow brief crouch-moves during short transitions
				ucmd.upmove = -127;
			}
		}
		else
		{
			TIMER_Set( NPC, "duck", -1 );
		}
	}

	if ( NPC->client->NPC_class == CLASS_REBORN//cultist using a gun
		&& NPCInfo->rank >= RANK_LT_COMM //commando or better
		&& NPC->enemy->s.weapon == WP_SABER )//fighting a saber-user
	{//commando saboteur vs. jedi/reborn
		//see if we need to avoid their saber
		NPC_EvasionSaber();
	}

	if ( doMove && ( !TIMER_Done( NPC, "flee" ) || NPCInfo->aiAction == AA_RETREAT ) )
	{//fleeing or falling back: turn and run instead of backpedalling the whole way (the
	 //backpedal into a slope you can't fit under looked like running in place)
		faceEnemy = qfalse;
	}

	//FIXME: check scf_face_move_dir here?

	if ( !faceEnemy )
	{//we want to face in the dir we're running
		if ( !doMove )
		{//if we haven't moved, we should look in the direction we last looked?
			VectorCopy( NPC->client->ps.viewangles, NPCInfo->lastPathAngles );
		}
		NPCInfo->desiredYaw = NPCInfo->lastPathAngles[YAW];
		NPCInfo->desiredPitch = 0;
		NPC_UpdateAngles( qtrue, qtrue );
		if ( doMove && !TIMER_Done( NPC, "flee" ) )
		{//don't run away and shoot
			shoot = qfalse;
		}
		else if ( shoot && NPC->enemy && !InFOV( NPC->enemy->currentOrigin, NPC, 60, 60 ) )
		{//facing the way we're running (a retreat, a relocate): only fire if they're actually out in
		 //front of us -- this used to let a trooper falling back shoot down the corridor ahead of him
			shoot = qfalse;
		}
	}

	if ( NPCInfo->scriptFlags & SCF_DONT_FIRE )
	{
		shoot = qfalse;
	}

	extern qboolean WP_SaberRules( void );
	if ( WP_SaberRules() )
	{//JKEnhanced stage 6: hold fire while blades cross on the target, fire in the gaps between exchanges
		AI_EngageGunnerFire( NPC, &shoot );
	}
	else if ( NPC->enemy && NPC->enemy->enemy )
	{
		if ( NPC->enemy->s.weapon == WP_SABER && NPC->enemy->enemy->s.weapon == WP_SABER )
		{//don't shoot at an enemy jedi who is fighting another jedi, for fear of injuring one or causing rogue blaster deflections (a la Obi Wan/Vader duel at end of ANH)
			shoot = qfalse;
		}
	}
	if ( NPC->client->NPC_class == CLASS_SABOTEUR && g_saboteurCloakV2->integer )
	{//JKEnhanced: hit-and-fade cycle
		Saboteur_HitAndFade( &shoot );
	}
	else if ( NPC->client->NPC_class == CLASS_SABOTEUR )
	{//V1: Saboteurs can fire while cloaked (see NPC_combat.cpp's cloaked-fire exemption for
	 //CLASS_SABOTEUR), but still need to actually decloak once their "decloakwait" timer
	 //(set in NPC_combat.cpp when they engaged) expires. Nothing else polls this once
	 //combat is ongoing, so try every think tick - Saboteur_Decloak() itself no-ops until
	 //the timer's ready, so this is safe/cheap to call unconditionally.
		if ( TIMER_Done( NPC, "nocloak" ) && !TIMER_Done( NPC, "decloakwait" ) )
		{
			Saboteur_Cloak( NPC );

			// While cloaked, periodically move to a flanking position
			if ( NPC->client->ps.powerups[PW_CLOAKED]
				&& NPC->enemy
				&& TIMER_Done( NPC, "cloakReposition" ) )
			{
				TIMER_Set( NPC, "cloakReposition", Q_irand( 2000, 4000 ) );
				int cpFlags = CP_FLANK | CP_APPROACH_ENEMY | CP_HAS_ROUTE | CP_AVOID_ENEMY;
				vec3_t dummy;
				int cp = NPC_FindCombatPointRetry(
					NPC->currentOrigin,
					NPC->currentOrigin,
					dummy,
					&cpFlags,
					128,
					NPCInfo->lastFailedCombatPoint );
				if ( cp != -1 )
				{
					NPC_SetCombatPoint( cp );
					NPC_SetMoveGoal( NPC, level.combatPoints[cp].origin, 8, qtrue, cp );
				}
				else
				{
					NPC_SetMoveGoal( NPC, NPCInfo->enemyLastSeenLocation, 64, qfalse, -1 );
				}
			}
		}
		Saboteur_Decloak( NPC );
	}

	if ( g_debugNPCFire->integer && NPC->enemy && !NPC->enemy->s.number && NPC->enemy->client )
	{//one line per think: which gate is stopping this NPC from shooting the player
		const gentity_t *pl = NPC->enemy;
		vec3_t tgt;
		CalcEntitySpot( pl, SPOT_CHEST, tgt );
		const float *eye = pl->client->renderInfo.eyePoint;
		float eyeXY = sqrtf( (eye[0]-pl->currentOrigin[0])*(eye[0]-pl->currentOrigin[0]) + (eye[1]-pl->currentOrigin[1])*(eye[1]-pl->currentOrigin[1]) );
		int delayLeft = TIMER_Get( NPC, "attackDelay" ) - level.time;
		gi.Printf( "NPC %d: LOS %d FOV %d CS %d hit %d ally %d eyeXY %.1f tgtZ %.1f delay %d shoot %d dist %.0f\n",
			NPC->s.number, enemyLOS, enemyInFOV, enemyCS, dbgShotHit, hitAlly,
			eyeXY, tgt[2] - pl->currentOrigin[2], delayLeft > 0 ? delayLeft : 0, shoot, sqrtf( enemyDist ) );
	}
	dbgShotHit = -1;

	//FIXME: don't shoot right away!
	if ( NPC->client->fireDelay )
	{
		// Saboteurs can now fire while cloaked - no forced decloak on fire attempts.
		if ( NPC->s.weapon == WP_ROCKET_LAUNCHER
			|| (NPC->s.weapon==WP_CONCUSSION&&!(NPCInfo->scriptFlags&SCF_ALT_FIRE)) )
		{
			if ( !enemyLOS || !enemyCS )
			{//cancel it
				NPC->client->fireDelay = 0;
			}
			else
			{//delay our next attempt
				TIMER_Set( NPC, "attackDelay", Q_irand( 3000, 5000 ) );
			}
		}
	}
	else if ( shoot )
	{//try to shoot if it's time
		// Saboteurs can now fire while cloaked - no forced decloak before firing.
		if ( TIMER_Done( NPC, "attackDelay" ) )
		{
			if( !(NPCInfo->scriptFlags & SCF_FIRE_WEAPON) ) // we've already fired, no need to do it again here
			{
				WeaponThink( qtrue );
				ST_ClassAfterShot();
			}
			//NASTY
			if ( NPC->s.weapon == WP_ROCKET_LAUNCHER )
			{
				if ( (ucmd.buttons&BUTTON_ATTACK)
					&& !doMove
					&& g_spskill->integer > 1
					&& !Q_irand( 0, 3 ) )
				{//every now and then, shoot a homing rocket
					ucmd.buttons &= ~BUTTON_ATTACK;
					ucmd.buttons |= BUTTON_ALT_ATTACK;
					NPC->client->fireDelay = Q_irand( 1000, 2500 );
				}
			}
			else if ( NPC->s.weapon == WP_NOGHRI_STICK
				&& enemyDist < (48*48) )//?
			{
				ucmd.buttons &= ~BUTTON_ATTACK;
				ucmd.buttons |= BUTTON_ALT_ATTACK;
				NPC->client->fireDelay = Q_irand( 1500, 2000 );
			}
		}
	}
	else
	{
		if ( NPC->attackDebounceTime < level.time )
		{
			if ( NPC->client->NPC_class == CLASS_SABOTEUR && !g_saboteurCloakV2->integer )
			{
				Saboteur_Cloak( NPC );
			}
		}
	}
}

// the brain's AA_GRENADE: swap to the thermal; NPC_BSST_Attack's swap-back block (above) takes
// it from there once "thermalThrown" lands or the window runs out
void ST_StartThermalThrow( void )
{
	if ( NPC->client->ps.weapon == WP_THERMAL || !NPC->client->ps.weapons[WP_THERMAL] )
	{
		return;
	}
	NPC_ChangeWeapon( WP_THERMAL );
	//don't sit out the gun's fire debounce with a grenade in hand
	NPC->attackDebounceTime = 0;
	NPCInfo->shotTime = 0;
	TIMER_Remove( NPC, "thermalThrown" );
	TIMER_Set( NPC, "switchBackWeapon", 6000 );
}

extern qboolean G_TuskenAttackAnimDamage( gentity_t *self );
extern void Tusken_StaffTrace( gentity_t *self );
void NPC_BSST_Default( void )
{
	if ( NPC->enemy || NPCInfo->localState != LSTATE_INVESTIGATE || NPC->painDebounceTime > level.time )
	{//a revive kneel cut short (spotted someone, got hit, stopped investigating): stand up
		ST_EndReviveKneel();
	}

	if( NPCInfo->scriptFlags & SCF_FIRE_WEAPON )
	{
		WeaponThink( qtrue );
	}

	if ( NPC->s.weapon == WP_NOGHRI_STICK )
	{
		if ( G_TuskenAttackAnimDamage( NPC ) )
		{
			Noghri_StickTrace( NPC );
		}
	}
	else if ( NPC->s.weapon == WP_TUSKEN_STAFF )
	{
		if ( G_TuskenAttackAnimDamage( NPC ) )
		{
			Tusken_StaffTrace( NPC );
		}
	}

	if( !NPC->enemy )
	{//don't have an enemy, look for one
		NPC_BSST_Patrol();
	}
	else //if ( NPC->enemy )
	{//have an enemy
		if ( NPC->enemy->client //enemy is a client
			&& (NPC->enemy->client->NPC_class == CLASS_UGNAUGHT || NPC->enemy->client->NPC_class == CLASS_JAWA )//enemy is a lowly jawa or ugnaught
			&& NPC->enemy->enemy != NPC//enemy's enemy is not me
			&& (!NPC->enemy->enemy || !NPC->enemy->enemy->client || (NPC->enemy->enemy->client->NPC_class!=CLASS_RANCOR&&NPC->enemy->enemy->client->NPC_class!=CLASS_WAMPA)) )//enemy's enemy is not a client or is not a wampa or rancor (which is scarier than me)
		{//they should be scared of ME and no-one else
			G_SetEnemy( NPC->enemy, NPC );
		}
		NPC_CheckGetNewWeapon();
		NPC_BSST_Attack();
	}
}
