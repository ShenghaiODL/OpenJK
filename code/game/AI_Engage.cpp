/*
===========================================================================
Group layer: who may threaten one target. See AI_Engage.h.
===========================================================================
*/

#include "b_local.h"
#include "wp_saber.h"
#include "AI_JediBrain.h"
#include "AI_Engage.h"
#include "AI_Brain.h"
#include "Q3_Interface.h"

extern qboolean	PM_SaberInAttack( int move );
extern qboolean	PM_SaberInStart( int move );
extern qboolean	PM_InKnockDown( playerState_t *ps );
extern int		Jedi_PhraseState( const gentity_t *npc );
extern cvar_t	*d_aiLog;
extern qboolean	PM_HasAnimation( gentity_t *ent, int animation );
extern void		G_Throw( gentity_t *targ, const vec3_t newDir, float push );

// how far round the target (degrees from the lead) a second blade must get before it cuts in:
// grunts barely bother, masters want a real flank
static int FlankNeed( int skill )
{
	return skill <= 2 ? 45 : ( skill <= 4 ? 75 : 100 );
}

// degrees between npc and lead, seen from the target (0 = same side, 180 = opposite sides)
static float FlankAngle( const gentity_t *npc, const gentity_t *lead, float *cross )
{
	const gentity_t *t = npc->enemy;
	vec3_t m, l;
	VectorSubtract( npc->currentOrigin, t->currentOrigin, m );
	VectorSubtract( lead->currentOrigin, t->currentOrigin, l );
	m[2] = l[2] = 0;
	VectorNormalize( m );
	VectorNormalize( l );
	if ( cross )
	{
		*cross = l[0] * m[1] - l[1] * m[0];//>0: npc is counter-clockwise of the lead
	}
	float d = DotProduct( m, l );
	if ( d > 1.0f ) d = 1.0f;
	if ( d < -1.0f ) d = -1.0f;
	return RAD2DEG( acosf( d ) );
}

// target facing away from npc
static qboolean BehindTarget( const gentity_t *npc )
{
	const gentity_t *t = npc->enemy;
	vec3_t fwd, toMe, yaw = { 0, t->client->ps.viewangles[YAW], 0 };
	AngleVectors( yaw, fwd, NULL, NULL );
	VectorSubtract( npc->currentOrigin, t->currentOrigin, toMe );
	toMe[2] = 0;
	VectorNormalize( toMe );
	return (qboolean)( DotProduct( fwd, toMe ) < -0.2f );
}

qboolean AI_EngageSecondMay( gentity_t *npc, gentity_t *lead, const char **why )
{
	*why = "";
	if ( !npc || !npc->enemy || !npc->enemy->client || !lead || !lead->client )
	{
		return qfalse;
	}
	gentity_t *t = npc->enemy;
	const int skill = AI_JediBlockSkill( npc );
	if ( Distance( npc->currentOrigin, t->currentOrigin ) > 260.0f )
	{//too far off to use the moment: don't hold the seat from someone nearer
		return qfalse;
	}
	if ( WP_SaberStopsTaken( npc ) > 0 )
	{
		*why = "you attacked them";
		return qtrue;
	}
	if ( WP_SaberOpenTime( t ) > 0 || AI_JediEnemyOpen( npc ) )
	{
		*why = "you're open";
		return qtrue;
	}
	const float ang = FlankAngle( npc, lead, NULL );
	if ( ang >= FlankNeed( skill ) )
	{
		*why = va( "flanked you (%.0f deg from %s)", ang, lead->NPC_type ? lead->NPC_type : "the lead" );
		return qtrue;
	}
	if ( BehindTarget( npc ) )
	{
		*why = "behind you";
		return qtrue;
	}
	if ( skill <= 2 && ( Jedi_PhraseState( lead ) == 2 || WP_SaberSwingRunTime( t ) >= 0 ) )
	{//grunts pile in while you're busy
		*why = va( "you're busy with %s", lead->NPC_type ? lead->NPC_type : "the lead" );
		return qtrue;
	}
	return qfalse;
}

int AI_EngageFlankDir( gentity_t *npc, const gentity_t *lead )
{
	if ( !npc || !npc->enemy || !npc->enemy->client || !lead || lead == npc )
	{
		return 0;
	}
	float cross;
	const float ang = FlankAngle( npc, lead, &cross );
	if ( ang >= FlankNeed( AI_JediBlockSkill( npc ) ) + 10 )
	{
		return 0;
	}
	//facing the target, strafing right walks counter-clockwise round it
	return cross >= 0.0f ? 1 : -1;
}

