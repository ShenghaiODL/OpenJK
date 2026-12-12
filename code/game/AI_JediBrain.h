/*
===========================================================================
The saber fighter's tactical layer: what a Jedi/Reborn is trying to do in a duel right now.
The low-level block/evade/flip code in AI_Jedi.cpp is unchanged; this decides when to press,
when to hang back, and when to back off and get their Force back, and AI_Jedi.cpp reads
the answer (Jedi_TacticAggression / Jedi_TacticMove, the attack gate, the taunt gate). Stored in gNPC_t::duelRole.
===========================================================================
*/
#pragma once

enum
{
	JT_NONE = 0,
	JT_PRESS,			// attack: close in, string swings together
	JT_DEFEND,			// guard up, wait for them to over-commit, then counter
	JT_KEEP_DISTANCE,	// circle at the edge of reach (someone else has the lead, or shaken)
	JT_RECOVER,			// back off and let Force / guard come back
	JT_FORCE,			// use the Force power picked for this moment (AI_JediForcePick)
	JT_SABER_THROW,		// throw at someone standing off
	JT_TAUNT,			// gloat at a distance
	JT_NUM
};

// returns the tactic to run this think (JT_NONE = vanilla behaviour: not a saber duel, or a class
// that runs its own show). Saber rules: checks who has the attack every think (Neutral / Mine /
// Theirs / spent) and picks from that situation's menu; d_aiLog prints each handover and its reason.
int			AI_JediTactic( gentity_t *npc, float enemyDist );
void		AI_JediTacticDone( gentity_t *npc );	// executor finished a one-shot (opener, throw, taunt): rescore now
const char	*AI_JediTacticName( int tactic );
// the saber fighter with the lead on target (NULL = none)
gentity_t	*AI_JediPressLead( const gentity_t *target );
// the lead and the second blade are both taken on its enemy: it may not start a phrase (saber rules)
qboolean	AI_JediNoSeat( const gentity_t *npc );

// JKEnhanced saber rules: Force by situation. Each power fires only when its moment is there.
enum
{
	JF_NONE = 0,
	JF_GRIP,			// enemy open, in grip range
	JF_PUSH_OPEN,		// enemy open, just out of blade reach: knock them down, then cut
	JF_DRAIN,			// hurt, enemy open and close enough to touch
	JF_PUSH_GUN,		// enemy on a gun, close
	JF_LIGHTNING,		// enemy's guard is down, mid range
	JF_PUSH_TURTLE,		// in reach, enemy has held their guard a while: shove into it (costs their guard)
	JF_PULL_OFFLINE,	// at the edge of reach, enemy guarding: yank them off-line into a swing (skill 4+)
	JF_LIGHTNING_GUARD,	// enemy guarding at range: a burst into the guard spends their Force (forceUse 4+, L2+)
	JF_PULL,			// enemy out of reach (or backing off to recover): drag them into a swing
	// not Force, but on the same beat: guard-breakers and the scepter
	JF_KICK,			// in reach, enemy has held their guard a while: kick through it (skill 2+)
	JF_GRAB,			// boss Kyle, in reach, enemy guarding: the grab
	JF_SLAM,			// scepter, in reach, enemy guarding or open: the slam
	JF_BEAM,			// scepter, out of reach: the beam
	JF_NUM
};
// 1 (blade first) .. 5 (Force first): .npc "forceUse", else by class. Sets how often they use the
// Force and whether they use it inside a blade exchange.
int			AI_JediForceUse( const gentity_t *npc );
// 1 (attacks first) .. 5 (waits for you): .npc "patience", else by class
int			AI_JediPatience( const gentity_t *npc );
// ms a saber fighter waits in reach for the enemy to commit before attacking first (0.4-3 s)
int			AI_JediPatienceMs( const gentity_t *npc );
// saber fighters whose Force goes through the brain (the stock random rolls are skipped)
qboolean	AI_JediBrainForce( const gentity_t *npc );
// the power this moment calls for (JF_NONE = none); *reason is for the log
int			AI_JediForcePick( gentity_t *npc, float enemyDist, const char **reason );
const char	*AI_JediForceName( int pick );
// after any attacking Force move: the next one waits (5.5-7.5 s by skill, bosses less)
void		AI_JediForceBeat( gentity_t *npc );
// what they answered a held guard with, so the next answer is a different one if they have it
void		AI_JediNotePick( const gentity_t *npc, int pick );
// this target was just gripped: nobody grips them again for 20 s
void		AI_JediGripCast( const gentity_t *target );
// after a Force move that sets up a cut: press for this long
void		AI_JediForcePress( gentity_t *npc, int ms );
// the enemy has a saber up and ready (what stops lightning)
qboolean	AI_JediEnemyGuarding( const gentity_t *npc );
// reacts to the enemy's Force use (by skill): Absorb, a counter-push, backing out of a Repulse,
// pulling a healer in. Runs every think.
void		AI_JediCounterForce( gentity_t *npc, float enemyDist );
// the enemy is holding lightning or drain on him (or grip): survival first - no ranged moves, close in
qboolean	AI_JediUnderChannel( const gentity_t *npc );
void		AI_JediForceLog( const gentity_t *npc, const char *fmt, ... );

// 1 (grunt) .. 5 (master): how well a saber fighter reads and meets a swing (.npc "blockSkill",
// else by rank/class)
int			AI_JediBlockSkill( const gentity_t *npc );

// the enemy is open: recovering from a swing, bounced, broken, knocked down, or guard-broken
qboolean	AI_JediEnemyOpen( const gentity_t *npc );

// how good a moment this is for a telegraphed heavy attack (vs g_heavyAttackThreshold)
float		AI_JediBrain_HeavyAttackScore( gentity_t *npc );

// an NPC landing a timed parry (the player has WP_InPerfectParryWindow): skill-based, with a
// cooldown, decided once per frame so every check in one collision agrees
qboolean	WP_NPCPerfectParry( gentity_t *self );