static int		s_crossTime[MAX_GENTITIES];
static qboolean	s_crossVal[MAX_GENTITIES];
static int		s_crossLast[MAX_GENTITIES];		//last time a blade was swung in an exchange on this target

qboolean AI_EngageBladesCrossing( gentity_t *target )
{
	if ( !target || !target->client )
	{
		return qfalse;
	}
	const int tn = target->s.number;
	if ( s_crossTime[tn] == level.time )
	{//(once per frame per target)
		return s_crossVal[tn];
	}
	//a swing from either side, with the two in reach. Just standing close isn't an exchange: with
	//three Reborn around, that was true for 16 s on end and no trooper fired.
	const qboolean	targetSwings = (qboolean)( WP_SaberSwingRunTime( target ) >= 0 );
	qboolean	crossing = qfalse;
	gentity_t	*list[64];
	vec3_t		mins, maxs;
	for ( int k = 0; k < 3; k++ )
	{
		mins[k] = target->currentOrigin[k] - 160;
		maxs[k] = target->currentOrigin[k] + 160;
	}
	const int n = gi.EntitiesInBox( mins, maxs, list, 64 );
	for ( int k = 0; k < n && !crossing; k++ )
	{
		gentity_t *e = list[k];
		if ( e == target || !e->client || e->health <= 0 || e->enemy != target
			|| e->client->ps.weapon != WP_SABER || !e->client->ps.SaberActive() || e->client->ps.saberInFlight
			|| PM_InKnockDown( &e->client->ps ) )
		{//(knocked down: the gunners cover them)
			continue;
		}
		const float d = Distance( e->currentOrigin, target->currentOrigin );
		if ( ( d <= 110.0f && targetSwings )
			|| ( d <= 160.0f && ( PM_SaberInStart( e->client->ps.saberMove ) || PM_SaberInAttack( e->client->ps.saberMove )
				|| ( e->NPC && Jedi_PhraseState( e ) == 2 ) ) ) )
		{
			crossing = qtrue;
		}
	}
	if ( crossing )
	{
		s_crossLast[tn] = level.time;
	}
	else if ( s_crossLast[tn] && level.time >= s_crossLast[tn] && level.time - s_crossLast[tn] < 500 )
	{//a beat after the last swing, so they don't flick on and off between two swings
		crossing = qtrue;
	}
	s_crossTime[tn] = level.time;
	s_crossVal[tn] = crossing;
	return crossing;
}

static int s_heldFire[MAX_GENTITIES];//1 = holding fire for a duel (for the log)

void AI_EngageGunnerFire( gentity_t *npc, qboolean *shoot )
{
	if ( !npc || !npc->enemy || !npc->enemy->client )
	{
		return;
	}
	const qboolean hold = AI_EngageBladesCrossing( npc->enemy );
	const int n = npc->s.number;
	if ( hold != (qboolean)s_heldFire[n] && d_aiLog && d_aiLog->integer
		&& ( d_aiLog->integer < 0 || d_aiLog->integer == n ) )
	{
		gi.Printf( "[%d] GUN %s (%d): %s\n", level.time, npc->NPC_type ? npc->NPC_type : "?", n,
			hold ? "holds fire - blades crossing" : "fires in the gap" );
	}
	s_heldFire[n] = hold;
	if ( hold )
	{
		*shoot = qfalse;
	}
}

/*
===========================================================================
Stage 7: a gunner with a lit saber in reach.

Steady: backs away while firing. Shaken (or holding something too explosive to fire this close): turns and
runs to another spot. Nowhere to go: the rifle butt, to make space, then runs.
===========================================================================
*/
#define REACH_IN		144.0f	//this near with a lit saber: do something about it
#define REACH_OUT		210.0f	//this far again: back to normal
#define BUTT_RANGE		80.0f	//near enough to start the swing
#define BUTT_HIT_RANGE	88.0f
#define BUTT_TURN_MS	150		//they can still turn with you this long, then the swing's direction is set
#define BUTT_HIT_FROM	230		//ms into the swing (BOTH_TUSKENATTACK1 is 700 ms)
#define BUTT_HIT_TO		500
#define BUTT_COOLDOWN	4000
#define BUTT_DAMAGE		10

typedef struct gunnerReach_s
{
	int			state;
	int			seen;		//last think: older than half a second is stale (or from before a load)
	int			buttStart;	//0 = not swinging
	int			buttNext;	//cooldown
	qboolean	buttLanded;
	float		offset;		//which way they're backing: degrees off straight away
} gunnerReach_t;
static gunnerReach_t s_reach[MAX_GENTITIES];

static void ReachLog( const gentity_t *npc, const char *what )
{
	const int n = npc->s.number;
	if ( d_aiLog && d_aiLog->integer && ( d_aiLog->integer < 0 || d_aiLog->integer == n ) )
	{
		gi.Printf( "[%d] GUN %s (%d): %s\n", level.time, npc->NPC_type ? npc->NPC_type : "?", n, what );
	}
}

// which gunners do this at all
static qboolean ReachPlays( gentity_t *npc )
{
	switch ( npc->client->ps.weapon )
	{//no gun to fire or swing, or they have their own close-up fighting
	case WP_NONE:
	case WP_SABER:
	case WP_MELEE:
	case WP_STUN_BATON:
	case WP_TUSKEN_STAFF:
	case WP_TUSKEN_RIFLE:
	case WP_NOGHRI_STICK:
	case WP_THERMAL:
	case WP_TRIP_MINE:
	case WP_DET_PACK:
	case WP_EMPLACED_GUN:
		return qfalse;
	default:
		break;
	}
	switch ( npc->client->NPC_class )
	{//armoured and slow, flying, or with their own plan
	case CLASS_HAZARD_TROOPER:
	case CLASS_ROCKETTROOPER:
	case CLASS_ASSASSIN_DROID:
	case CLASS_SABOTEUR:
	case CLASS_BOBAFETT:
	case CLASS_MANDO:
		return qfalse;
	default:
		break;
	}
	return (qboolean)( ( npc->NPC->scriptFlags & SCF_CHASE_ENEMIES )//(allowed to move about)
		&& !Q3_TaskIDPending( npc, TID_MOVE_NAV )
		&& npc->client->ps.groundEntityNum != ENTITYNUM_NONE
		&& !PM_InKnockDown( &npc->client->ps ) );
}

// world direction of backing away, offset degrees off straight away from the enemy
static void BackDir( const gentity_t *npc, float offset, vec3_t dir )
{
	vec3_t away;
	VectorSubtract( npc->currentOrigin, npc->enemy->currentOrigin, away );
	const vec3_t angles = { 0, vectoyaw( away ) + offset, 0 };
	AngleVectors( angles, dir, NULL, NULL );
}

static qboolean BackClear( gentity_t *npc, float offset )
{
	vec3_t	dir, end, mins;
	trace_t	tr;
	BackDir( npc, offset, dir );
	VectorMA( npc->currentOrigin, 56.0f, dir, end );
	VectorCopy( npc->mins, mins );
	mins[2] += STEPSIZE;//(stairs aren't a wall)
	gi.trace( &tr, npc->currentOrigin, mins, npc->maxs, end, npc->s.number, npc->clipmask, (EG2_Collision)0, 0 );
	return (qboolean)( !tr.startsolid && tr.fraction >= 1.0f && NPC_GroundAlongPath( npc, npc->currentOrigin, end ) );
}

static qboolean FindBack( gentity_t *npc, float *offset )
{
	const float tryOff[] = { *offset, 0, 40, -40, 70, -70 };//(the way they're already going first)
	for ( size_t i = 0; i < ARRAY_LEN( tryOff ); i++ )
	{
		if ( BackClear( npc, tryOff[i] ) )
		{
			*offset = tryOff[i];
			return qtrue;
		}
	}
	return qfalse;
}

static qboolean ButtSwinging( const gentity_t *npc, const gunnerReach_t *r )
{//a flinch, a push or a fall ends it
	return (qboolean)( r->buttStart && level.time >= r->buttStart && level.time - r->buttStart < 1500
		&& npc->client->ps.torsoAnim == BOTH_TUSKENATTACK1 && npc->client->ps.torsoAnimTimer > 0 );
}

qboolean AI_EngageButting( const gentity_t *npc )
{
	return (qboolean)( npc && npc->client && ButtSwinging( npc, &s_reach[npc->s.number] ) );
}

static void ButtTrace( gentity_t *npc, gunnerReach_t *r )
{
	gentity_t	*t = npc->enemy;
	const int	at = level.time - r->buttStart;
	if ( r->buttLanded || at < BUTT_HIT_FROM || at > BUTT_HIT_TO || !t || !t->client || t->health <= 0 )
	{
		return;
	}
	vec3_t	fwd, to;
	const vec3_t yaw = { 0, npc->client->ps.viewangles[YAW], 0 };
	AngleVectors( yaw, fwd, NULL, NULL );
	VectorSubtract( t->currentOrigin, npc->currentOrigin, to );
	const float dz = to[2];
	to[2] = 0;
	if ( VectorNormalize( to ) > BUTT_HIT_RANGE || fabsf( dz ) > 48.0f || DotProduct( fwd, to ) < 0.6f )
	{//stepped out of it
		return;
	}
	trace_t tr;
	gi.trace( &tr, npc->currentOrigin, vec3_origin, vec3_origin, t->currentOrigin, npc->s.number, MASK_SHOT, (EG2_Collision)0, 0 );
	if ( tr.fraction < 1.0f && tr.entityNum != t->s.number )
	{
		return;
	}
	r->buttLanded = qtrue;
	vec3_t	tFwd;
	const vec3_t tYaw = { 0, t->client->ps.viewangles[YAW], 0 };
	AngleVectors( tYaw, tFwd, NULL, NULL );
	const float	facing = DotProduct( tFwd, to );
	const qboolean up = WP_SaberGuardUp( t );
	const qboolean guarded = (qboolean)( up && facing < -SABER_REFLECT_MISSILE_CONE );//(the same front as for bolts)
	G_Sound( t, G_SoundIndex( va( "sound/weapons/melee/punch%d", Q_irand( 1, 4 ) ) ) );
	if ( !guarded )
	{
		G_Damage( t, npc, npc, to, t->currentOrigin, BUTT_DAMAGE, DAMAGE_NO_KNOCKBACK, MOD_MELEE );
	}
	if ( t->health > 0 )
	{//a raised guard takes the hit, but they still get some space
		if ( guarded )
		{//(not G_Throw: being thrown drops every button, the guard with them)
			VectorMA( t->client->ps.velocity, 120.0f, to, t->client->ps.velocity );
		}
		else
		{
			to[2] = 0.1f;
			G_Throw( t, to, 80.0f );
		}
	}
	ReachLog( npc, guarded ? "rifle butt - guarded, shoves them back a little"
		: va( "rifle butt lands (%s)", up ? "guard up, but facing away from it" : "guard not up" ) );
}

static void SetReach( gentity_t *npc, gunnerReach_t *r, int state, const char *why )
{
	if ( r->state != state )
	{
		ReachLog( npc, why );
		if ( state != GR_NONE && state != GR_RUN )
		{//whatever the brain had going is off
			if ( r->state == GR_NONE || r->state == GR_RUN )
			{
				AI_Brain_Reset( npc );
				npc->NPC->goalEntity = NULL;
				AI_GroupUpdateSquadstates( npc->NPC->group, npc, SQUAD_STAND_AND_SHOOT );
				TIMER_Set( npc, "strafeLeft", -1 );
				TIMER_Set( npc, "strafeRight", -1 );
				TIMER_Set( npc, "cornered", -1 );
			}
		}
		else if ( state == GR_NONE )
		{
			AI_Brain_Interrupt( npc );
		}
		r->state = state;
	}
}

int AI_EngageGunnerReach( gentity_t *npc, qboolean enemyLOS, qboolean enemyCS, float enemyDistSq )
{
	if ( !WP_SaberRules() || !npc || npc != NPC || !npc->NPC || !npc->client || !npc->enemy || !npc->enemy->client )
	{
		return GR_NONE;
	}
	gunnerReach_t *r = &s_reach[npc->s.number];
	if ( level.time < r->seen || level.time - r->seen > 500 )
	{//first time, stale, or after a load
		memset( r, 0, sizeof( *r ) );
	}
	r->seen = level.time;

	if ( r->buttStart )
	{//mid-swing: nothing else until it's done
		if ( ButtSwinging( npc, r ) )
		{
			ButtTrace( npc, r );
			r->state = GR_BUTT;
			return level.time - r->buttStart < BUTT_TURN_MS ? GR_WINDUP : GR_BUTT;
		}
		r->buttStart = 0;
		if ( ReachPlays( npc ) && AI_Brain_BreakContact( npc, enemyLOS, enemyCS, enemyDistSq, qtrue ) )
		{
			SetReach( npc, r, GR_RUN, "runs after the rifle butt" );
			return GR_RUN;
		}
	}

	const gentity_t	*t = npc->enemy;
	const float		dist = sqrtf( enemyDistSq );
	const qboolean	threat = (qboolean)( t->health > 0 && t->client->ps.weapon == WP_SABER && t->client->ps.SaberActive()
		&& fabsf( t->currentOrigin[2] - npc->currentOrigin[2] ) < 64.0f );
	if ( r->state == GR_RUN )
	{//the brain's retreat carries it, until they arrive or get stuck
		if ( npc->NPC->aiAction == AA_RETREAT && npc->NPC->goalEntity )
		{
			return GR_RUN;
		}
		AI_Brain_RetreatArrived( npc );//however it ended, they make a stand now: not one run after another
		SetReach( npc, r, GR_NONE, "done running" );
	}
	if ( !threat || !enemyLOS || !ReachPlays( npc ) || dist > ( r->state == GR_NONE ? REACH_IN : REACH_OUT ) )
	{
		if ( r->state != GR_NONE )
		{
			SetReach( npc, r, GR_NONE, "out of reach again" );
		}
		return GR_NONE;
	}
	if ( npc->NPC->goalEntity && ( npc->NPC->aiAction == AA_RETREAT || !TIMER_Done( npc, "flee" ) ) )
	{//already on the way out
		return GR_NONE;
	}

	const int		tier = AI_NerveTier( npc );
	const qboolean	wantsRun = (qboolean)( tier >= NT_SHAKEN || AI_Brain_IsExplosive( npc->client->ps.weapon ) );
	if ( wantsRun )
	{//(once there they make a stand: no second run straight after the first)
		if ( !AI_Brain_RetreatedLately( npc, 5000 ) && AI_Brain_BreakContact( npc, enemyLOS, enemyCS, enemyDistSq, qfalse ) )
		{
			SetReach( npc, r, GR_RUN, va( "you're in reach (%.0f) - %s, turns and runs", dist,
				tier >= NT_SHAKEN ? AI_NerveTierName( tier ) : "can't fire this so close" ) );
			return GR_RUN;
		}
	}
	else if ( FindBack( npc, &r->offset ) )
	{
		SetReach( npc, r, GR_BACK, va( "you're in reach (%.0f) - steady, backs away firing", dist ) );
		return GR_BACK;
	}

	if ( dist <= BUTT_RANGE && level.time >= r->buttNext
		&& npc->painDebounceTime < level.time && PM_HasAnimation( npc, BOTH_TUSKENATTACK1 ) )
	{
		SetReach( npc, r, GR_BUTT, va( "cornered at %.0f - rifle butt", dist ) );
		NPC_FaceEnemy( qtrue );
		NPC_SetAnim( npc, SETANIM_BOTH, BOTH_TUSKENATTACK1, SETANIM_FLAG_OVERRIDE|SETANIM_FLAG_HOLD|SETANIM_FLAG_RESTART );
		npc->client->ps.weaponTime = npc->client->ps.torsoAnimTimer;//no shot mid-swing
		r->buttStart = level.time;
		r->buttNext = level.time + BUTT_COOLDOWN;
		r->buttLanded = qfalse;
		return GR_WINDUP;
	}
	SetReach( npc, r, GR_STAND, va( "cornered at %.0f - fires from where they stand", dist ) );
	return GR_STAND;
}

void AI_EngageGunnerStep( gentity_t *npc, int reach )
{
	ucmd.forwardmove = ucmd.rightmove = ucmd.upmove = 0;
	ucmd.buttons &= ~BUTTON_WALKING;
	VectorClear( npc->client->ps.moveDir );
	TIMER_Set( npc, "duck", -1 );
	if ( reach != GR_BACK )
	{
		return;
	}
	vec3_t	dir, fwd, right;
	const vec3_t yaw = { 0, npc->client->ps.viewangles[YAW], 0 };
	BackDir( npc, s_reach[npc->s.number].offset, dir );
	AngleVectors( yaw, fwd, right, NULL );
	ucmd.forwardmove = (signed char)( 127.0f * DotProduct( dir, fwd ) );
	ucmd.rightmove = (signed char)( 127.0f * DotProduct( dir, right ) );
	npc->client->ps.speed = npc->NPC->stats.runSpeed * 0.75f;//(only the pathfinding sets an NPC's speed, and it isn't used here: they stood still. Backwards is x0.75, as for you)

	{//log: are they really getting anywhere?
		static int		s_next[MAX_GENTITIES];
		static vec3_t	s_from[MAX_GENTITIES];
		const int n = npc->s.number;
		if ( level.time >= s_next[n] || s_next[n] > level.time + 2000 )
		{
			if ( s_next[n] && level.time - s_next[n] < 500 )
			{
				ReachLog( npc, va( "backing away: moved %.0f in 2 s, you're %.0f off", Distance( s_from[n], npc->currentOrigin ),
					Distance( npc->currentOrigin, npc->enemy->currentOrigin ) ) );
			}
			s_next[n] = level.time + 2000;
			VectorCopy( npc->currentOrigin, s_from[n] );
		}
	}
}
